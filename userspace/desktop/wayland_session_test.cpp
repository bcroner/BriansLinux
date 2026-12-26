#include "brians_wayland_session.hpp"
#include <cassert>
#include <iostream>

int main() {
    using namespace brianslinux::desktop;

    WaylandDesktopSession session;
    session.initialize_environment(/*zero_io_available=*/true);

    assert(session.is_active());
    assert(session.env().xdg_session_type == "wayland");
    assert(session.env().sched_ext_dsq == 100);
    assert(session.env().zero_io_ring_ready);
    assert(session.daemons().size() == 4);

    std::cout << "[PASS] WaylandDesktopSession: interactive.slice (DSQ 100) & zero-copy desktop session verified.\n";
    return 0;
}
