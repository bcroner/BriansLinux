// SPDX-License-Identifier: Apache-2.0 OR GPL-3.0-only
#include "supervisor.hpp"

#include <cerrno>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/prctl.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

namespace brianslinux::init {

namespace {
using namespace std::chrono_literals;

constexpr auto   kRestartWindow = 30s;
constexpr size_t kRestartLimit = 5; // starts within the window before giving up

bool write_file(const std::string& path, std::string_view text) {
    int fd = open(path.c_str(), O_WRONLY | O_CLOEXEC);
    if (fd < 0) return false;
    bool ok = write(fd, text.data(), text.size()) == static_cast<ssize_t>(text.size());
    close(fd);
    return ok;
}

std::string describe_exit(int status) {
    if (WIFSIGNALED(status)) return std::string("killed by signal ") + std::to_string(WTERMSIG(status));
    int code = WEXITSTATUS(status);
    if (code == 127) return "could not be executed";
    return "exited with status " + std::to_string(code);
}

[[nodiscard]] bool has_word(const std::string& text, const std::string& word) {
    std::istringstream in(text);
    for (std::string w; in >> w;)
        if (w == word) return true;
    return false;
}
} // namespace

const char* Supervisor::state_name(State s) {
    switch (s) {
    case State::waiting:  return "waiting";
    case State::starting: return "starting";
    case State::up:       return "up";
    case State::done:     return "done";
    case State::backoff:  return "backoff";
    case State::stopping: return "stopping";
    case State::stopped:  return "stopped";
    case State::failed:   return "failed";
    case State::skipped:  return "skipped";
    }
    return "?";
}

void Supervisor::log(const std::string& msg) const {
    std::cout << "brians-init: " << msg << std::endl;
}

Supervisor::Supervisor(UnitGraph graph, SupervisorConfig cfg) : cfg_(std::move(cfg)) {
    (void)graph.boot_waves(); // rejects cycles and dangling Requires=
    for (const auto& [name, u] : graph.units()) services_[name].unit = u;

    std::filesystem::create_directories(cfg_.run_dir + "/log");
    if (!cfg_.pid1) prctl(PR_SET_CHILD_SUBREAPER, 1);

    sigset_t mask;
    sigemptyset(&mask);
    for (int s : {SIGCHLD, SIGTERM, SIGINT, SIGUSR1, SIGUSR2}) sigaddset(&mask, s);
    sigprocmask(SIG_BLOCK, &mask, nullptr);
    signal(SIGPIPE, SIG_IGN);
    signal_fd_ = signalfd(-1, &mask, SFD_CLOEXEC | SFD_NONBLOCK);
    if (signal_fd_ < 0) throw std::runtime_error(std::string("signalfd: ") + strerror(errno));

    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    std::string path = cfg_.run_dir + "/control";
    if (path.size() >= sizeof(addr.sun_path)) throw std::runtime_error("run dir path too long");
    memcpy(addr.sun_path, path.c_str(), path.size() + 1);
    unlink(path.c_str());
    control_fd_ = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    mode_t old = umask(0177); // only root (or this user) may control services
    bool ok = control_fd_ >= 0 && bind(control_fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0 &&
              listen(control_fd_, 8) == 0;
    umask(old);
    if (!ok) throw std::runtime_error("control socket " + path + ": " + strerror(errno));
}

Supervisor::~Supervisor() {
    for (auto& [n, s] : services_) close_notify(s);
    if (signal_fd_ >= 0) close(signal_fd_);
    if (control_fd_ >= 0) close(control_fd_);
    unlink((cfg_.run_dir + "/control").c_str());
}

std::string Supervisor::cgroup_dir(const Service& s) const {
    return cfg_.cgroup_root + "/" + s.unit.slice + "/" + s.unit.name;
}

void Supervisor::settle() {
    if (shutdown_ != ShutdownKind::none) return;
    auto settled = [&](const std::string& d) {
        auto it = services_.find(d);
        if (it == services_.end()) return true;
        State st = it->second.state;
        return st != State::waiting && st != State::starting && st != State::backoff && st != State::stopping;
    };
    for (bool changed = true; changed;) {
        changed = false;
        for (auto& [name, s] : services_) {
            if (s.state != State::waiting) continue;
            const auto& u = s.unit;
            if (!std::all_of(u.after.begin(), u.after.end(), settled) ||
                !std::all_of(u.requires_.begin(), u.requires_.end(), settled))
                continue;
            changed = true;

            std::string why;
            for (const auto& r : u.requires_) {
                State st = services_.at(r).state;
                if (st != State::up && st != State::done) why = "needs " + r + ", which is " + state_name(st);
            }
            if (why.empty() && !u.condition_cmdline.empty() && !has_word(cfg_.kernel_cmdline, u.condition_cmdline))
                why = "'" + u.condition_cmdline + "' not on the kernel command line";
            if (why.empty() && !u.condition_path.empty() && access(u.condition_path.c_str(), F_OK) != 0)
                why = u.condition_path + " doesn't exist";
            if (!why.empty()) {
                s.state = State::skipped;
                s.note = why;
                log("skipped " + name + ": " + why);
                continue;
            }
            start(s);
        }
    }
    if (!boot_reported_ && std::all_of(services_.begin(), services_.end(), [&](const auto& kv) {
            return settled(kv.first);
        })) {
        boot_reported_ = true;
        std::map<State, int> n;
        for (const auto& [name, s] : services_) ++n[s.state];
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - began_).count();
        log("boot complete in " + std::to_string(ms) + " ms: " + std::to_string(n[State::up]) + " up, " +
            std::to_string(n[State::done]) + " done, " + std::to_string(n[State::skipped]) + " skipped, " +
            std::to_string(n[State::failed]) + " failed");
    }
}

void Supervisor::start(Service& s) {
    const auto now = Clock::now();
    while (!s.recent.empty() && now - s.recent.front() > kRestartWindow) s.recent.pop_front();
    if (s.recent.size() >= kRestartLimit) {
        fail(s, "started " + std::to_string(kRestartLimit) + " times in 30 s");
        return;
    }
    s.recent.push_back(now);
    s.note.clear();
    s.killed = false;
    s.order = next_order_++;

    int pipefd[2] = {-1, -1};
    if (s.unit.type == ServiceType::notify && pipe2(pipefd, O_CLOEXEC | O_NONBLOCK) != 0) {
        fail(s, std::string("pipe: ") + strerror(errno));
        return;
    }

    std::string cg;
    if (!cfg_.cgroup_root.empty()) {
        cg = cgroup_dir(s);
        std::error_code ec;
        std::filesystem::create_directories(cg, ec);
        if (ec) cg.clear();
    }

    // Everything that allocates happens before fork().
    std::vector<std::string> env = s.unit.env;
    auto has = [&](std::string_view key) {
        return std::any_of(env.begin(), env.end(), [&](const std::string& e) { return e.starts_with(key); });
    };
    if (!has("PATH=")) env.push_back("PATH=/usr/sbin:/usr/bin:/sbin:/bin:/var/lib/bpkg/current/root/usr/bin:/var/lib/bpkg/current/root/bin");
    if (!has("HOME=")) env.push_back("HOME=/root");
    if (!has("TERM=")) env.push_back("TERM=linux");
    if (pipefd[1] >= 0) env.push_back("NOTIFY_FD=" + std::to_string(pipefd[1]));
    std::vector<char*> argv, envp;
    for (const auto& a : s.unit.exec) argv.push_back(const_cast<char*>(a.c_str()));
    for (const auto& e : env) envp.push_back(const_cast<char*>(e.c_str()));
    argv.push_back(nullptr);
    envp.push_back(nullptr);
    const std::string log_path = cfg_.run_dir + "/log/" + s.unit.name + ".log";
    const std::string procs = cg.empty() ? "" : cg + "/cgroup.procs";

    pid_t pid = fork();
    if (pid < 0) {
        int err = errno;
        if (pipefd[0] >= 0) { close(pipefd[0]); close(pipefd[1]); }
        fail(s, std::string("fork: ") + strerror(err));
        return;
    }
    if (pid == 0) {
        setsid();
        // Join the cgroup before exec so nothing the service starts can escape it.
        if (!procs.empty()) {
            int fd = open(procs.c_str(), O_WRONLY | O_CLOEXEC);
            if (fd >= 0) {
                if (write(fd, "0", 1) != 1) { /* runs in our own cgroup instead */ }
                close(fd);
            }
        }
        int in = -1, out = -1;
        if (s.unit.console) {
            if (cfg_.pid1) in = out = open("/dev/console", O_RDWR | O_NOCTTY);
            else { in = 0; out = 1; }
        }
        if (in < 0) in = open("/dev/null", O_RDONLY);
        if (out < 0) out = open(log_path.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0640);
        if (in >= 0) dup2(in, 0);
        if (out >= 0) { dup2(out, 1); dup2(out, 2); }
        if (in > 2) close(in);
        if (out > 2 && out != in) close(out);
        if (pipefd[1] >= 0) fcntl(pipefd[1], F_SETFD, 0);

        sigset_t none;
        sigemptyset(&none);
        sigprocmask(SIG_SETMASK, &none, nullptr);
        signal(SIGPIPE, SIG_DFL);
        execve(argv[0], argv.data(), envp.data());
        dprintf(2, "exec %s: %s\n", argv[0], strerror(errno));
        _exit(127);
    }

    s.pid = pid;
    if (pipefd[1] >= 0) {
        close(pipefd[1]);
        s.notify_fd = pipefd[0];
    }
    if (s.unit.type == ServiceType::simple) {
        became_up(s);
    } else {
        s.state = State::starting;
        s.deadline = now + std::chrono::seconds(s.unit.start_timeout_s);
        log("starting " + s.unit.name + " (pid " + std::to_string(pid) + ")");
    }
}

void Supervisor::became_up(Service& s) {
    s.state = State::up;
    log("up " + s.unit.name + " (pid " + std::to_string(s.pid) + ", " + s.unit.slice + ")");
}

void Supervisor::fail(Service& s, std::string why) {
    s.state = State::failed;
    log("failed " + s.unit.name + ": " + why);
    s.note = std::move(why);
}

void Supervisor::signal_service(const Service& s, int sig) const {
    // The process group it leads, or just it if it hasn't got as far as setsid() yet.
    if (s.pid > 0 && kill(-s.pid, sig) != 0) kill(s.pid, sig);
    if (sig == SIGKILL) kill_leftovers(s);
}

void Supervisor::kill_leftovers(const Service& s) const {
    if (!cfg_.cgroup_root.empty()) write_file(cgroup_dir(s) + "/cgroup.kill", "1");
}

void Supervisor::stop(Service& s) {
    switch (s.state) {
    case State::starting:
    case State::up:
        s.state = State::stopping;
        s.deadline = Clock::now() + std::chrono::seconds(s.unit.stop_timeout_s);
        if (s.unit.console) signal_service(s, SIGHUP); // interactive shells ignore SIGTERM
        signal_service(s, SIGTERM);
        break;
    case State::waiting:
    case State::backoff:
    case State::done:
        s.state = State::stopped;
        break;
    default:
        break;
    }
}

void Supervisor::close_notify(Service& s) {
    if (s.notify_fd >= 0) close(s.notify_fd);
    s.notify_fd = -1;
    s.notify_buf.clear();
}

void Supervisor::on_notify(Service& s) {
    char buf[256];
    ssize_t n = read(s.notify_fd, buf, sizeof(buf));
    if (n < 0 && (errno == EAGAIN || errno == EINTR)) return;
    if (n > 0) s.notify_buf.append(buf, static_cast<size_t>(n));
    bool ready = s.notify_buf.find("READY=1\n") != std::string::npos;
    if (ready && s.state == State::starting) became_up(s);
    // On EOF without READY the start timeout or the exit status decides.
    if (n <= 0 || ready || s.notify_buf.size() > 4096) close_notify(s);
}

void Supervisor::reap() {
    int status;
    for (pid_t pid; (pid = waitpid(-1, &status, WNOHANG)) > 0;) {
        for (auto& [name, s] : services_) {
            if (s.pid == pid) {
                on_exit(s, status);
                break;
            }
        }
        // Anything else is an orphan that was re-parented to us: reaping it is enough.
    }
}

void Supervisor::on_exit(Service& s, int status) {
    const bool ok = WIFEXITED(status) && WEXITSTATUS(status) == 0;
    const State was = s.state;
    if (s.notify_fd >= 0) on_notify(s); // it may have reported just before exiting
    close_notify(s);
    s.pid = 0;
    // A oneshot may leave a daemon behind on purpose; other leftovers would clash with a restart.
    if (s.unit.type != ServiceType::oneshot || was == State::stopping) kill_leftovers(s);

    const bool timed_out = was == State::stopping && !s.note.empty(); // see on_timers()
    if (was == State::stopping && !timed_out) {
        if (s.restart_after_stop) {
            s.recent.clear();
            s.state = State::waiting;
        } else {
            s.state = State::stopped;
            log("stopped " + s.unit.name);
        }
        s.restart_after_stop = false;
        return;
    }
    if (s.unit.type == ServiceType::oneshot && ok && !timed_out) {
        s.state = State::done;
        log("done " + s.unit.name);
        return;
    }
    const std::string why = timed_out ? s.note : describe_exit(status);
    const bool again = s.unit.restart == RestartPolicy::always ||
                       (s.unit.restart == RestartPolicy::on_failure && (!ok || timed_out));
    if (again && shutdown_ == ShutdownKind::none) {
        // 100 ms, 200 ms, 400 ms, ... capped at 5 s
        auto delay = std::min<std::chrono::milliseconds>(100ms * (1 << std::min<size_t>(s.recent.size() - 1, 6)), 5s);
        s.state = State::backoff;
        s.deadline = Clock::now() + delay;
        ++s.restarts;
        log(s.unit.name + " " + why + ", restarting in " + std::to_string(delay.count()) + " ms");
    } else if (ok && !timed_out) {
        s.state = State::stopped;
        log(s.unit.name + " finished");
    } else {
        fail(s, why);
    }
}

void Supervisor::on_timers() {
    const auto now = Clock::now();
    for (auto& [name, s] : services_) {
        if (now < s.deadline) continue;
        if (s.state == State::backoff) {
            start(s);
        } else if (s.state == State::starting && s.unit.start_timeout_s > 0) {
            stop(s);
            s.note = "not ready after " + std::to_string(s.unit.start_timeout_s) + " s";
            log(name + " " + s.note + ", stopping it");
        } else if (s.state == State::stopping && !s.killed) {
            s.killed = true;
            log(name + " ignored SIGTERM, killing it");
            signal_service(s, SIGKILL);
        }
    }
}

int Supervisor::poll_timeout_ms() const {
    auto next = Clock::time_point::max();
    for (const auto& [name, s] : services_) {
        bool armed = s.state == State::backoff || (s.state == State::starting && s.unit.start_timeout_s > 0) ||
                     (s.state == State::stopping && !s.killed);
        if (armed) next = std::min(next, s.deadline);
    }
    if (next == Clock::time_point::max()) return -1;
    auto ms = std::chrono::ceil<std::chrono::milliseconds>(next - Clock::now()).count();
    return static_cast<int>(std::clamp<long long>(ms, 0, 60000));
}

void Supervisor::begin_shutdown(ShutdownKind kind) {
    if (shutdown_ != ShutdownKind::none) return;
    shutdown_ = kind;
    log("shutting down");
}

bool Supervisor::all_stopped() const {
    return std::none_of(services_.begin(), services_.end(), [](const auto& kv) { return kv.second.pid > 0; });
}

std::string Supervisor::status_text() const {
    std::ostringstream out;
    for (const auto& [name, s] : services_) {
        out << name << " " << state_name(s.state) << " pid=" << s.pid << " slice=" << s.unit.slice
            << " restarts=" << s.restarts;
        if (!s.note.empty()) out << " (" << s.note << ")";
        out << "\n";
    }
    return out.str();
}

std::string Supervisor::command(const std::string& line) {
    std::istringstream in(line);
    std::string verb, name;
    in >> verb >> name;
    if (verb == "status" && name.empty()) return "ok\n" + status_text();
    if (verb == "poweroff") { begin_shutdown(cfg_.pid1 ? ShutdownKind::poweroff : ShutdownKind::exit); return "ok\n"; }
    if (verb == "reboot")   { begin_shutdown(cfg_.pid1 ? ShutdownKind::reboot : ShutdownKind::exit); return "ok\n"; }
    if (verb == "halt")     { begin_shutdown(cfg_.pid1 ? ShutdownKind::halt : ShutdownKind::exit); return "ok\n"; }

    if (verb != "start" && verb != "stop" && verb != "restart") return "error unknown command\n";
    auto it = services_.find(name);
    if (it == services_.end()) return "error no such unit: " + name + "\n";
    Service& s = it->second;
    const bool live = s.pid > 0;
    if (verb == "stop") {
        s.restart_after_stop = false;
        stop(s);
    } else if (live && (verb == "restart" || s.state == State::stopping)) {
        s.restart_after_stop = true;
        stop(s);
    } else if (!live) {
        s.recent.clear();
        s.note.clear();
        s.state = State::waiting;
    }
    return "ok\n";
}

void Supervisor::on_control() {
    int fd = accept4(control_fd_, nullptr, nullptr, SOCK_CLOEXEC);
    if (fd < 0) return;
    // Never let a stuck client hold up PID 1.
    timeval tv{.tv_sec = 0, .tv_usec = 250000};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    char buf[256];
    ssize_t n = recv(fd, buf, sizeof(buf), 0);
    if (n > 0) {
        std::string line(buf, static_cast<size_t>(n));
        std::string reply = command(line.substr(0, line.find('\n')));
        for (size_t off = 0; off < reply.size();) {
            ssize_t w = send(fd, reply.data() + off, reply.size() - off, MSG_NOSIGNAL);
            if (w <= 0) break;
            off += static_cast<size_t>(w);
        }
    }
    close(fd);
}

ShutdownKind Supervisor::run() {
    settle();
    while (true) {
        if (shutdown_ != ShutdownKind::none) {
            // Stop in reverse start order: a unit goes only once everything started after it has gone.
            Service* last = nullptr;
            for (auto& [n, s] : services_) {
                if (s.state == State::waiting || s.state == State::backoff || s.state == State::done) stop(s);
                if (s.pid > 0 && (!last || s.order > last->order)) last = &s;
            }
            if (last && last->state != State::stopping) {
                last->restart_after_stop = false;
                stop(*last);
            }
            if (all_stopped()) return shutdown_;
        }

        std::vector<pollfd> fds{{signal_fd_, POLLIN, 0}, {control_fd_, POLLIN, 0}};
        std::vector<Service*> owners;
        for (auto& [name, s] : services_) {
            if (s.notify_fd >= 0) {
                fds.push_back({s.notify_fd, POLLIN, 0});
                owners.push_back(&s);
            }
        }
        if (poll(fds.data(), fds.size(), poll_timeout_ms()) < 0 && errno != EINTR)
            throw std::runtime_error(std::string("poll: ") + strerror(errno));

        for (size_t i = 0; i < owners.size(); ++i)
            if (fds[i + 2].revents) on_notify(*owners[i]);

        signalfd_siginfo si;
        while (read(signal_fd_, &si, sizeof(si)) == sizeof(si)) {
            // As PID 1 these follow the convention busybox poweroff/reboot/halt use.
            if (si.ssi_signo == SIGCHLD) continue; // reaped below, in one go
            if (!cfg_.pid1) begin_shutdown(ShutdownKind::exit);
            else if (si.ssi_signo == SIGUSR2) begin_shutdown(ShutdownKind::poweroff);
            else if (si.ssi_signo == SIGUSR1) begin_shutdown(ShutdownKind::halt);
            else begin_shutdown(ShutdownKind::reboot); // SIGTERM, and SIGINT from Ctrl-Alt-Del
        }
        reap();
        on_timers();
        if (fds[1].revents) on_control();
        settle();
    }
}

} // namespace brianslinux::init
