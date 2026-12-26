#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace brianslinux::desktop {

struct WaylandSessionEnv {
    std::string xdg_session_type   = "wayland";
    std::string xdg_current_desktop = "BriansLinux";
    std::string wayland_display    = "wayland-0";
    std::string cgroup_slice       = "interactive.slice";
    uint32_t    sched_ext_dsq      = 100; // BRIANS_DSQ_INTERACTIVE
    bool        zero_io_ring_ready = false;
};

// Launches the BriansLinux Wayland Desktop Session pinned to BRIANS_DSQ_INTERACTIVE
class WaylandDesktopSession {
public:
    WaylandDesktopSession() = default;

    void initialize_environment(bool zero_io_available) {
        env_.zero_io_ring_ready = zero_io_available;
        autostart_daemons_ = {
            "/usr/bin/pipewire",
            "/usr/bin/wireplumber",
            "/usr/bin/triad-wayland-bar",
            "/usr/bin/omnibusd"
        };
        active_ = true;
    }

    [[nodiscard]] const WaylandSessionEnv& env() const noexcept { return env_; }
    [[nodiscard]] const std::vector<std::string>& daemons() const noexcept { return autostart_daemons_; }
    [[nodiscard]] bool is_active() const noexcept { return active_; }

private:
    WaylandSessionEnv        env_{};
    std::vector<std::string> autostart_daemons_;
    bool                     active_ = false;
};

} // namespace brianslinux::desktop
