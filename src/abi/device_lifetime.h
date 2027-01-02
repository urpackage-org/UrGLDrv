#pragma once

#include <cstddef>

namespace urgl {

// Engine resize and window calls can call Exit synchronously. Exit detaches the
// render state right away, but the caller may still be using it until it unwinds.
template<class Device, class State>
class DeviceCall {
public:
    using Cleanup = void (*)(Device*, State*);

    DeviceCall(Device* device, Cleanup cleanup) noexcept : cleanup_(cleanup) {
        if (depth_ < kMaxDepth) {
            entry_ = &entries_[depth_++];
            *entry_ = {device, nullptr, true};
        }
    }

    ~DeviceCall() noexcept {
        if (!entry_) return;
        // Keep this entry registered through any callbacks made by cleanup.
        if (entry_->detached) RunCleanup(cleanup_, entry_->device, entry_->detached);
        *entry_ = {};
        --depth_;
    }

    DeviceCall(const DeviceCall&) = delete;
    DeviceCall& operator=(const DeviceCall&) = delete;

    static bool Active(const Device* device) noexcept {
        // Reject further engine calls if every slot is already in use.
        return depth_ == kMaxDepth || Find(device);
    }
    bool Cancelled() const noexcept {
        return !entry_ || entry_->detached || !entry_->ownerAlive;
    }

    static bool OwnerAlive(const Device* device) noexcept {
        const auto* entry = Find(device);
        // An unregistered Exit at maximum depth cannot prove the owner survived.
        return entry ? entry->ownerAlive : depth_ < kMaxDepth;
    }

    static void ForgetOwner(const Device* device) noexcept {
        for (std::size_t i = 0; i < depth_; ++i) {
            if (entries_[i].device == device) entries_[i].ownerAlive = false;
        }
    }

    static void DeferCleanup(Device* device, State* detached, Cleanup cleanup) noexcept {
        if (!detached) return;
        if (auto* outer = Find(device)) {
            outer->detached = detached;
            return;
        }
        DeviceCall call(device, cleanup);
        if (call.entry_) call.entry_->detached = detached;
        else RunCleanup(cleanup, device, detached);
    }

private:
    struct Entry {
        Device* device;
        State* detached;
        bool ownerAlive;
    };

    static Entry* Find(const Device* device) noexcept {
        // The earliest caller has the longest-lived reference.
        for (std::size_t i = 0; i < depth_; ++i) {
            if (entries_[i].device == device) return &entries_[i];
        }
        return nullptr;
    }

    static void RunCleanup(Cleanup cleanup, Device* device, State* state) noexcept {
        try {
            cleanup(device, state);
        } catch (...) {
            // Exceptions from teardown cannot cross an engine hook.
        }
    }

    // One slot per nested renderer, not per frame. No heap allocation or
    // addresses of local guards in persistent storage, even during shutdown.
    static constexpr std::size_t kMaxDepth = 32;
    static inline thread_local Entry entries_[kMaxDepth]{};
    static inline thread_local std::size_t depth_ = 0;
    Entry* entry_ = nullptr;
    Cleanup cleanup_;
};

} // namespace urgl
