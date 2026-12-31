// SPDX-License-Identifier: Apache-2.0 OR GPL-3.0-only
// brians-verify: exercises the BriansLinux kernel parts on the running system.
//   brians-verify zero-io   the ring device, between two processes
//   brians-verify sched     the sched_ext scheduler, under a full load of every class
#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <poll.h>
#include <sstream>
#include <string>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <vector>

#include "brians_zero_io.h"
#include "brians_zero_io_ring.h"
#include "check.hpp"

namespace {
using Clock = std::chrono::steady_clock;

uint32_t next_len(uint32_t i) { return (i * 2654435761u >> 16) % 3000; }

// Sleeps until `ev` is signalled. The timeout only bounds a hang.
void wait_ring(int fd, short ev) {
    pollfd p{fd, ev, 0};
    CHECK(poll(&p, 1, 20000) == 1);
    CHECK((p.revents & ev) != 0);
}

int zero_io() {
    const char* dev = "/dev/brians_zero_io";
    int fd = open(dev, O_RDWR | O_CLOEXEC);
    CHECK(fd >= 0);

    // Misuse must be refused.
    brians_zero_io_create c{};
    CHECK(ioctl(fd, BRIANS_ZERO_IO_NOTIFY) == -1 && errno == ENXIO);
    CHECK(mmap(nullptr, 4096, PROT_READ, MAP_SHARED, fd, 0) == MAP_FAILED && errno == ENXIO);
    c.data_bytes = BRIANS_ZERO_IO_MAX_BYTES + 1;
    CHECK(ioctl(fd, BRIANS_ZERO_IO_CREATE, &c) == -1 && errno == EINVAL);
    c.data_bytes = 0;
    CHECK(ioctl(fd, BRIANS_ZERO_IO_CREATE, &c) == -1 && errno == EINVAL);
    c.data_bytes = 60000;
    CHECK(ioctl(fd, BRIANS_ZERO_IO_CREATE, &c) == 0);
    CHECK(c.data_bytes == 65536);
    CHECK(ioctl(fd, BRIANS_ZERO_IO_CREATE, &c) == -1 && errno == EBUSY);
    CHECK(mmap(nullptr, c.mmap_bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, 0) == MAP_FAILED && errno == EINVAL);
    CHECK(mmap(nullptr, c.mmap_bytes - c.page_bytes, PROT_READ, MAP_SHARED, fd, 0) == MAP_FAILED && errno == EINVAL);

    void* base = mmap(nullptr, c.mmap_bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    CHECK(base != MAP_FAILED);
    zio_ring_t r = zio_attach(base, c.page_bytes, c.data_bytes);
    r.data[5] = 0xA5; // the second mapping must be the same memory
    CHECK(r.data[c.data_bytes + 5] == 0xA5);
    pollfd p{fd, POLLIN | POLLOUT, 0};
    CHECK(poll(&p, 1, 0) == 1 && p.revents == POLLOUT); // empty: writable, not readable

    constexpr uint32_t kMessages = 100000;
    const auto t0 = Clock::now();
    pid_t child = fork();
    CHECK(child >= 0);
    if (child == 0) { // producer
        for (uint32_t i = 0; i < kMessages; ++i) {
            const uint32_t len = next_len(i) + 4;
            void* m;
            while (!(m = zio_reserve(&r, len))) {
                // Writable means "not full", which may still be too little for this record.
                wait_ring(fd, POLLOUT);
                if (!(m = zio_reserve(&r, len))) usleep(50);
                else break;
            }
            memset(m, static_cast<int>(i & 0xFF), len);
            memcpy(m, &i, 4);
            zio_commit(&r, len);
            ioctl(fd, BRIANS_ZERO_IO_NOTIFY);
        }
        _exit(0);
    }
    uint64_t bytes = 0;
    for (uint32_t i = 0; i < kMessages; ++i) {
        uint32_t len, seq;
        const void* m;
        while (!(m = zio_peek(&r, &len))) {
            CHECK(len == 0);
            wait_ring(fd, POLLIN);
        }
        CHECK(len == next_len(i) + 4);
        memcpy(&seq, m, 4);
        CHECK(seq == i);
        const auto* b = static_cast<const uint8_t*>(m);
        CHECK(std::all_of(b + 4, b + len, [&](uint8_t x) { return x == (i & 0xFF); }));
        bytes += len;
        zio_release(&r, len);
        ioctl(fd, BRIANS_ZERO_IO_NOTIFY);
    }
    int st;
    CHECK(waitpid(child, &st, 0) == child && WIFEXITED(st) && WEXITSTATUS(st) == 0);
    const double sec = std::chrono::duration<double>(Clock::now() - t0).count();

    close(fd); // the mapping alone must keep the ring alive
    r.data[0] = 1;
    CHECK(munmap(base, c.mmap_bytes) == 0);
    std::cout << "[PASS] zero-io: " << kMessages << " messages, " << bytes / 1000000 << " MB between two processes, "
              << std::fixed << std::setprecision(0) << kMessages / sec << " messages/s\n";
    return 0;
}

void burn() {
    for (int j = 0; j < 20000; ++j) asm volatile("" ::: "memory");
}

std::string slurp(const std::string& p) {
    std::ifstream in(p);
    std::ostringstream s;
    s << in.rdbuf();
    return s.str();
}

std::string word(const std::string& p) {
    std::istringstream in(slurp(p));
    std::string w;
    in >> w;
    return w;
}

pid_t in_slice(const std::string& slice, auto body) {
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        const std::string d = "/sys/fs/cgroup/" + slice + "/verify";
        mkdir(d.c_str(), 0755);
        std::ofstream f(d + "/cgroup.procs");
        f << 0 << std::flush;
        if (!f) _exit(3);
        body();
        _exit(0);
    }
    return pid;
}

double cpu_seconds() {
    timespec t;
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t);
    return static_cast<double>(t.tv_sec) + static_cast<double>(t.tv_nsec) / 1e9;
}

int sched() {
    CHECK(word("/sys/kernel/sched_ext/state") == "enabled");
    CHECK(word("/sys/kernel/sched_ext/root/ops").starts_with("brians"));

    struct Shared {
        double cpu[4][64];
        double late_ms[2000];
        int    nlate;
    };
    auto* sh = static_cast<Shared*>(mmap(nullptr, sizeof(Shared), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0));
    CHECK(sh != MAP_FAILED);

    const int ncpu = static_cast<int>(std::clamp(sysconf(_SC_NPROCESSORS_ONLN), 1L, 32L));
    constexpr double kSeconds = 12;
    const auto end = Clock::now() + std::chrono::duration<double>(kSeconds);
    std::vector<pid_t> pids;
    const char* names[] = {"batch", "ai", "hypervisor"};
    const char* cgroups[] = {"system.slice", "ai.slice", "hypervisor.slice"};
    // As many busy loops as CPUs in every class, so the lower queues would starve
    // for good under plain strict priority.
    for (int k = 0; k < 3; ++k) {
        for (int i = 0; i < ncpu; ++i) {
            pids.push_back(in_slice(cgroups[k], [&] {
                while (Clock::now() < end) burn();
                sh->cpu[k][i] = cpu_seconds();
            }));
        }
    }
    // Something like a compositor: wakes every 8 ms and works for a moment.
    pids.push_back(in_slice("interactive.slice", [&] {
        while (Clock::now() < end && sh->nlate < 2000) {
            const auto due = Clock::now() + std::chrono::milliseconds(8);
            usleep(8000);
            sh->late_ms[sh->nlate++] = std::chrono::duration<double, std::milli>(Clock::now() - due).count();
            burn();
        }
    }));
    for (pid_t p : pids) {
        int st;
        CHECK(waitpid(p, &st, 0) == p && WIFEXITED(st) && WEXITSTATUS(st) == 0);
    }

    double total = 0, share[3] = {};
    for (int k = 0; k < 3; ++k)
        for (int i = 0; i < ncpu; ++i) {
            CHECK(sh->cpu[k][i] > 0); // every single task got to run
            share[k] += sh->cpu[k][i];
            total += sh->cpu[k][i];
        }
    CHECK(sh->nlate > 50);
    std::sort(sh->late_ms, sh->late_ms + sh->nlate);
    sleep(2); // let the loader write fresh counters
    const std::string stats = slurp("/run/brians-sched.stats");
    std::cout << stats;
    CHECK(word("/sys/kernel/sched_ext/state") == "enabled"); // not thrown out by the watchdog
    std::cout << std::fixed << std::setprecision(1) << "[PASS] sched: " << 3 * ncpu << " busy tasks on " << ncpu << " CPUs; CPU share";
    for (int k = 0; k < 3; ++k) std::cout << " " << names[k] << " " << 100 * share[k] / total << "%";
    std::cout << "; interactive wake-up delay median " << sh->late_ms[sh->nlate / 2] << " ms, p99 "
              << sh->late_ms[sh->nlate * 99 / 100] << " ms\n";
    return 0;
}
} // namespace

int main(int argc, char** argv) {
    const std::string a = argc == 2 ? argv[1] : "";
    if (a == "zero-io") return zero_io();
    if (a == "sched") return sched();
    std::cout << "usage: brians-verify zero-io|sched\n";
    return 2;
}
