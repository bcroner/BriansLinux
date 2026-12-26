#include "brians_init.hpp"
#include <cassert>
#include <iostream>
#include <string_view>

using namespace brianslinux::init;

int main(int argc, char** argv) {
    ParallelInitGraph graph;
    graph.register_unit({"udev-early",    "/sbin/udevd",            "system.slice",      {}});
    graph.register_unit({"cgroups-v2",    "/sbin/cgroup-setup",     "system.slice",      {}});
    graph.register_unit({"sched-ext-bpf", "/sbin/bpftool-sched",    "system.slice",      {"cgroups-v2"}});
    graph.register_unit({"wayland-comp",  "/usr/bin/triad-wayland", "interactive.slice", {"udev-early", "sched-ext-bpf"}});
    graph.register_unit({"kvm-daemon",    "/usr/bin/omnibusd",      "ai.slice",          {"udev-early", "sched-ext-bpf"}});

    auto waves = graph.resolve_boot_waves();
    size_t booted = graph.boot_all();
    assert(waves.size() == 3 && booted == 5);

    if (argc > 1 && std::string_view(argv[1]) == "--self-test") {
        std::cout << "[PASS] brians-init (PID 1): 5 services resolved into 3 parallel boot waves.\n";
    } else {
        std::cout << "BriansLinux PID 1 (brians-init) active. Services online: " << booted << "\n";
    }
    return 0;
}
