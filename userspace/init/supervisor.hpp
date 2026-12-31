// SPDX-License-Identifier: Apache-2.0 OR GPL-3.0-only
// The event loop that starts, watches, restarts and stops units. Linux only.
#pragma once
#include "units.hpp"
#include <chrono>
#include <deque>
#include <sys/types.h>

namespace brianslinux::init {

enum class ShutdownKind { none, exit, poweroff, reboot, halt };

struct SupervisorConfig {
    std::string run_dir = "/run/brians-init"; // control socket and logs
    std::string cgroup_root;                  // empty: don't use cgroups
    std::string kernel_cmdline;
    bool        pid1 = false;
};

class Supervisor {
public:
    using Clock = std::chrono::steady_clock;

    Supervisor(UnitGraph graph, SupervisorConfig cfg);
    ~Supervisor();
    Supervisor(const Supervisor&) = delete;
    Supervisor& operator=(const Supervisor&) = delete;

    // Runs until a shutdown is requested and every service has stopped.
    ShutdownKind run();

private:
    enum class State { waiting, starting, up, done, backoff, stopping, stopped, failed, skipped };

    struct Service {
        ServiceUnit       unit;
        State             state = State::waiting;
        pid_t             pid = 0;
        int               notify_fd = -1;
        std::string       notify_buf;
        int               restarts = 0;
        std::deque<Clock::time_point> recent; // recent starts, for the restart limit
        Clock::time_point deadline{};         // start timeout, backoff end or kill time
        bool              killed = false;     // SIGKILL already sent
        bool              restart_after_stop = false;
        std::string       note;               // why it is failed or skipped
        unsigned          order = 0;
    };

    static const char* state_name(State s);
    void log(const std::string& msg) const;
    void settle();                 // start whatever has become startable
    void start(Service& s);
    void stop(Service& s);
    void signal_service(const Service& s, int sig) const;
    void kill_leftovers(const Service& s) const;
    void fail(Service& s, std::string why);
    void became_up(Service& s);
    void reap();
    void on_exit(Service& s, int status);
    void on_notify(Service& s);
    void close_notify(Service& s);
    void on_timers();
    void on_control();
    void begin_shutdown(ShutdownKind kind);
    [[nodiscard]] bool all_stopped() const;
    [[nodiscard]] int  poll_timeout_ms() const;
    [[nodiscard]] std::string command(const std::string& line);
    [[nodiscard]] std::string status_text() const;
    [[nodiscard]] std::string cgroup_dir(const Service& s) const;

    std::map<std::string, Service> services_;
    SupervisorConfig cfg_;
    ShutdownKind     shutdown_ = ShutdownKind::none;
    unsigned         next_order_ = 0;
    bool             boot_reported_ = false;
    Clock::time_point began_ = Clock::now();
    int signal_fd_ = -1, control_fd_ = -1;
};

} // namespace brianslinux::init
