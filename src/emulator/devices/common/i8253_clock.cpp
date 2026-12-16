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

    void clock(unsigned clocks) override {
        while (clocks) {
            const unsigned left = phase < first ? first - phase : period - phase + first;
            // Sample even when this slice ends on the rise, before
            // any guest write at that boundary. Within a batch the
            // intervening rises see unchanged pins and no new triggers.
            const unsigned high = period / 2;
            if (left > high && clocks >= left - high)
                for (auto pit : timers) pit->sample_gates();
            if (clocks < left) {
                elapsed(clocks);
                phase = unsigned((uint64_t(phase) + clocks) % period);
                return;
            }
            unsigned ticks = 1 + (clocks - left) / period;
            for (auto pit : timers) ticks = pit->ticks_to_edge(ticks);
            const unsigned span = left + (ticks - 1)*period;
            elapsed(span);
            phase = first == period ? 0 : first;
            clocks -= span;
            // All chips use the latched GATEs. Settle downstream outputs
            // before propagating asynchronous gate changes from upstream.
            for (auto pit : timers) pit->advance(ticks);
            for (auto it = timers.rbegin(); it != timers.rend(); ++it) (*it)->publish();
        }
    }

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
