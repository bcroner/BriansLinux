// SPDX-License-Identifier: Apache-2.0 OR GPL-3.0-only
// brians-init: PID 1 for BriansLinux, and an ordinary supervisor when run as anything else.
#include "supervisor.hpp"

#include <cerrno>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/wait.h>
#include <unistd.h>

using namespace brianslinux::init;

namespace {

constexpr const char* kUnitDir = "/etc/brians-init";
constexpr const char* kCgroupRoot = "/sys/fs/cgroup";

void mount_one(const char* type, const char* target, unsigned long flags, const char* data = "") {
    mkdir(target, 0755);
    if (mount(type, target, type, flags, data) != 0 && errno != EBUSY)
        std::cerr << "brians-init: mount " << target << ": " << strerror(errno) << "\n";
}

std::string read_line(const char* path) {
    std::ifstream in(path);
    std::string s;
    std::getline(in, s);
    return s;
}

void setup_pid1() {
    mount_one("devtmpfs", "/dev", MS_NOSUID);
    // The kernel leaves us without stdio if the initramfs has no /dev/console.
    if (fcntl(2, F_GETFD) < 0) {
        int fd = open("/dev/console", O_RDWR | O_NOCTTY);
        for (int i = 0; i < 3; ++i)
            if (fd >= 0 && fd != i) dup2(fd, i);
        if (fd > 2) close(fd);
    }
    mount_one("proc", "/proc", MS_NOSUID | MS_NODEV | MS_NOEXEC);
    mount_one("sysfs", "/sys", MS_NOSUID | MS_NODEV | MS_NOEXEC);
    mount_one("tmpfs", "/run", MS_NOSUID | MS_NODEV, "mode=0755");
    mount_one("tmpfs", "/tmp", MS_NOSUID | MS_NODEV, "mode=1777");
    mount_one("devpts", "/dev/pts", MS_NOSUID | MS_NOEXEC, "gid=5,mode=620,ptmxmode=666");
    mount_one("tmpfs", "/dev/shm", MS_NOSUID | MS_NODEV, "mode=1777");
    mount_one("cgroup2", kCgroupRoot, MS_NOSUID | MS_NODEV | MS_NOEXEC);
    mount_one("bpf", "/sys/fs/bpf", MS_NOSUID | MS_NODEV | MS_NOEXEC, "mode=0700");
    reboot(RB_DISABLE_CAD); // Ctrl-Alt-Del sends us SIGINT instead of resetting at once
    umask(022);
}

void setup_cgroups(const std::string& root) {
    // One controller per write: a kernel without one of them would reject them all.
    for (const char* c : {"+cpu", "+memory", "+pids", "+io"}) {
        std::ofstream(root + "/cgroup.subtree_control") << c;
    }
    for (const char* s : {"system.slice", "interactive.slice", "ai.slice", "hypervisor.slice"})
        mkdir((root + "/" + s).c_str(), 0755);
}

[[noreturn]] void finish_pid1(ShutdownKind kind) {
    sync();
    kill(-1, SIGTERM);
    usleep(200000);
    kill(-1, SIGKILL);
    while (waitpid(-1, nullptr, WNOHANG) > 0) {}

    // Unmount real filesystems, innermost first, so they are clean on the next boot.
    std::vector<std::string> targets;
    std::ifstream mounts("/proc/mounts");
    for (std::string dev, dir, rest; mounts >> dev >> dir && std::getline(mounts, rest);)
        if (dev.starts_with("/dev/")) targets.push_back(dir);
    for (auto it = targets.rbegin(); it != targets.rend(); ++it)
        if (umount2(it->c_str(), 0) != 0)
            mount(nullptr, it->c_str(), nullptr, MS_REMOUNT | MS_RDONLY, nullptr);
    sync();
    std::cout << "brians-init: goodbye" << std::endl;
    int how = kind == ShutdownKind::reboot ? RB_AUTOBOOT : kind == ShutdownKind::halt ? RB_HALT_SYSTEM : RB_POWER_OFF;
    reboot(how);
    for (;;) pause();
}

int check(const std::string& dir) {
    UnitGraph g = load_units(dir, nullptr);
    auto waves = g.boot_waves();
    for (size_t i = 0; i < waves.size(); ++i) {
        std::cout << "wave " << i + 1 << ":";
        for (const auto& n : waves[i]) std::cout << " " << n;
        std::cout << "\n";
    }
    std::cout << g.units().size() << " units, no errors\n";
    return 0;
}

int supervise(const std::string& units, SupervisorConfig cfg, ShutdownKind& kind) {
    std::vector<std::string> errors;
    UnitGraph g = load_units(units, &errors);
    for (const auto& e : errors) std::cerr << "brians-init: ignoring unit: " << e << "\n";
    Supervisor sup(std::move(g), std::move(cfg));
    kind = sup.run();
    return 0;
}

int run_pid1() {
    setup_pid1();
    std::cout << "brians-init: BriansLinux, PID 1" << std::endl;
    setup_cgroups(kCgroupRoot);
    ShutdownKind kind = ShutdownKind::poweroff;
    try {
        SupervisorConfig cfg;
        cfg.pid1 = true;
        cfg.cgroup_root = kCgroupRoot;
        cfg.kernel_cmdline = read_line("/proc/cmdline");
        supervise(kUnitDir, std::move(cfg), kind);
    } catch (const std::exception& e) {
        // PID 1 must not exit, or the kernel panics. Give the operator a shell instead.
        std::cerr << "brians-init: " << e.what() << "\nbrians-init: starting an emergency shell\n";
        sigset_t none;
        sigemptyset(&none);
        sigprocmask(SIG_SETMASK, &none, nullptr);
        if (pid_t pid = fork(); pid == 0) {
            setsid();
            execl("/bin/sh", "sh", nullptr);
            _exit(127);
        } else if (pid > 0) {
            waitpid(pid, nullptr, 0);
        }
        kind = ShutdownKind::reboot;
    }
    finish_pid1(kind);
}

int usage(int rc) {
    std::cout << "usage: brians-init                      as PID 1: boot the system\n"
                 "       brians-init --check DIR          validate units and show their start order\n"
                 "       brians-init --supervise DIR --run-dir DIR [--cgroup-root DIR]\n"
                 "                                        run units as an ordinary process\n";
    return rc;
}

} // namespace

int main(int argc, char** argv) {
    if (getpid() == 1) return run_pid1();
    try {
        std::string units;
        SupervisorConfig cfg;
        cfg.run_dir.clear();
        for (int i = 1; i < argc; ++i) {
            std::string a = argv[i];
            if (a == "--help") return usage(0);
            if (i + 1 >= argc) return usage(2);
            if (a == "--check") return check(argv[i + 1]);
            if (a == "--supervise") units = argv[++i];
            else if (a == "--run-dir") cfg.run_dir = argv[++i];
            else if (a == "--cgroup-root") cfg.cgroup_root = argv[++i];
            else return usage(2);
        }
        if (units.empty() || cfg.run_dir.empty()) return usage(2);
        cfg.kernel_cmdline = read_line("/proc/cmdline");
        if (!cfg.cgroup_root.empty()) setup_cgroups(cfg.cgroup_root);
        ShutdownKind kind;
        return supervise(units, std::move(cfg), kind);
    } catch (const std::exception& e) {
        std::cerr << "brians-init: " << e.what() << "\n";
        return 1;
    }
}
