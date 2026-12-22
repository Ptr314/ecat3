// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: Shared falling edges for PITs with synchronous gate connections.

#include "clock_feed.h"
#include "i8253.h"
#include "emulator/utils.h"

class I8253Clock : public ClockFeed
{
    std::vector<I8253*> timers;
    unsigned period = 0;
    unsigned first = 0;
    unsigned phase = 0;

public:
    I8253Clock(InterfaceManager *im, EmulatorConfigDevice *cd) : ClockFeed(im, cd) {}

    emulator::Result wiring_complete() override {
        const auto names = split_string(cd->get_parameter("timers", false).value, '|', true);
        for (const auto &name : names) {
            auto pit = dynamic_cast<I8253*>(im->dm->get_device_by_name(str_trim(name), false));
            const unsigned divider = pit ? pit->attach_clock(cpu, period) : 0;
            if (!divider)
                return emulator::Result::error(emulator::ErrorCode::ConfigError, "Invalid i8253-clock member " + name);
            period = divider;
            timers.push_back(pit);
        }
        first = read_confg_value(cd, "first_edge", false, period);
        if (!clock_ratio_one() || !first || first > period)
            return emulator::Result::error(emulator::ErrorCode::ConfigError, "Invalid i8253-clock period or phase");
        return emulator::Result::ok();
    }

    // Keep the timers and all ClockFeed observers on the same schedule.
    bool select_instruction_clock() override { return !im->dm->precise_clock(); }

    void clock(unsigned clocks) override {
        // The common two-PIT divider lets the compiler unroll both
        // directions and fold the phase arithmetic into shifts and masks.
        if (timers.size() == 2 && period == 4 && first == 2)
            run_group<2, 4, 2>(clocks);
        else
            run_group<0, 0, 0>(clocks);
    }

private:
    void finish_period(unsigned clocks, unsigned divider) {
        if (clocks) {
            elapsed(clocks);
            phase = unsigned((uint64_t(phase) + clocks) % divider);
        }
    }

    template<unsigned N, unsigned Period, unsigned First>
    void run_group(unsigned clocks) {
        const unsigned count = N ? N : unsigned(timers.size());
        const unsigned divider = Period ? Period : period;
        const unsigned edge = First ? First : first;
        const auto *const chips = timers.data();
        unsigned left = phase < edge ? edge - phase : divider - phase + edge;
        // With both timers unprogrammed and GATE stable, no fall can
        // change OUT. Keep the observer boundary at the last fall.
        if (N == 2 && chips[0]->shared_idle() && chips[1]->shared_idle()) {
            if (clocks >= left) {
                const unsigned rest = (clocks - left) % divider;
                elapsed(clocks - rest);
                clocks = rest;
                phase = edge == divider ? 0 : edge;
            }
            finish_period(clocks, divider);
            return;
        }
        const unsigned high = divider / 2;
        // The rise for the first fall may already have been sampled.
        if (left > high && clocks >= left - high)
            for (unsigned i = 0; i < count; ++i) chips[i]->shared_sample();
        while (clocks >= left) {
            unsigned ticks = 1 + (clocks - left) / divider;
            // Even a single fall can prime the timer's interval cache.
            for (unsigned i = 0; i < count; ++i) ticks = chips[i]->shared_limit(ticks);
            const unsigned span = left + (ticks - 1)*divider;
            elapsed(span);
            phase = edge == divider ? 0 : edge;
            clocks -= span;
            // All chips use the latched GATEs. Settle downstream outputs
            // before propagating asynchronous gate changes from upstream.
            for (unsigned i = 0; i < count; ++i) chips[i]->shared_advance(ticks);
            for (unsigned i = count; i; --i) chips[i-1]->shared_publish();

            // Each batch ends on a fall. Sample the next rise even if
            // the slice ends exactly there, before a guest write.
            if (clocks >= divider - high)
                for (unsigned i = 0; i < count; ++i) chips[i]->shared_sample();
            left = divider;
        }
        finish_period(clocks, divider);
    }

public:
    std::vector<DeviceFieldInfo> get_device_fields() override {
        auto fields = ClockFeed::get_device_fields();
        fields.push_back({"phase", "CPU clocks modulo the PIT period", false});
        return fields;
    }
    bool get_field(const std::string &field, unsigned from, unsigned to, DeviceFieldValue &out) override {
        if (field != "phase") return ClockFeed::get_field(field, from, to, out);
        out.numeric = true;
        out.width = 32;
        out.values.push_back(phase);
        return true;
    }
    void save_state(StateWriter &w) override {
        ClockFeed::save_state(w);
        w.n("phase", phase);
    }
    emulator::Result load_state(const StateReader &r) override {
        auto result = ClockFeed::load_state(r);
        if (!result) return result;
        r.u("phase", phase);
        if (phase >= period)
            return emulator::Result::error(emulator::ErrorCode::ConfigError, "Invalid i8253-clock phase");
        return emulator::Result::ok();
    }
};

ComputerDevice *create_i8253_clock(InterfaceManager *im, EmulatorConfigDevice *cd)
{
    return new I8253Clock(im, cd);
}
