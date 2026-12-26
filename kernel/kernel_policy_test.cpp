#include "sched_ext/sched_brians.h"
#include <cassert>
#include <cstdint>
#include <iostream>

extern "C" uint32_t brians_zero_io_ring_avail(uint32_t head, uint32_t tail, uint32_t mask);

int main() {
    brians_sched_decision_t interactive{};
    brians_sched_decision_t ai_tensor{};
    brians_sched_decision_t batch{};

    brians_compute_sched_decision(101, 1, 5000000ULL, &interactive);
    brians_compute_sched_decision(202, 2, 5000000ULL, &ai_tensor);
    brians_compute_sched_decision(303, 0, 5000000ULL, &batch);

    assert(interactive.assigned_dsq == BRIANS_DSQ_INTERACTIVE && interactive.slice_ns == BRIANS_SLICE_INTERACTIVE_NS);
    assert(ai_tensor.assigned_dsq == BRIANS_DSQ_AI_TENSOR && ai_tensor.slice_ns == BRIANS_SLICE_AI_NS);
    assert(interactive.vruntime_ns < ai_tensor.vruntime_ns && ai_tensor.vruntime_ns < batch.vruntime_ns);

    // Verify lockless SPSC ring wrap-around math (capacity 1024 -> mask 1023)
    assert(brians_zero_io_ring_avail(12, 1020, 1023) == 16);

    std::cout << "[PASS] BriansLinux Kernel: eBPF sched_ext DSQ policy & zero-copy ring buffer verified.\n";
    return 0;
}
