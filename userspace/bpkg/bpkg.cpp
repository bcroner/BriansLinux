#include "bpkg.hpp"
#include <cassert>
#include <iostream>
#include <string_view>

using namespace brianslinux::pkg;

int main(int argc, char** argv) {
    AtomicPackageStore store;
    assert(store.install_atomic("brians-kernel-sched-ext", "0.1.0", "ELF_BPF_V1") == 1);
    assert(store.install_atomic("triados-wayland-shell",   "0.2.0", "ELF_WAYLAND_V2") == 2);
    store.rollback_to(1);
    assert(store.current_generation().generation_id == 1 && store.current_generation().manifest.size() == 1);

    if (argc > 1 && std::string_view(argv[1]) == "--self-test") {
        std::cout << "[PASS] bpkg: Atomic package install & generation rollback verified.\n";
    } else {
        std::cout << "BriansLinux bpkg — Active Generation: " << store.current_generation().generation_id << "\n";
    }
    return 0;
}
