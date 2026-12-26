// Optional host simulation: python tests/test_xinput.py --benchmark
// Stress the real driver with one-sample states. No controller, radio, host
// scheduling or game delay is modelled. All modes see the same BT stream.
#include <algorithm>
#include <cstdio>
#include <vector>

#include "xinput_platform.h"
#include "xinput.h"
#include "xinput_descriptors.h"

namespace {
constexpr unsigned PHASES = 64, TRIALS = 128, SAMPLES = 24, LOOP_US = 20;
constexpr unsigned SLOT[] = {6, 7, 8, 17}; // down, down-right, right+A, separate A tap
constexpr uint8_t DS5[] = {4, 3, 0x22, 0x28};
constexpr uint16_t XBOX[] = {2, 10, 0x1008, 0x1000};

struct Sample {
    uint64_t produced, available;
    uint8_t buttons;
};
struct Trial {
    Sample samples[SAMPLES];
    bool hit[4]{}, released[2]{};
};

// N = neutral. Brackets denote frames drained in the same cyw43_arch_poll()
// when the last frame becomes available. Other samples arrive individually.
enum Batch {
    Regular,      // N,D,DR,R+A,N and N,A,N
    All,          // [N,D,DR,R+A,N] and [N,A,N]
    LateRelease,  // [N,D,DR,R+A],N and [N,A,N]
    NoLead        // N,[D,DR,R+A,N] and N,[A,N]
};

uint64_t generate(std::vector<Trial> &trials, unsigned phase, unsigned period, Batch batch) {
    uint32_t seed = 0x5eeda113u + phase;
    uint64_t t = 2000;
    for (auto &trial : trials) {
        auto &s = trial.samples;
        for (auto &frame : s) {
            frame = {t, t, 8};
            seed = seed * 1664525u + 1013904223u;
            t += period == 1250 ? 1150 + (seed >> 8) % 201 : period;
        }
        for (int k = 0; k < 4; ++k) s[SLOT[k]].buttons = DS5[k];
        if (batch == Regular) continue;
        for (int j = batch == NoLead ? 6 : 5; j <= 8; ++j)
            s[j].available = s[batch == LateRelease ? 8 : 9].produced;
        for (int j = batch == NoLead ? 17 : 16; j <= 17; ++j)
            s[j].available = s[18].produced;
    }
    return t + 12000; // drain three polls at the lowest USB rate
}

struct Stats {
    unsigned hits[4]{}, incomplete = 0, stuck = 0;
    std::vector<uint64_t> states, action, tap, tap_up, tap_age;

    void observe(Trial &trial, uint64_t poll) {
        const uint16_t buttons = in.buffer[2] | (in.buffer[3] << 8);
        for (int k = 0; k < 4; ++k) {
            if (buttons != XBOX[k]) continue;
            if (trial.hit[k]) return;
            const auto &s = trial.samples[SLOT[k]];
            assert(poll >= s.available);
            trial.hit[k] = true;
            ++hits[k];
            states.push_back(poll - s.available);
            if (k == 2) action.push_back(poll - s.available);
            if (k == 3) {
                tap.push_back(poll - s.available);
                tap_age.push_back(poll - s.produced);
            }
            return;
        }
        assert(buttons == 0); // the driver must not invent a combination
        const int k = poll < trial.samples[SLOT[3]].available ? 0 : 1;
        const auto released_at = trial.samples[SLOT[k + 2] + 1].available;
        if (trial.hit[k + 2] && !trial.released[k] && poll >= released_at) {
            trial.released[k] = true;
            if (k == 1) tap_up.push_back(poll - released_at);
        }
    }

    void print() {
        for (auto n : hits) std::printf(" %6.2f", 100.0 * (1 - double(n) / (PHASES * TRIALS)));
        std::printf(" %6u %5u", incomplete, stuck);
        for (auto v : {&states, &action, &tap, &tap_up, &tap_age}) {
            if (v->empty()) {
                std::printf("     -/    -");
                continue;
            }
            std::sort(v->begin(), v->end());
            auto rank = [v](int p) { return unsigned((*v)[(v->size() * p + 99) / 100 - 1]); };
            std::printf(" %5u/%5u", rank(50), rank(99));
        }
        std::puts("");
    }
};

void simulate(const usbd_class_driver_t &driver, unsigned period, Batch batch, Stats &stats) {
    const auto *cfg = xinput_configuration_descriptor(polling_interval());
    const auto *itf = reinterpret_cast<const tusb_desc_interface_t *>(cfg + cfg[0]);
    const unsigned step = 1000 * polling_interval();
    for (unsigned phase = 0; phase < PHASES; ++phase) {
        driver.reset(0);
        xinput_reset_input();
        in = out = {};
        const auto length = driver.open(0, itf, cfg[2] - cfg[0]);
        assert(length == cfg[2] - cfg[0]);
        std::vector<Trial> trials(TRIALS);
        const auto end = generate(trials, phase, period, batch);
        uint64_t poll = 1 + step * (2 * phase + 1) / (2 * PHASES);
        unsigned next = 0, active = 0;
        for (now = 0; now < end; now += LOOP_US) {
            // Host takes the armed packet. The device still sees IN busy
            // until tud_task() dispatches its completion after the BT batch.
            const bool complete = now >= poll && in.busy;
            if (complete) stats.observe(trials[active], poll);
            if (now >= poll) poll += step;
            while (next < TRIALS * SAMPLES) {
                const auto &s = trials[next / SAMPLES].samples[next % SAMPLES];
                if (now < s.available) break;
                active = next++ / SAMPLES;
                uint8_t raw[63] = {128, 128, 128, 128, 0, 0, 0, s.buttons};
                xinput_on_dualsense_report(raw, sizeof(raw));
            }
            if (complete) {
                in.busy = false;
                driver.xfer_cb(0, 0x81, XFER_RESULT_SUCCESS, 20);
            }
            xinput_task();
        }
        for (const auto &t : trials) {
            if (!t.hit[0] || !t.hit[1] || !t.hit[2]) ++stats.incomplete;
            for (int k = 0; k < 2; ++k)
                if (t.hit[2 + k] && !t.released[k]) ++stats.stuck;
        }
    }
}
} // namespace

int main() {
    uint8_t count;
    auto *driver = usbd_app_driver_get_cb(&count);
    driver->init();
    xinput_init();
    const char *batches[] = {"regular", "all", "late-up", "no-lead"};
    const char *modes[] = {"250", "500", "1000", "RT"};
    std::puts("Simulation: 64 USB phases x 128 trials, 20 us loop, one sample/state. BT 1250 has +/-100 us jitter.");
    std::puts("Lost % per state. Incomp = incomplete sequences. Stuck = seen actions without a neutral before the next gesture.");
    std::puts("P50/P99 us for hits only, from BT availability to host IN poll. Tap age includes the simulated batch delay.");
    std::puts("  BT   batch mode   D%    DR%   R+A%   tap% incomp stuck    all hits         R+A         tap      tap up     tap age");
    for (unsigned period : {1250, 1000, 4000}) {
        for (auto batch : {Regular, All, LateRelease, NoLead}) {
            for (mode = 0; mode < 4; ++mode) {
                Stats stats;
                simulate(*driver, period, batch, stats);
                std::printf("%4u %7s %4s", period, batches[batch], modes[mode]);
                stats.print();
            }
        }
    }
}
