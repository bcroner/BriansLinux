// SPDX-License-Identifier: Apache-2.0 OR GPL-3.0-only
// brians-session: runs a Wayland desktop session. Starts the first installed compositor
// from session.conf, waits until its socket accepts connections, starts the session
// daemons, and takes everything down again when the compositor exits.
#include "session_config.hpp"

#include <cerrno>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <poll.h>
#include <sys/prctl.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

using namespace brianslinux;
namespace fs = std::filesystem;

namespace {

bool installed(const std::string& p) { return access(p.c_str(), X_OK) == 0; }

pid_t spawn(const std::vector<std::string>& cmd) {
    std::vector<char*> argv;
    for (const auto& a : cmd) argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);
    pid_t pid = fork();
    if (pid == 0) {
        setpgid(0, 0);
        sigset_t none;
        sigemptyset(&none);
        sigprocmask(SIG_SETMASK, &none, nullptr);
        prctl(PR_SET_PDEATHSIG, SIGTERM);
        execv(argv[0], argv.data());
        dprintf(2, "brians-session: %s: %s\n", argv[0], strerror(errno));
        _exit(127);
    }
    return pid;
}

bool accepts_connections(const fs::path& sock) {
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    const std::string s = sock.string();
    if (s.size() >= sizeof(a.sun_path)) return false;
    memcpy(a.sun_path, s.c_str(), s.size() + 1);
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    bool ok = fd >= 0 && connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == 0;
    if (fd >= 0) close(fd);
    return ok;
}

std::set<std::string> live_displays(const fs::path& dir) {
    std::set<std::string> out;
    for (const auto& e : fs::directory_iterator(dir)) {
        std::string n = e.path().filename();
        if (n.starts_with("wayland-") && !n.ends_with(".lock") && e.is_socket() && accepts_connections(e.path())) out.insert(n);
    }
    return out;
}

fs::path runtime_dir() {
    if (const char* x = getenv("XDG_RUNTIME_DIR"); x && *x) return x;
    fs::path d = "/run/user/" + std::to_string(getuid());
    fs::create_directories(d);
    struct stat st;
    if (stat(d.c_str(), &st) != 0 || st.st_uid != getuid()) throw std::runtime_error(d.string() + " isn't ours");
    fs::permissions(d, fs::perms::owner_all);
    setenv("XDG_RUNTIME_DIR", d.c_str(), 1);
    return d;
}

// Under brians-init we are in interactive.slice already; from a login manager, try to get there.
void join_interactive_slice() {
    std::string cur;
    std::ifstream in("/proc/self/cgroup");
    std::getline(in, cur);
    if (cur.find("/interactive.slice") != std::string::npos) return;
    const std::string d = "/sys/fs/cgroup/interactive.slice/session-" + std::to_string(getpid());
    if (mkdir(d.c_str(), 0755) != 0) return;
    std::ofstream(d + "/cgroup.procs") << getpid();
}

int run(const std::string& conf) {
    std::ifstream in(conf);
    if (!in) throw std::runtime_error("cannot read " + conf);
    const auto cfg = desktop::parse_session(in);
    const auto comp = desktop::choose_compositor(cfg, installed);
    if (!comp) {
        std::string tried;
        for (const auto& c : cfg.compositors) tried += " " + c[0];
        throw std::runtime_error("no compositor installed; looked for" + tried);
    }

    int notify = -1;
    if (const char* n = getenv("NOTIFY_FD")) {
        notify = atoi(n);
        if (notify > 2) fcntl(notify, F_SETFD, FD_CLOEXEC);
        unsetenv("NOTIFY_FD");
    }
    join_interactive_slice();
    const fs::path rt = runtime_dir();
    setenv("XDG_SESSION_TYPE", "wayland", 1);
    setenv("XDG_CURRENT_DESKTOP", "BriansLinux", 1);
    if (access("/dev/brians_zero_io", R_OK | W_OK) == 0) setenv("BRIANS_ZERO_IO", "/dev/brians_zero_io", 1);
    for (const auto& e : cfg.env) setenv(e.substr(0, e.find('=')).c_str(), e.substr(e.find('=') + 1).c_str(), 1);

    sigset_t mask;
    sigemptyset(&mask);
    for (int s : {SIGCHLD, SIGTERM, SIGINT}) sigaddset(&mask, s);
    sigprocmask(SIG_BLOCK, &mask, nullptr);
    const int sfd = signalfd(-1, &mask, SFD_CLOEXEC | SFD_NONBLOCK);

    const auto before = live_displays(rt);
    std::map<pid_t, std::string> children;
    const pid_t compositor = spawn(*comp);
    if (compositor < 0) throw std::runtime_error("cannot start " + (*comp)[0]);
    children[compositor] = (*comp)[0];
    std::cout << "brians-session: started " << (*comp)[0] << std::endl;

    bool ready = false, stopping = false;
    int rc = 0, ticks = 0;
    auto stop_all = [&](int sig) {
        for (const auto& [pid, n] : children)
            if (kill(-pid, sig) != 0) kill(pid, sig);
    };
    while (!children.empty()) {
        pollfd p{sfd, POLLIN, 0};
        poll(&p, 1, ready && !stopping ? -1 : 50);
        ++ticks;
        signalfd_siginfo si;
        while (read(sfd, &si, sizeof(si)) == sizeof(si)) {
            if (si.ssi_signo != SIGCHLD && !stopping) {
                stopping = true;
                ticks = 0;
                stop_all(SIGTERM);
            }
        }
        int status;
        for (pid_t pid; (pid = waitpid(-1, &status, WNOHANG)) > 0;) {
            auto it = children.find(pid);
            if (it == children.end()) continue;
            std::cout << "brians-session: " << it->second << " ended" << std::endl;
            children.erase(it);
            if (pid == compositor && !stopping) {
                rc = WIFEXITED(status) ? WEXITSTATUS(status) : 1;
                if (!ready && rc == 0) rc = 1;
                stopping = true;
                ticks = 0;
                stop_all(SIGTERM);
            }
        }
        if (stopping) {
            if (ticks > 60) stop_all(SIGKILL); // about 3 s
            continue;
        }
        if (ready) continue;

        std::string display;
        for (const auto& d : live_displays(rt))
            if (!before.contains(d)) display = d;
        if (!display.empty()) {
            ready = true;
            setenv("WAYLAND_DISPLAY", display.c_str(), 1);
            std::cout << "brians-session: compositor ready on " << display << std::endl;
            for (const auto& d : cfg.daemons) {
                if (!installed(d[0])) {
                    std::cout << "brians-session: " << d[0] << " isn't installed, skipping it" << std::endl;
                    continue;
                }
                if (pid_t pid = spawn(d); pid > 0) children[pid] = d[0];
            }
            if (notify > 2) {
                if (write(notify, "READY=1\n", 8) != 8) std::cerr << "brians-session: notify failed\n";
                close(notify);
                notify = -1;
            }
        } else if (ticks > 600) { // about 30 s
            std::cerr << "brians-session: the compositor opened no Wayland socket\n";
            rc = 1;
            stopping = true;
            ticks = 0;
            stop_all(SIGTERM);
        }
    }
    return rc;
}
} // namespace

int main(int argc, char** argv) {
    std::string conf = "/etc/brianslinux/session.conf";
    if (argc == 3 && std::string(argv[1]) == "--config") conf = argv[2];
    else if (argc != 1) {
        std::cout << "usage: brians-session [--config FILE]\n";
        return argc == 2 && std::string(argv[1]) == "--help" ? 0 : 2;
    }
    try {
        return run(conf);
    } catch (const std::exception& e) {
        std::cerr << "brians-session: " << e.what() << "\n";
        return 1;
    }
}
