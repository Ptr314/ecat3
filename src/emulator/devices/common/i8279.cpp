// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: Intel 8279 keyboard/display controller, sensor RAM subset.

#include "i8279.h"
#include "emulator/state.h"
#include <algorithm>

namespace {
class I8279 : public AddressableDevice
{
    Interface irq, sl, rl;
    unsigned mode = 0, divider = 0, cursor = 0, clear_ticks = 0;
    bool increment = false, locked = false;
    uint8_t rows[8] = {};
    unsigned phase = 0, row = 0, scans = 0, requests = 0;
    bool pending = false;
    uint8_t sample[8] = {};
    uint8_t display[16] = {};
    unsigned address = 0, inhibit = 0;
    bool display_read = false, display_ai = false;

    // Domain clocks strictly before the next SL strobe. No line or
    // port can change during this interval. Never defer a display clear.
    unsigned deferred = 0, deadline = 0;

    unsigned row_period() const { return (mode & 7) == 4 ? 64 * divider : 0; }

    void sync_clock() {
        if (deferred) ComputerDevice::system_clock(deferred);
        deferred = deadline = 0;
    }

    void scan_row() {
        sl.change(row);
        sample[row] = rl.value & rl.connected_bits();
        if (++row < 8) return;
        row = 0;
        ++scans;
        if (std::equal(sample, sample + 8, rows)) return;
        // Keep the accepted image intact. After CF/EOI the next
        // completed sweep is compared to that same image again.
        if (locked) {
            pending = true;
            return;
        }
        std::copy(sample, sample + 8, rows);
        locked = true;
        ++requests;
        irq.change(1);
    }

    void release() {
        locked = pending = false;
        irq.change(0);
    }

public:
    I8279(InterfaceManager *im, EmulatorConfigDevice *cd)
        : AddressableDevice(im, cd), irq(this, im, 1, "irq", MODE_W),
          sl(this, im, 3, "sl", MODE_W), rl(this, im, 8, "rl", MODE_R)
    {
        m_clocked = can_read = can_write = true;
        addresable_size = 2;
    }

    void reset(bool cold) override {
        sync_clock(); // Reset the scan, keep the input divider phase.
        AddressableDevice::reset(cold);
        mode = divider = cursor = clear_ticks = 0;
        phase = row = scans = requests = address = inhibit = 0;
        display_read = display_ai = increment = false;
        for (auto &v : sample) v = 0;
        for (auto &v : display) v = 0;
        for (auto &row : rows) row = 0;
        release();
    }

    void system_clock(unsigned counter) override {
        if (counter < deadline - deferred) {
            deferred += counter;
            return;
        }
        // Keep the two advances separate even for a full UINT_MAX batch.
        sync_clock();
        ComputerDevice::system_clock(counter);
        if (clear_ticks || clock_miltiplier != 1) return;
        const unsigned period = row_period();
        deadline = period ? unsigned(std::min<uint64_t>(UINT_MAX,
            uint64_t(period - phase) * clock_divider - clock_stored)) : UINT_MAX;
    }

    void clock(unsigned ticks) override {
        clear_ticks = ticks < clear_ticks ? clear_ticks - ticks : 0;
        const unsigned period = row_period();
        if (!period) return;
        while (ticks >= period - phase) {
            ticks -= period - phase;
            phase = 0;
            scan_row();
        }
        phase += ticks;
    }

    bool byte_wide() const override { return true; }
    unsigned get_direct(unsigned a) override {
        if (a & 1) return (clear_ticks ? 0200 : 0) | (pending ? 0100 : 0);
        return display_read ? display[address] : rows[cursor];
    }
    unsigned get_value(unsigned a) override {
        const unsigned value = get_direct(a);
        if (!(a & 1)) {
            if (display_read && display_ai) address = (address + 1) & 15;
            if (!display_read && increment) cursor = (cursor + 1) & 7;
        }
        return value;
    }

    void set_value(unsigned a, unsigned v, bool force=false) override {
        if (force) return;
        if (!(a & 1)) {
            if (clear_ticks) return;
            unsigned keep = ((inhibit & 010) ? 0360 : 0) | ((inhibit & 004) ? 017 : 0);
            display[address] = (display[address] & keep) | (v & ~keep);
            if (display_ai) address = (address + 1) & 15;
            return;
        }
        sync_clock();
        switch (v & 0340) {
        case 0000:
            mode = v & 037;
            row = phase = 0;
            if ((mode & 7) != 4) note_unsupported("i8279 non-sensor mode");
            break;
        case 0040:
            divider = v & 037;
            phase = 0;
            if (!divider) note_unsupported("i8279 zero divider");
            break;
        case 0100:
            display_read = false;
            cursor = v & 7;
            increment = (v & 020) != 0;
            break;
        case 0140:
        case 0200:
            display_read = (v & 0340) == 0140;
            address = v & 017;
            display_ai = (v & 020) != 0;
            break;
        case 0240:
            inhibit = v & 017;
            break;
        case 0300:
            if (v & 3) {
                cursor = 0; // CF or CA resets the sensor address, not the data.
                release();
            }
            // Model a display clear as one internal cycle per RAM cell.
            if (v & 021) {
                const unsigned pattern[] = {0, 0, 0x20, 0xff};
                for (auto &cell : display) cell = pattern[(v >> 2) & 3];
                clear_ticks = 16 * divider;
                address = 0;
            }
            break;
        case 0340:
            release();
            break;
        }
    }

    std::vector<DeviceFieldInfo> get_device_fields() override {
        auto fields = AddressableDevice::get_device_fields();
        fields.push_back({"sensor", "Mode, divider, row, auto-increment, locked, clear clocks left", false});
        fields.push_back({"rows", "Latched sensor RAM", false});
        fields.push_back({"scan", "Sweeps, next SL, clocks in row, overrun, IRQ edges", false});
        fields.push_back({"requests", "Sensor IRQ edges", false});
        return fields;
    }
    bool get_field(const std::string &field, unsigned from, unsigned to, DeviceFieldValue &out) override {
        sync_clock();
        out.numeric = true;
        out.width = (field == "requests" || field == "scan") ? 32 : 16;
        if (field == "rows") out.values.assign(rows, rows + 8);
        else if (field == "scan") out.values = {scans, row, phase, pending, requests};
        else if (field == "requests") out.values = {requests};
        else if (field == "sensor") out.values = {mode, divider, cursor, increment, locked, clear_ticks};
        else return AddressableDevice::get_field(field, from, to, out);
        return true;
    }

    void save_state(StateWriter &w) override {
        sync_clock();
        AddressableDevice::save_state(w);
        w.n("mode", mode);
        w.n("divider", divider);
        w.n("cursor", cursor);
        w.n("clear_ticks", clear_ticks);
        w.b("increment", increment);
        w.b("locked", locked);
        w.n("phase", phase);
        w.n("row", row);
        w.n("scans", scans);
        w.n("requests", requests);
        w.b("pending", pending);
        w.n("address", address);
        w.n("inhibit", inhibit);
        w.b("display_read", display_read);
        w.b("display_ai", display_ai);
        w.array("sample", sample, 8);
        w.array("display", display, 16);
        w.array("rows", rows, 8);
    }
    emulator::Result load_state(const StateReader &r) override {
        deferred = deadline = clock_stored = 0;
        emulator::Result res = AddressableDevice::load_state(r);
        if (!res) return res;
        r.u("mode", mode);
        r.u("divider", divider);
        r.u("cursor", cursor);
        r.u("clear_ticks", clear_ticks);
        r.b("increment", increment);
        r.b("locked", locked);
        r.u("phase", phase);
        r.u("row", row);
        r.u("scans", scans);
        r.u("requests", requests);
        r.b("pending", pending);
        r.u("address", address);
        r.u("inhibit", inhibit);
        r.b("display_read", display_read);
        r.b("display_ai", display_ai);
        r.array("sample", sample, 8);
        r.array("display", display, 16);
        r.array("rows", rows, 8);
        if (clock_stored >= clock_divider || mode > 037 || divider > 037 || cursor > 7 || clear_ticks > 16 * 31 ||
            row > 7 || (divider ? phase >= 64 * divider : phase != 0) ||
            address > 15 || inhibit > 017 || (pending && !locked))
            return emulator::Result::error(emulator::ErrorCode::ConfigError, "Invalid i8279 state");
        return emulator::Result::ok();
    }
};
}

ComputerDevice *create_i8279(InterfaceManager *im, EmulatorConfigDevice *cd)
{
    return new I8279(im, cd);
}
