// SPDX-License-Identifier: Apache-2.0 OR GPL-3.0-only
// The arithmetic the BPF scheduler and the zero-copy ring rely on, plus the ring under
// two racing threads. The live kernel parts are tested in the VM by brians-verify.
#include "brians_zero_io_ring.h"
#include "check.hpp"
#include "sched_brians.h"
#include <cstdint>
#include <thread>
#include <vector>
#ifdef __linux__
#include <sys/mman.h>
#include <unistd.h>
#endif

namespace {

brians_sched_decision_t decide(uint32_t cls, uint64_t vtime) {
    brians_sched_decision_t d{};
    brians_compute_sched_decision(42, cls, vtime, &d);
    CHECK(d.pid == 42 && d.cgroup_class == cls);
    return d;
}

void policy() {
    auto inter = decide(BRIANS_CLASS_INTERACTIVE, 5000000), ai = decide(BRIANS_CLASS_AI, 5000000);
    auto hyp = decide(BRIANS_CLASS_HYPERVISOR, 5000000), batch = decide(BRIANS_CLASS_BATCH, 5000000);
    CHECK(inter.assigned_dsq == 100 && inter.slice_ns == 2000000 && inter.vruntime_ns == 4000000);
    CHECK(ai.assigned_dsq == 101 && ai.slice_ns == 10000000 && ai.vruntime_ns == 5000000);
    CHECK(hyp.assigned_dsq == 102 && hyp.slice_ns == 4000000 && hyp.vruntime_ns == 5000000);
    CHECK(batch.assigned_dsq == 103 && batch.slice_ns == 20000000 && batch.vruntime_ns == 10000000);
    CHECK(decide(BRIANS_CLASS_INTERACTIVE, 10).vruntime_ns == 0); // no wrap below zero
    CHECK(decide(99, 0).assigned_dsq == BRIANS_DSQ_BATCH);        // unknown classes are batch

    CHECK(brians_charge_ns(1000, 100) == 1000);
    CHECK(brians_charge_ns(1000, 200) == 500); // twice the weight, half the charge
    CHECK(brians_charge_ns(1000, 0) == 100000);
    // Interactive is never overdue; the others are, batch last.
    CHECK(brians_max_wait_ns(0) == 0);
    CHECK(brians_max_wait_ns(2) < brians_max_wait_ns(1) && brians_max_wait_ns(1) < brians_max_wait_ns(3));
}

void index_math() {
    CHECK(zio_used(0, 0) == 0);
    CHECK(zio_used(1024, 0) == 1024); // full is not empty
    CHECK(zio_used(4, 0xFFFFFFF4u) == 16); // across 32-bit overflow
    CHECK(zio_record_bytes(0) == 8 && zio_record_bytes(4) == 8 && zio_record_bytes(5) == 16);
}

#ifdef __linux__
// The same double mapping the driver makes, from a memfd.
struct Ring {
    static constexpr uint32_t kData = 65536;
    uint32_t   page = static_cast<uint32_t>(sysconf(_SC_PAGESIZE));
    uint8_t*   base;
    zio_ring_t r;
    explicit Ring(uint32_t start) {
        int fd = memfd_create("ring", MFD_CLOEXEC);
        CHECK(fd >= 0 && ftruncate(fd, 2 * page + kData) == 0);
        base = static_cast<uint8_t*>(mmap(nullptr, 2 * page + 2 * kData, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
        CHECK(base != MAP_FAILED);
        const int prot = PROT_READ | PROT_WRITE, fl = MAP_SHARED | MAP_FIXED;
        CHECK(mmap(base, 2 * page + kData, prot, fl, fd, 0) != MAP_FAILED);
        CHECK(mmap(base + 2 * page + kData, kData, prot, fl, fd, 2 * page) != MAP_FAILED);
        close(fd);
        r = zio_attach(base, page, kData);
        *r.head = *r.tail = start;
    }
    ~Ring() { munmap(base, 2 * page + 2 * kData); }
};

void fill_and_drain() {
    Ring ring(0);
    zio_ring_t& r = ring.r;
    uint32_t len = 7, n = 0;
    CHECK(zio_peek(&r, &len) == nullptr && len == 0);
    CHECK(zio_reserve(&r, zio_max_payload(&r) + 1) == nullptr);
    CHECK(zio_reserve(&r, UINT32_MAX) == nullptr);
    while (zio_reserve(&r, 60)) { zio_commit(&r, 60); ++n; }
    CHECK(n == Ring::kData / 64 && zio_used(*r.head, *r.tail) == Ring::kData);
    while (zio_peek(&r, &len)) { CHECK(len == 60); zio_release(&r, len); --n; }
    CHECK(n == 0);

    // A lying producer must not make the consumer read out of bounds.
    CHECK(zio_reserve(&r, 4) != nullptr);
    zio_commit(&r, 4);
    uint32_t huge = 1u << 30;
    memcpy(r.data + (*r.tail & (r.size - 1)), &huge, 4);
    CHECK(zio_peek(&r, &len) == nullptr && len == UINT32_MAX);
}

void two_threads() {
    Ring ring(0xFFFF0000u); // the indices overflow early in the run
    zio_ring_t& r = ring.r;
    constexpr uint32_t kCount = 200000;
    auto size_of = [](uint32_t i) { return 4 + (i * 2654435761u >> 16) % 2000; };
    std::thread producer([&] {
        for (uint32_t i = 0; i < kCount; ++i) {
            const uint32_t len = size_of(i);
            void* m;
            while (!(m = zio_reserve(&r, len))) std::this_thread::yield();
            memset(m, static_cast<int>(i & 0xFF), len);
            memcpy(m, &i, 4);
            zio_commit(&r, len);
        }
    });
    for (uint32_t i = 0; i < kCount; ++i) {
        uint32_t len, seq;
        const void* m;
        while (!(m = zio_peek(&r, &len))) { CHECK(len == 0); std::this_thread::yield(); }
        memcpy(&seq, m, 4);
        CHECK(seq == i && len == size_of(i));
        CHECK(len == 4 || static_cast<const uint8_t*>(m)[len - 1] == (i & 0xFF));
        zio_release(&r, len);
    }
    producer.join();
}
#endif
} // namespace

int main() {
    policy();
    index_math();
#ifdef __linux__
    fill_and_drain();
    two_threads();
#endif
    std::cout << "[PASS] scheduling policy and zero-copy ring\n";
}
