// Host regression for src/usb_in_pacer.cpp. Built by tests/test_usb_in_pacer.py.
//
// Besides unit checks, a small simulator models the real pipeline: the host
// polls an interrupt IN endpoint on a fixed grid (optionally with clock
// drift), the firmware main loop runs in passes of random length, Bluetooth
// input arrives periodically and is only seen at the next pass, an armed
// packet cannot be replaced, and a completion is only observed on the pass
// after the poll. Sample latency ends when the host got a report at least as
// new as the sample. An optional input trace checks the actual delivered
// transitions separately: a newer sample can have lost a short button tap.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>

#include "usb_in_pacer.h"

#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            std::printf("%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            std::exit(1);                                                    \
        }                                                                    \
    } while (0)

namespace {

using Policy = UsbInPacer::Policy;

struct Rng {
    uint32_t s;
    uint32_t next() {
        s ^= s << 13;
        s ^= s >> 17;
        s ^= s << 5;
        return s;
    }
    uint32_t range(uint32_t lo, uint32_t hi) { return hi > lo ? lo + next() % (hi - lo + 1) : lo; }
};

struct Params {
    Policy policy = Policy::JustInTime;
    bool send_duplicates = true;
    uint32_t interval_us = 1000;    // advertised bInterval
    double host_period_us = 1000.0; // real host poll period (drift)
    uint32_t host_phase_us = 137;
    uint32_t loop_min_us = 10;      // main-loop pass length range
    uint32_t loop_max_us = 120;
    uint32_t bt_period_us = 1250;   // Bluetooth input period
    uint32_t bt_jitter_us = 200;
    uint64_t duration_us = 10'000'000;
    uint32_t seed = 1;
};

struct Input {
    uint64_t at_us;
    uint16_t buttons;
};

struct Result {
    double avg_latency_us = 0;
    uint64_t p95_us = 0;
    uint64_t p99_us = 0;
    uint64_t max_latency_us = 0;
    uint64_t max_delivery_gap_us = 0;
    uint32_t polls = 0;
    uint32_t deliveries = 0;
    std::vector<Input> edges;
    UsbInPacer::Stats stats{};
    double miss_rate() const {
        return stats.scheduled ? static_cast<double>(stats.misses) / stats.scheduled : 0.0;
    }
    double delivery_rate() const {
        return polls ? static_cast<double>(deliveries) / polls : 0.0;
    }
};

Result simulate(const Params& p, const std::vector<Input>& trace = {}) {
    UsbInPacer pacer;
    pacer.configure(p.policy, p.interval_us, p.send_duplicates);
    Rng rng{p.seed};

    std::vector<uint64_t> arrivals;
    int seen = -1;           // newest sample visible to the firmware
    int armed_sample = -1;   // newest sample inside the armed packet
    int delivered = -1;      // newest sample the host has received
    bool armed = false;
    bool fresh = false;
    bool completion = false;

    Result r;
    double latency_sum = 0;
    std::vector<uint64_t> latencies;
    uint64_t last_delivery = 0;
    uint16_t buttons = 0;
    uint64_t poll_index = 0;
    auto poll_time = [&](uint64_t k) {
        return p.host_phase_us + static_cast<uint64_t>(static_cast<double>(k) * p.host_period_us);
    };
    uint64_t next_bt = trace.empty() ? 300 : trace.front().at_us;

    auto service = [&](uint64_t now) {
        // TinyUSB keeps the endpoint busy until tud_task dispatches completion.
        if (armed || completion || !pacer.want_arm(now, fresh)) return;
        armed = true;
        armed_sample = seen;
        fresh = false;
        pacer.on_armed(now);
    };

    uint64_t t = 0;
    while (t < p.duration_us) {
        const uint64_t next_t = t + rng.range(p.loop_min_us, p.loop_max_us);
        // The firmware acted at t; the host polls while this pass runs.
        while (poll_time(poll_index) < next_t) {
            const uint64_t pt = poll_time(poll_index++);
            if (pt < t) continue;
            ++r.polls;
            if (!armed) continue;
            armed = false;
            completion = true;
            if (r.deliveries) {
                r.max_delivery_gap_us = std::max(r.max_delivery_gap_us, pt - last_delivery);
            }
            last_delivery = pt;
            ++r.deliveries;
            if (!trace.empty() && armed_sample >= 0 && trace[armed_sample].buttons != buttons) {
                buttons = trace[armed_sample].buttons;
                r.edges.push_back({pt, buttons});
            }
            for (int j = delivered + 1; j <= armed_sample; ++j) {
                const uint64_t latency = pt - arrivals[j];
                latency_sum += static_cast<double>(latency);
                latencies.push_back(latency);
            }
            if (armed_sample > delivered) delivered = armed_sample;
        }
        t = next_t;
        // Pass at t, in firmware order: cyw43_arch_poll (BT input), tud_task
        // (IN completion), interrupt_loop.
        while (next_bt < t) {
            arrivals.push_back(next_bt);
            ++seen;
            fresh = true;
            service(t);
            if (trace.empty()) {
                next_bt += p.bt_period_us - p.bt_jitter_us / 2 + rng.range(0, p.bt_jitter_us);
            } else {
                next_bt = arrivals.size() < trace.size() ? trace[arrivals.size()].at_us : UINT64_MAX;
            }
        }
        if (completion) {
            completion = false;
            pacer.on_complete(t);
            service(t);
        }
        service(t);
    }

    if (!latencies.empty()) {
        std::sort(latencies.begin(), latencies.end());
        r.avg_latency_us = latency_sum / static_cast<double>(latencies.size());
        r.p95_us = latencies[(latencies.size() * 95 - 1) / 100];
        r.p99_us = latencies[(latencies.size() * 99 - 1) / 100];
        r.max_latency_us = latencies.back();
    }
    r.stats = pacer.stats();
    return r;
}

void print(const char* name, const Result& r) {
    std::printf("%-34s avg %7.1f us  p95 %5llu  p99 %5llu  max %6llu  rate %.3f  misses %u  margin %u us\n",
                name, r.avg_latency_us, static_cast<unsigned long long>(r.p95_us),
                static_cast<unsigned long long>(r.p99_us), static_cast<unsigned long long>(r.max_latency_us),
                r.delivery_rate(), r.stats.misses, r.stats.margin_us);
}

Params keep_full(Params p) {
    // The original fixed-rate behaviour: re-arm with the latest data as soon
    // as the endpoint is idle.
    p.policy = Policy::Immediate;
    p.send_duplicates = true;
    return p;
}

void unit_checks() {
    // Immediate: fresh-only never arms without fresh data.
    UsbInPacer a;
    a.configure(Policy::Immediate, 1000, false);
    CHECK(!a.want_arm(0, false));
    CHECK(a.want_arm(0, true));

    // Just-in-time with duplicates: arms at once until the phase is known.
    UsbInPacer b;
    b.configure(Policy::JustInTime, 1000, true);
    CHECK(b.want_arm(10, false));
    b.on_armed(10);
    b.on_complete(1000); // host poll observed at 1000
    // Next poll predicted at 2000, margin 250: closed until 1750.
    CHECK(!b.want_arm(1200, false));
    CHECK(!b.want_arm(1749, false));
    CHECK(b.want_arm(1750, false));
    b.on_armed(1750);
    b.on_complete(2000);
    // A long silence makes the phase stale: arm at once again.
    CHECK(b.want_arm(2000 + UsbInPacer::kPhaseStaleUs + 1, false));
    // reset() forgets the phase.
    b.on_complete(105000);
    b.reset();
    CHECK(b.want_arm(105100, false));

    // Fresh-only just-in-time waits for both data and the window.
    UsbInPacer c;
    c.configure(Policy::JustInTime, 4000, false);
    c.on_complete(0);
    CHECK(!c.want_arm(1000, true));
    CHECK(!c.want_arm(3800, false));
    CHECK(c.want_arm(3800, true));

    // Reconfiguring clamps the margin to half an interval.
    UsbInPacer d;
    d.configure(Policy::JustInTime, 400, true);
    CHECK(d.stats().margin_us == 200);

    // The first submission fails. A retry *at* or past the deadline must not
    // silently roll forward. The completion should still count the miss.
    UsbInPacer retry;
    retry.configure(Policy::JustInTime, 1000, false);
    retry.on_complete(1000);
    CHECK(!retry.want_arm(1200, true));
    CHECK(retry.want_arm(1750, true)); // no on_armed on failure
    CHECK(retry.want_arm(2000, true));
    CHECK(retry.want_arm(2100, true));
    retry.on_armed(2100);
    retry.on_complete(3000);
    CHECK(retry.stats().arms == 1 && retry.stats().scheduled == 1);
    CHECK(retry.stats().misses == 1 && retry.stats().margin_us > UsbInPacer::kInitialMarginUs);

    // A late arrival is sent immediately but should not train the margin.
    CHECK(retry.want_arm(3990, true));
    retry.on_armed(3990);
    retry.on_complete(5000);
    CHECK(retry.stats().scheduled == 1 && retry.stats().misses == 1);

    // The phase must track a slow host even with sparse 500 Hz input.
    UsbInPacer sparse;
    sparse.configure(Policy::JustInTime, 2000, false);
    sparse.on_complete(0);
    sparse.on_complete(20010); // ten 2 ms polls at +500 ppm
    CHECK(!sparse.want_arm(21759, true));
    CHECK(sparse.want_arm(21760, true));
}

void check_fixed_loop() {
    // A 500 us loop can step over the initial window. A 100 us loop can do
    // the same after enough consecutive hits shrink the margin below 100 us.
    for (const uint32_t step : {500u, 100u}) {
        Params p;
        p.loop_min_us = p.loop_max_us = step;
        p.bt_jitter_us = 0;
        p.duration_us = step == 500 ? 10'000'000 : 60'000'000;
        for (const bool duplicate : {true, false}) {
            p.send_duplicates = duplicate;
            for (const uint32_t phase : {1u, 137u, 499u}) {
                p.host_phase_us = phase;
                const auto r = simulate(p);
                CHECK(r.stats.misses > 0);
                CHECK(r.max_delivery_gap_us <= 3000);
                CHECK(r.max_latency_us <= 3000);
                CHECK(r.delivery_rate() > (duplicate ? 0.99 : 0.79));
                if (phase == 137 && !duplicate) {
                    print(step == 500 ? "500 us loop (10 s)" : "100 us loop (60 s)", r);
                }
            }
        }
    }
}

void check_clock_drift() {
    for (const uint32_t interval : {1000u, 2000u, 4000u}) {
        for (const double factor : {1.0005, 0.9995}) {
            Params p;
            p.interval_us = interval;
            p.host_period_us = interval * factor;
            p.duration_us = 30'000'000;
            const auto r = simulate(p);
            char name[48];
            std::snprintf(name, sizeof(name), "%u Hz host %s500 ppm", 1000000 / interval,
                          factor > 1 ? "+" : "-");
            print(name, r);
            CHECK(r.miss_rate() < 0.01);
            CHECK(r.delivery_rate() > 0.99);
            CHECK(r.avg_latency_us < interval / 2 + 300);
            CHECK(r.p99_us < interval + 350);
        }
    }
}

void check_button_edges() {
    // Drive the pacer with unique state changes, no intervening repeats.
    // Down, down-right, right, right+punch, punch, neutral. Vary the phase
    // against the host and leave enough time for even a 4 ms endpoint.
    std::vector<Input> trace;
    constexpr uint16_t sequence[] = {0x02, 0x0a, 0x08, 0x1008, 0x1000, 0};
    uint64_t t = 300;
    for (unsigned i = 0; i < 256; ++i) {
        for (uint16_t buttons : sequence) {
            trace.push_back({t, buttons});
            t += 5137;
        }
    }
    for (const uint32_t interval : {1000u, 2000u, 4000u}) {
        for (const auto policy : {Policy::JustInTime, Policy::Immediate}) {
            if (policy == Policy::Immediate && interval != 1000) continue;
            Params p;
            p.policy = policy;
            p.send_duplicates = false;
            p.interval_us = interval;
            p.host_period_us = interval;
            p.duration_us = t + 2 * interval;
            const auto r = simulate(p, trace);
            char name[48];
            std::snprintf(name, sizeof(name), "%u Hz %s %zu/%zu edges", 1000000 / interval,
                          policy == Policy::Immediate ? "RT" : "JIT", r.edges.size(), trace.size());
            print(name, r);
            CHECK(r.edges.size() == trace.size());
            for (size_t i = 0; i < trace.size(); ++i) {
                CHECK(r.edges[i].buttons == trace[i].buttons);
                CHECK(r.edges[i].at_us >= trace[i].at_us);
                CHECK(r.edges[i].at_us - trace[i].at_us <= interval + 300);
            }
        }
    }

    // Negative control for the simulator's edge detector. A single latest-
    // state slot with no driver queue loses a complete tap before one poll,
    // even though the sample freshness statistic appears healthy.
    Params p;
    p.send_duplicates = false;
    p.interval_us = 4000;
    p.host_period_us = 4000;
    p.duration_us = 15000;
    const auto lost = simulate(p, {{300, 0}, {5000, 0x1000}, {6500, 0}});
    CHECK(lost.deliveries == 2 && lost.edges.empty());
}

} // namespace

int main() {
    unit_checks();

    // 1000 Hz fixed rate (mode 2).
    Params p1k;
    const Result full_1k = simulate(keep_full(p1k));
    const Result jit_1k = simulate(p1k);
    print("1000 Hz keep-full (old)", full_1k);
    print("1000 Hz just-in-time", jit_1k);
    CHECK(full_1k.avg_latency_us > 1300);
    CHECK(jit_1k.avg_latency_us < full_1k.avg_latency_us - 500);
    CHECK(jit_1k.delivery_rate() > 0.99); // constant rate kept
    CHECK(jit_1k.miss_rate() < 0.01);

    // Real-time (mode 3): fresh-only, armed on arrival.
    Params rt = p1k;
    rt.policy = Policy::Immediate;
    rt.send_duplicates = false;
    const Result rt_1k = simulate(rt);
    print("real-time immediate", rt_1k);
    CHECK(rt_1k.avg_latency_us < 750);

    // 250 Hz fixed rate (mode 0).
    Params p250 = p1k;
    p250.interval_us = 4000;
    p250.host_period_us = 4000.0;
    const Result full_250 = simulate(keep_full(p250));
    const Result jit_250 = simulate(p250);
    print("250 Hz keep-full (old)", full_250);
    print("250 Hz just-in-time", jit_250);
    CHECK(full_250.avg_latency_us > 5000);
    CHECK(jit_250.avg_latency_us < full_250.avg_latency_us / 2);
    CHECK(jit_250.delivery_rate() > 0.99);
    CHECK(jit_250.miss_rate() < 0.01);

    check_clock_drift();
    check_fixed_loop();
    check_button_edges();

    // A main loop slower than the initial margin: the margin must grow.
    Params slow = p1k;
    slow.loop_min_us = 50;
    slow.loop_max_us = 400;
    const Result slow_full = simulate(keep_full(slow));
    const Result slow_jit = simulate(slow);
    print("slow loop keep-full (old)", slow_full);
    print("slow loop just-in-time", slow_jit);
    CHECK(slow_jit.stats.margin_us > UsbInPacer::kInitialMarginUs);
    CHECK(slow_jit.miss_rate() < 0.05);
    CHECK(slow_jit.avg_latency_us < slow_full.avg_latency_us);

    // A fast main loop: the margin shrinks over time.
    Params fast = p1k;
    fast.loop_min_us = 5;
    fast.loop_max_us = 30;
    fast.duration_us = 60'000'000;
    const Result fast_jit = simulate(fast);
    print("fast loop just-in-time (60 s)", fast_jit);
    CHECK(fast_jit.stats.margin_us < UsbInPacer::kInitialMarginUs);
    CHECK(fast_jit.miss_rate() < 0.01);

    // XInput fixed rate: fresh-only, just-in-time vs. arm-on-arrival, with
    // Bluetooth input faster than the 250 Hz endpoint.
    Params x250 = p250;
    x250.send_duplicates = false;
    x250.bt_period_us = 1000;
    Params x250_immediate = x250;
    x250_immediate.policy = Policy::Immediate;
    const Result xi = simulate(x250_immediate);
    const Result xj = simulate(x250);
    print("XInput 250 Hz arm-on-arrival", xi);
    print("XInput 250 Hz just-in-time", xj);
    CHECK(xj.avg_latency_us < xi.avg_latency_us - 1000);

    std::printf("usb_in_pacer: all checks passed\n");
    return 0;
}
