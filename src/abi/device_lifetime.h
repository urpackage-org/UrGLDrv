#pragma once

namespace urgl {

// Engine resize and window calls can call Exit synchronously. Exit detaches the
// render state right away, but the caller may still be using it until it unwinds.
template<class Device, class State>
class DeviceCall {
public:
    using Cleanup = void (*)(Device*, State*);

    DeviceCall(Device* device, Cleanup cleanup) noexcept
        : device_(device), cleanup_(cleanup), previous_(active_) {
        active_ = this;
    }

    ~DeviceCall() noexcept {
        if (detached_) {
            try {
                cleanup_(device_, detached_);
            } catch (...) {
                // Exceptions from teardown cannot cross an engine hook.
            }
        }
        active_ = previous_;
    }

    DeviceCall(const DeviceCall&) = delete;
    DeviceCall& operator=(const DeviceCall&) = delete;

    static bool Active(const Device* device) noexcept { return Find(device) != nullptr; }
    bool Cancelled() const noexcept { return detached_ != nullptr || !ownerAlive_; }

    static bool OwnerAlive(const Device* device) noexcept {
        const auto* call = Find(device);
        return !call || call->ownerAlive_;
    }

    static void ForgetOwner(const Device* device) noexcept {
        for (auto* call = active_; call; call = call->previous_) {
            if (call->device_ == device) call->ownerAlive_ = false;
        }
    }

    static void DeferCleanup(Device* device, State* detached, Cleanup cleanup) noexcept {
        if (!detached) return;
        if (auto* call = Find(device)) {
            call->detached_ = detached;
            return;
        }
        DeviceCall call(device, cleanup);
        call.detached_ = detached;
    }

private:
    static DeviceCall* Find(const Device* device) noexcept {
        DeviceCall* match = nullptr;
        for (auto* call = active_; call; call = call->previous_) {
            if (call->device_ == device) match = call;
        }
        // The earliest caller on this thread has the longest-lived reference.
        return match;
    }

    static inline thread_local DeviceCall* active_ = nullptr;
    Device* device_;
    Cleanup cleanup_;
    DeviceCall* previous_;
    State* detached_ = nullptr;
    bool ownerAlive_ = true;
};

} // namespace urgl
