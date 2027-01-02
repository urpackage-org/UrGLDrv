#!/usr/bin/env python3
"""Safe, non-destructive GitHub Release draft checker and asset uploader.

Subcommands:
  check-draft  Verify that a release either does not exist yet or is still a draft.
  upload       Create a draft release or atomically replace assets on an existing draft
               without ever passing `--clobber` to `gh release upload`.
"""

from __future__ import annotations

import argparse
from dataclasses import dataclass
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
from typing import Callable, Sequence
import uuid

TAG_RE = re.compile(r"^v[0-9]+\.[0-9]+\.[0-9]+(-[0-9A-Za-z.-]+)?$")
SHA_RE = re.compile(r"^[0-9a-f]{40}$")
REPO_RE = re.compile(r"^[A-Za-z0-9._-]+/[A-Za-z0-9._-]+$")
RUN_TOKEN_RE = re.compile(r"^[0-9A-Za-z_-]+$")
STALE_STAGING_PREFIX_RE = re.compile(r"^staging-[0-9]+-[0-9]+(?:-[0-9a-f]+)?-$")
STALE_BACKUP_PREFIX_RE = re.compile(r"^backup-[0-9]+-[0-9]+(?:-[0-9a-f]+)?-$")
STALE_BACKUP_RE = re.compile(r"^backup-[0-9]+-[0-9]+(?:-[0-9a-f]+)?-(.+)$")
CHECKSUM_FILENAME = "SHA256SUMS.txt"


class ReleaseUploadError(RuntimeError):
    """Raised when release validation, inspection, upload, or promotion fails."""


class DraftStateChangedError(ReleaseUploadError):
    """Raised when a draft release disappears, is published concurrently, or changes databaseId."""


@dataclass(frozen=True)
class CommandResult:
    returncode: int
    stdout: str = ""
    stderr: str = ""


Runner = Callable[[Sequence[str]], CommandResult]


def default_runner(cmd: Sequence[str]) -> CommandResult:
    try:
        proc = subprocess.run(cmd, capture_output=True, text=True, check=False)
    except OSError as exc:
        return CommandResult(returncode=127, stdout="", stderr=str(exc))
    return CommandResult(proc.returncode, proc.stdout, proc.stderr)


def emit_error(message: str) -> None:
    """Emit a single-line GitHub Actions error annotation safely."""
    safe = message.replace("%", "%25").replace("\r", "%0D").replace("\n", "%0A")
    print(f"::error::{safe}", flush=True)


def validate_tag(tag: str) -> str:
    if not TAG_RE.fullmatch(tag) or ".." in tag:
        raise ReleaseUploadError(f"Invalid release tag format: {tag!r}")
    return tag


def validate_sha(sha: str) -> str:
    if not SHA_RE.fullmatch(sha):
        raise ReleaseUploadError(f"Invalid commit SHA format: {sha!r}")
    return sha


def validate_repo(repo: str) -> str:
    if not REPO_RE.fullmatch(repo) or ".." in repo:
        raise ReleaseUploadError(f"Invalid repository format: {repo!r}")
    owner, name = repo.split("/", 1)
    if owner.startswith((".", "-")) or name.startswith((".", "-")):
        raise ReleaseUploadError(f"Invalid repository format: {repo!r}")
    return repo


def validate_run_token(value: str, label: str) -> str:
    if not RUN_TOKEN_RE.fullmatch(value):
        raise ReleaseUploadError(f"Invalid {label} format: {value!r}")
    return value


def validate_title(title: str) -> str:
    if not title.strip() or any(ch in title for ch in ("\x00", "\r", "\n")):
        raise ReleaseUploadError(f"Invalid release title: {title!r}")
    return title


def is_release_not_found(stderr: str) -> bool:
    return "release not found" in stderr.lower()


def _format_cmd_error(result: CommandResult) -> str:
    detail = (result.stderr or result.stdout).strip()
    return detail if detail else f"exit status {result.returncode}"


def _safe_cli_path(path: Path) -> str:
    text = str(path)
    return f"./{text}" if text.startswith("-") else text


def list_dist_files(dist_dir: Path) -> list[Path]:
    if not dist_dir.is_dir():
        raise ReleaseUploadError(f"Distribution directory does not exist: {dist_dir}")
    files: list[Path] = []
    for entry in dist_dir.iterdir():
        if entry.is_symlink() or not entry.is_file():
            raise ReleaseUploadError(f"Unexpected non-file entry in {dist_dir}: {entry.name}")
        if entry.name.startswith("."):
            raise ReleaseUploadError(f"Hidden files are not allowed in {dist_dir}: {entry.name}")
        files.append(entry)
    if not files:
        raise ReleaseUploadError(f"Distribution directory is empty: {dist_dir}")
    files.sort(key=lambda p: (p.name == CHECKSUM_FILENAME, p.name))
    return files


def parse_paginated_json_array(raw: str) -> list[dict]:
    """Parse one or more concatenated JSON arrays returned by `gh api --paginate`."""
    if not raw.strip():
        raise ReleaseUploadError("Empty response from GitHub API when listing release assets")
    decoder = json.JSONDecoder()
    items: list[dict] = []
    idx = 0
    length = len(raw)
    while idx < length:
        while idx < length and raw[idx].isspace():
            idx += 1
        if idx >= length:
            break
        try:
            obj, end = decoder.raw_decode(raw, idx)
        except json.JSONDecodeError as exc:
            raise ReleaseUploadError(f"Malformed JSON from GitHub API: {exc}") from exc
        if not isinstance(obj, list):
            raise ReleaseUploadError(
                f"Expected JSON array from GitHub API, got {type(obj).__name__}"
            )
        for elem in obj:
            if not isinstance(elem, dict):
                raise ReleaseUploadError(
                    f"Expected JSON object in asset list, got {type(elem).__name__}"
                )
            items.append(elem)
        idx = end
    return items


def view_release(repo: str, tag: str, fields: str, runner: Runner) -> dict | None:
    res = runner(["gh", "release", "view", tag, "--repo", repo, "--json", fields])
    if res.returncode != 0:
        if is_release_not_found(res.stderr):
            return None
        raise ReleaseUploadError(
            f"Failed to inspect release {tag} in {repo}: {_format_cmd_error(res)}"
        )
    try:
        data = json.loads(res.stdout)
    except json.JSONDecodeError as exc:
        raise ReleaseUploadError(
            f"Invalid JSON from `gh release view` for {tag}: {exc}"
        ) from exc
    if not isinstance(data, dict):
        raise ReleaseUploadError(
            f"Unexpected JSON payload from `gh release view` for {tag}: {type(data).__name__}"
        )
    return data


def _assert_still_draft(
    repo: str,
    tag: str,
    expected_release_id: int,
    runner: Runner,
) -> None:
    """Confirm the release still exists, is still a draft, and keeps the same databaseId."""
    release = view_release(repo, tag, "isDraft,databaseId", runner)
    if release is None:
        raise DraftStateChangedError(
            f"Draft release {tag} (id={expected_release_id}) no longer exists; aborting"
        )
    if release.get("isDraft") is not True:
        raise DraftStateChangedError(
            f"Release {tag} is no longer a draft (published concurrently); refusing to modify assets"
        )
    actual_id = release.get("databaseId")
    if (
        not isinstance(actual_id, int)
        or isinstance(actual_id, bool)
        or actual_id != expected_release_id
    ):
        raise DraftStateChangedError(
            f"Release {tag} databaseId changed ({expected_release_id} -> {actual_id!r}); "
            "refusing to modify assets"
        )


def list_release_assets(repo: str, release_id: int, runner: Runner) -> list[dict]:
    res = runner(["gh", "api", f"repos/{repo}/releases/{release_id}/assets", "--paginate"])
    if res.returncode != 0:
        raise ReleaseUploadError(
            f"Failed to list assets for release {release_id} in {repo}: {_format_cmd_error(res)}"
        )
    return parse_paginated_json_array(res.stdout)


def _list_release_assets_with_retry(
    repo: str,
    release_id: int,
    runner: Runner,
    attempts: int = 2,
) -> list[dict]:
    last_exc: ReleaseUploadError | None = None
    for _ in range(attempts):
        try:
            return list_release_assets(repo, release_id, runner)
        except ReleaseUploadError as exc:
            last_exc = exc
    assert last_exc is not None
    raise last_exc


def rename_asset(repo: str, asset_id: int, new_name: str, runner: Runner) -> None:
    res = runner([
        "gh", "api", "-X", "PATCH",
        f"repos/{repo}/releases/assets/{asset_id}",
        "-f", f"name={new_name}",
    ])
    if res.returncode != 0:
        raise ReleaseUploadError(
            f"Failed to rename asset {asset_id} to {new_name}: {_format_cmd_error(res)}"
        )


def delete_asset(repo: str, asset_id: int, runner: Runner) -> None:
    res = runner([
        "gh", "api", "-X", "DELETE",
        f"repos/{repo}/releases/assets/{asset_id}",
    ])
    if res.returncode != 0:
        raise ReleaseUploadError(
            f"Failed to delete asset {asset_id}: {_format_cmd_error(res)}"
        )


def get_asset(repo: str, asset_id: int, runner: Runner) -> dict:
    res = runner(["gh", "api", f"repos/{repo}/releases/assets/{asset_id}"])
    if res.returncode != 0:
        raise ReleaseUploadError(
            f"Failed to inspect asset {asset_id} in {repo}: {_format_cmd_error(res)}"
        )
    try:
        data = json.loads(res.stdout)
    except json.JSONDecodeError as exc:
        raise ReleaseUploadError(
            f"Invalid JSON from `gh api` for asset {asset_id}: {exc}"
        ) from exc
    if not isinstance(data, dict):
        raise ReleaseUploadError(
            f"Unexpected JSON payload for asset {asset_id}: {type(data).__name__}"
        )
    return data


def _draft_rename_asset(
    repo: str,
    tag: str,
    release_id: int,
    asset_id: int,
    new_name: str,
    runner: Runner,
) -> None:
    _assert_still_draft(repo, tag, release_id, runner)
    rename_asset(repo, asset_id, new_name, runner)


def _draft_delete_asset(
    repo: str,
    tag: str,
    release_id: int,
    asset_id: int,
    runner: Runner,
) -> None:
    _assert_still_draft(repo, tag, release_id, runner)
    delete_asset(repo, asset_id, runner)


def _draft_delete_named_asset(
    repo: str,
    tag: str,
    release_id: int,
    asset_id: int,
    expected_name: str,
    runner: Runner,
) -> None:
    """Confirm the live asset still bears `expected_name` and release is still draft before DELETE."""
    live = get_asset(repo, asset_id, runner)
    live_name = live.get("name")
    if live_name != expected_name:
        raise ReleaseUploadError(
            f"Asset id={asset_id} name changed from {expected_name!r} to {live_name!r}; "
            "refusing to delete"
        )
    _draft_delete_asset(repo, tag, release_id, asset_id, runner)


def _valid_asset_id(asset: dict) -> int | None:
    asset_id = asset.get("id")
    if isinstance(asset_id, int) and not isinstance(asset_id, bool) and asset_id > 0:
        return asset_id
    return None


def _is_stale_for_known_files(
    name: str,
    prefix_re: re.Pattern[str],
    verified_final_names: set[str],
) -> bool:
    for realname in verified_final_names:
        if name.endswith(realname):
            prefix = name[: len(name) - len(realname)]
            if prefix_re.fullmatch(prefix):
                return True
    return False


def cleanup_owned_staging_assets(
    repo: str,
    tag: str,
    release_id: int,
    pre_existing_ids: set[int],
    expected_staging_names: set[str],
    runner: Runner,
) -> list[str]:
    """Delete ONLY newly created staging assets owned by this run (rechecking draft before each DELETE)."""
    errors: list[str] = []
    try:
        _assert_still_draft(repo, tag, release_id, runner)
    except ReleaseUploadError as exc:
        return [f"skipping staging cleanup: {exc}"]
    try:
        assets = list_release_assets(repo, release_id, runner)
    except ReleaseUploadError as exc:
        return [f"could not list release assets for staging cleanup: {exc}"]
    for asset in assets:
        asset_id = _valid_asset_id(asset)
        name = asset.get("name")
        if asset_id is None or asset_id in pre_existing_ids:
            continue
        if not isinstance(name, str) or name not in expected_staging_names:
            continue
        try:
            _draft_delete_asset(repo, tag, release_id, asset_id, runner)
        except DraftStateChangedError as exc:
            errors.append(f"aborted staging cleanup: {exc}")
            break
        except ReleaseUploadError as exc:
            errors.append(f"could not delete owned staging asset {name} (id={asset_id}): {exc}")
    return errors


def _stage_local_file(src: Path, dst: Path) -> None:
    try:
        os.link(src, dst)
    except OSError:
        shutil.copy2(src, dst)


def check_draft(repo: str, tag: str, runner: Runner = default_runner) -> None:
    validate_repo(repo)
    validate_tag(tag)
    release = view_release(repo, tag, "isDraft", runner)
    if release is None:
        print(f"Release {tag} does not exist yet; safe to create draft.", flush=True)
        return
    if release.get("isDraft") is not True:
        raise ReleaseUploadError(
            f"Release {tag} is already published; refusing to modify published release"
        )
    print(f"Release {tag} is a draft; safe to update.", flush=True)


def upload_release_assets(
    *,
    repo: str,
    tag: str,
    sha: str,
    title: str,
    dist_dir: Path,
    run_id: str,
    run_attempt: str,
    prerelease: bool = False,
    runner: Runner = default_runner,
) -> None:
    validate_repo(repo)
    validate_tag(tag)
    validate_sha(sha)
    validate_title(title)
    validate_run_token(run_id, "run-id")
    validate_run_token(run_attempt, "run-attempt")

    files = list_dist_files(dist_dir)
    nonce = uuid.uuid4().hex[:8]
    staging_prefix = f"staging-{run_id}-{run_attempt}-{nonce}-"
    backup_prefix = f"backup-{run_id}-{run_attempt}-{nonce}-"
    expected_staging_names: set[str] = set()
    for src in files:
        if src.name.startswith((staging_prefix, backup_prefix)):
            raise ReleaseUploadError(
                f"Distribution file collides with temporary prefix: {src.name}"
            )
        expected_staging_names.add(f"{staging_prefix}{src.name}")

    release = view_release(repo, tag, "isDraft,databaseId", runner)
    if release is None:
        cmd = [
            "gh", "release", "create", tag,
            *(_safe_cli_path(p) for p in files),
            "--repo", repo,
            "--target", sha,
            "--draft",
            "--generate-notes",
            "--title", title,
        ]
        if prerelease:
            cmd.append("--prerelease")
        res = runner(cmd)
        if res.returncode != 0:
            raise ReleaseUploadError(
                f"Failed to create draft release {tag}: {_format_cmd_error(res)}"
            )
        print(f"Created draft release {tag} with {len(files)} asset(s).", flush=True)
        return

    if release.get("isDraft") is not True:
        raise ReleaseUploadError(
            f"Release {tag} is already published; refusing to modify published release"
        )

    release_id = release.get("databaseId")
    if not isinstance(release_id, int) or isinstance(release_id, bool) or release_id <= 0:
        raise ReleaseUploadError(
            f"Draft release {tag} returned invalid databaseId: {release_id!r}"
        )

    # Snapshot pre-existing asset IDs before uploading so cleanup only ever deletes our own IDs.
    initial_assets = list_release_assets(repo, release_id, runner)
    pre_existing_ids: set[int] = {
        aid for asset in initial_assets if (aid := _valid_asset_id(asset)) is not None
    }

    # Phase 1: Upload all files under nonce-prefixed non-dot staging names (never using --clobber).
    # Recheck _assert_still_draft immediately before EACH upload; DraftStateChangedError aborts
    # immediately without running staging cleanup. Wrap local prep + uploads so local OSError
    # cleans up owned uploads on a still-draft release.
    try:
        with tempfile.TemporaryDirectory(prefix="urgl-stage-") as tmp_dir:
            tmp_root = Path(tmp_dir)
            for src in files:
                staging_name = f"{staging_prefix}{src.name}"
                staged_path = tmp_root / staging_name
                _stage_local_file(src, staged_path)
                _assert_still_draft(repo, tag, release_id, runner)
                res = runner(["gh", "release", "upload", tag, str(staged_path), "--repo", repo])
                if res.returncode != 0:
                    raise ReleaseUploadError(
                        f"Failed to upload staging asset {staging_name}: {_format_cmd_error(res)}"
                    )
    except DraftStateChangedError:
        raise
    except (OSError, ReleaseUploadError) as exc:
        cleanup_errors = cleanup_owned_staging_assets(
            repo, tag, release_id, pre_existing_ids, expected_staging_names, runner
        )
        msg = (
            str(exc)
            if isinstance(exc, ReleaseUploadError)
            else f"Local filesystem error while staging release assets: {exc}"
        )
        if cleanup_errors:
            msg += f"; staging cleanup errors: {'; '.join(cleanup_errors)}"
        raise ReleaseUploadError(msg) from exc

    # Phase 2: Fetch live release assets and verify exact owned staging presence and byte size.
    staging_ids: dict[str, int] = {}
    existing_ids: dict[str, int] = {}
    expected_sizes: dict[str, int] = {}
    try:
        live_assets = list_release_assets(repo, release_id, runner)
        by_name: dict[str, list[dict]] = {}
        for asset in live_assets:
            name = asset.get("name")
            if isinstance(name, str):
                by_name.setdefault(name, []).append(asset)

        for src in files:
            final_name = src.name
            staging_name = f"{staging_prefix}{final_name}"
            backup_name = f"{backup_prefix}{final_name}"
            expected_size = src.stat().st_size
            expected_sizes[final_name] = expected_size

            if backup_name in by_name:
                raise ReleaseUploadError(
                    f"Backup asset name already exists on draft release: {backup_name}"
                )

            owned_matches = [
                asset
                for asset in by_name.get(staging_name, [])
                if (aid := _valid_asset_id(asset)) is not None and aid not in pre_existing_ids
            ]
            if len(owned_matches) != 1:
                raise ReleaseUploadError(
                    f"Expected 1 newly uploaded staging asset named {staging_name}, "
                    f"found {len(owned_matches)}"
                )
            staged_asset = owned_matches[0]
            if staged_asset.get("state") != "uploaded":
                raise ReleaseUploadError(
                    f"Staging asset {staging_name} is not uploaded (state={staged_asset.get('state')!r})"
                )
            actual_size = staged_asset.get("size")
            if actual_size != expected_size:
                raise ReleaseUploadError(
                    f"Size mismatch for {staging_name}: expected {expected_size} bytes, got {actual_size!r}"
                )
            staged_id = _valid_asset_id(staged_asset)
            assert staged_id is not None
            staging_ids[final_name] = staged_id

            existing_matches = by_name.get(final_name, [])
            if len(existing_matches) > 1:
                raise ReleaseUploadError(
                    f"Multiple existing assets named {final_name} on draft release"
                )
            if len(existing_matches) == 1:
                old_id = _valid_asset_id(existing_matches[0])
                if old_id is None:
                    raise ReleaseUploadError(
                        f"Existing asset {final_name} has invalid id: {existing_matches[0].get('id')!r}"
                    )
                existing_ids[final_name] = old_id
    except (OSError, ReleaseUploadError) as exc:
        cleanup_errors = cleanup_owned_staging_assets(
            repo, tag, release_id, pre_existing_ids, expected_staging_names, runner
        )
        msg = (
            str(exc)
            if isinstance(exc, ReleaseUploadError)
            else f"Local filesystem error while verifying staged assets: {exc}"
        )
        if cleanup_errors:
            msg += f"; staging cleanup errors: {'; '.join(cleanup_errors)}"
        raise ReleaseUploadError(msg) from exc

    # Record planned renames by asset ID BEFORE any PATCH so live-state rollback handles
    # ambiguous network failures where a PATCH succeeded server-side before raising.
    planned_backups: dict[int, tuple[str, str]] = {}
    planned_promotions: dict[int, tuple[str, str]] = {}
    for src in files:
        final_name = src.name
        staging_name = f"{staging_prefix}{final_name}"
        backup_name = f"{backup_prefix}{final_name}"
        planned_promotions[staging_ids[final_name]] = (staging_name, final_name)
        old_id = existing_ids.get(final_name)
        if old_id is not None:
            planned_backups[old_id] = (final_name, backup_name)

    # Phase 3: Promote binaries first and SHA256SUMS.txt last.
    # Every mutating PATCH rechecks _assert_still_draft; DraftStateChangedError aborts immediately
    # without issuing any rollback mutations against a published release.
    try:
        for src in files:
            final_name = src.name
            backup_name = f"{backup_prefix}{final_name}"
            staging_id = staging_ids[final_name]
            old_id = existing_ids.get(final_name)

            if old_id is not None:
                _draft_rename_asset(repo, tag, release_id, old_id, backup_name, runner)
            _draft_rename_asset(repo, tag, release_id, staging_id, final_name, runner)
    except DraftStateChangedError:
        raise
    except ReleaseUploadError as exc:
        rollback_errors: list[str] = []
        unrestored: list[str] = []

        # Re-fetch live assets from GitHub (with 1 retry) to reconcile actual server-side state.
        live_by_id: dict[int, dict] | None = None
        try:
            refetched = _list_release_assets_with_retry(repo, release_id, runner, attempts=2)
            live_by_id = {
                aid: asset for asset in refetched if (aid := _valid_asset_id(asset)) is not None
            }
        except ReleaseUploadError as fetch_exc:
            rollback_errors.append(
                f"could not fetch live release assets for rollback reconciliation: {fetch_exc}"
            )

        if live_by_id is not None:
            # 1. Vacate every final_name currently occupied by one of our staging assets.
            # Never delete staging assets here: if renaming back to staging_name fails, rename to
            # a fallback `vacated-{nonce}-{final_name}` name to preserve bytes until restoration is verified.
            for staging_id, (staging_name, final_name) in reversed(list(planned_promotions.items())):
                live_asset = live_by_id.get(staging_id)
                if live_asset is None or live_asset.get("name") != final_name:
                    continue
                try:
                    _draft_rename_asset(repo, tag, release_id, staging_id, staging_name, runner)
                except DraftStateChangedError as draft_exc:
                    raise DraftStateChangedError(
                        f"Aborting rollback without further mutations after promotion error ({exc}): {draft_exc}"
                    ) from draft_exc
                except ReleaseUploadError as rename_exc:
                    vacated_name = f"vacated-{nonce}-{final_name}"
                    try:
                        _draft_rename_asset(repo, tag, release_id, staging_id, vacated_name, runner)
                    except DraftStateChangedError as draft_exc:
                        raise DraftStateChangedError(
                            f"Aborting rollback without further mutations after promotion error ({exc}): {draft_exc}"
                        ) from draft_exc
                    except ReleaseUploadError as vacate_exc:
                        rollback_errors.append(
                            f"could not vacate promoted {final_name} (id={staging_id}): "
                            f"{rename_exc}; fallback rename to {vacated_name} also failed: {vacate_exc}"
                        )

            # 2. Restore every original asset currently named backup_name back to orig_name.
            for old_id, (orig_name, backup_name) in reversed(list(planned_backups.items())):
                live_asset = live_by_id.get(old_id)
                if live_asset is None or live_asset.get("name") != backup_name:
                    continue
                try:
                    _draft_rename_asset(repo, tag, release_id, old_id, orig_name, runner)
                except DraftStateChangedError as draft_exc:
                    raise DraftStateChangedError(
                        f"Aborting rollback without further mutations after promotion error ({exc}): {draft_exc}"
                    ) from draft_exc
                except ReleaseUploadError as restore_exc:
                    rollback_errors.append(
                        f"could not restore backup {backup_name} -> {orig_name} (id={old_id}): "
                        f"{restore_exc}"
                    )

        # 3. Re-fetch live assets (with 1 retry) and verify EVERY original asset is back at orig_name.
        verified_by_id: dict[int, dict] | None = None
        if live_by_id is None:
            unrestored.append("initial live-state reconciliation fetch failed")
        else:
            try:
                verify_assets = _list_release_assets_with_retry(repo, release_id, runner, attempts=2)
                verified_by_id = {
                    aid: asset for asset in verify_assets if (aid := _valid_asset_id(asset)) is not None
                }
                for old_id, (orig_name, _backup_name) in planned_backups.items():
                    cur = verified_by_id.get(old_id)
                    if cur is None:
                        unrestored.append(f"{orig_name} (id={old_id}) missing from live release")
                    elif cur.get("name") != orig_name:
                        unrestored.append(
                            f"{orig_name} (id={old_id}) still named {cur.get('name')!r}"
                        )
                for staging_id, (_staging_name, final_name) in planned_promotions.items():
                    cur_staged = verified_by_id.get(staging_id)
                    if cur_staged is not None and cur_staged.get("name") == final_name:
                        unrestored.append(
                            f"staging asset id={staging_id} still occupies final name {final_name!r}"
                        )
            except ReleaseUploadError as verify_exc:
                unrestored.append(f"could not re-fetch live assets to verify restoration: {verify_exc}")

        # 4. ONLY delete our owned staging IDs once live verification succeeded AND unrestored is empty.
        if verified_by_id is not None and not unrestored:
            for staging_id, (staging_name, _final_name) in planned_promotions.items():
                if staging_id not in verified_by_id:
                    continue
                try:
                    _draft_delete_asset(repo, tag, release_id, staging_id, runner)
                except DraftStateChangedError as draft_exc:
                    raise DraftStateChangedError(
                        f"Aborting rollback staging cleanup without further mutations: {draft_exc}"
                    ) from draft_exc
                except ReleaseUploadError as delete_exc:
                    rollback_errors.append(
                        f"could not delete owned staging asset {staging_name} (id={staging_id}): "
                        f"{delete_exc}"
                    )

        if unrestored:
            parts = [
                f"CRITICAL: ROLLBACK INCOMPLETE after promotion error ({exc}); "
                f"original assets NOT verified restored: {'; '.join(unrestored)}"
            ]
            if rollback_errors:
                parts.append(f"additional rollback errors: {'; '.join(rollback_errors)}")
            raise ReleaseUploadError("; ".join(parts)) from exc

        if rollback_errors:
            raise ReleaseUploadError(
                f"Promotion failed ({exc}); rollback encountered errors: {'; '.join(rollback_errors)}"
            ) from exc

        raise ReleaseUploadError(
            f"{exc}; verified all original assets restored and cleaned up owned staging assets"
        ) from exc

    # Phase 4: Recheck draft state, verify EVERY promoted asset live, then delete backups + scoped stale assets.
    _assert_still_draft(repo, tag, release_id, runner)
    post_assets = list_release_assets(repo, release_id, runner)
    post_by_id = {
        aid: asset for asset in post_assets if (aid := _valid_asset_id(asset)) is not None
    }

    # Verify every promoted asset is live at final_name with uploaded state and exact expected size
    # BEFORE queueing or executing ANY backup deletion.
    verified_final_names: set[str] = set()
    for staging_id, (_staging_name, final_name) in planned_promotions.items():
        live_promoted = post_by_id.get(staging_id)
        if live_promoted is None:
            raise ReleaseUploadError(
                f"Promoted asset {final_name} (id={staging_id}) missing after promotion; "
                "refusing to delete backups"
            )
        if live_promoted.get("name") != final_name:
            raise ReleaseUploadError(
                f"Promoted asset id={staging_id} has unexpected name {live_promoted.get('name')!r} "
                f"(expected {final_name!r}); refusing to delete backups"
            )
        if live_promoted.get("state") != "uploaded":
            raise ReleaseUploadError(
                f"Promoted asset {final_name} (id={staging_id}) is not uploaded "
                f"(state={live_promoted.get('state')!r}); refusing to delete backups"
            )
        expected_size = expected_sizes[final_name]
        actual_size = live_promoted.get("size")
        if actual_size != expected_size:
            raise ReleaseUploadError(
                f"Promoted asset {final_name} (id={staging_id}) size mismatch "
                f"(expected {expected_size}, got {actual_size!r}); refusing to delete backups"
            )
        verified_final_names.add(final_name)

    owned_promoted_ids = set(planned_promotions.keys())
    delete_targets: list[tuple[int, str]] = []
    queued_ids: set[int] = set()

    # 1. Queue our own backup IDs first (confirming each still bears its backup name).
    for old_id, (_orig_name, backup_name) in planned_backups.items():
        live_backup = post_by_id.get(old_id)
        if live_backup is not None and live_backup.get("name") == backup_name and old_id not in queued_ids:
            delete_targets.append((old_id, backup_name))
            queued_ids.add(old_id)

    # 2. Sweep stale cross-run staging-* and backup-* ONLY for pre-existing assets matching verified_final_names.
    for asset in post_assets:
        asset_id = _valid_asset_id(asset)
        name = asset.get("name")
        if (
            asset_id is None
            or asset_id not in pre_existing_ids
            or asset_id in queued_ids
            or asset_id in owned_promoted_ids
            or not isinstance(name, str)
        ):
            continue
        if _is_stale_for_known_files(name, STALE_STAGING_PREFIX_RE, verified_final_names):
            delete_targets.append((asset_id, name))
            queued_ids.add(asset_id)
            continue
        if _is_stale_for_known_files(name, STALE_BACKUP_PREFIX_RE, verified_final_names):
            delete_targets.append((asset_id, name))
            queued_ids.add(asset_id)
            continue
        backup_match = STALE_BACKUP_RE.fullmatch(name)
        if backup_match:
            print(
                f"Preserving orphan backup asset {name}: {backup_match.group(1)} is not a verified packaged file.",
                flush=True,
            )

    delete_errors: list[str] = []
    deleted_count = 0
    for asset_id, name in delete_targets:
        try:
            _draft_delete_named_asset(repo, tag, release_id, asset_id, name, runner)
            deleted_count += 1
        except DraftStateChangedError:
            raise
        except ReleaseUploadError as exc:
            delete_errors.append(f"{name} (id={asset_id}): {exc}")

    if delete_errors:
        raise ReleaseUploadError(
            f"Promoted all assets for {tag}, but failed to delete backup/stale assets: "
            f"{'; '.join(delete_errors)}"
        )

    print(
        f"Updated draft release {tag}: promoted {len(files)} asset(s) "
        f"and removed {deleted_count} backup/stale asset(s).",
        flush=True,
    )


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description="Inspect and safely update draft GitHub Release assets."
    )
    sub = parser.add_subparsers(dest="command", required=True)

    p_check = sub.add_parser(
        "check-draft",
        help="Verify that the target release is absent or still a draft.",
    )
    p_check.add_argument("--repo", required=True, help="Repository in OWNER/REPO format")
    p_check.add_argument("--tag", required=True, help="Release tag (for example v0.3.9)")

    p_upload = sub.add_parser(
        "upload",
        help="Create a draft release or stage-and-promote assets onto an existing draft.",
    )
    p_upload.add_argument("--repo", required=True, help="Repository in OWNER/REPO format")
    p_upload.add_argument("--tag", required=True, help="Release tag (for example v0.3.9)")
    p_upload.add_argument("--sha", required=True, help="40-hex target commit SHA")
    p_upload.add_argument("--title", required=True, help="Release title")
    p_upload.add_argument(
        "--prerelease",
        action="store_true",
        help="Mark newly created draft release as a prerelease",
    )
    p_upload.add_argument(
        "--dist-dir",
        required=True,
        type=Path,
        help="Directory containing packaged release assets",
    )
    p_upload.add_argument("--run-id", required=True, help="GitHub Actions run ID")
    p_upload.add_argument("--run-attempt", required=True, help="GitHub Actions run attempt")

    return parser


def main(argv: Sequence[str] | None = None, runner: Runner = default_runner) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    try:
        if args.command == "check-draft":
            check_draft(repo=args.repo, tag=args.tag, runner=runner)
        elif args.command == "upload":
            upload_release_assets(
                repo=args.repo,
                tag=args.tag,
                sha=args.sha,
                title=args.title,
                dist_dir=args.dist_dir,
                run_id=args.run_id,
                run_attempt=args.run_attempt,
                prerelease=args.prerelease,
                runner=runner,
            )
        else:
            raise ReleaseUploadError(f"Unknown command: {args.command}")
    except ReleaseUploadError as exc:
        emit_error(str(exc))
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
