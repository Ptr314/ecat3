// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: Intel 8279 keyboard/display controller, sensor RAM subset.

#include "i8279.h"
#include "emulator/state.h"

namespace {
// Sensor mode only. No key matrix or display RAM yet.
class I8279 : public AddressableDevice
{
    Interface irq;
    unsigned mode = 0, divider = 0, cursor = 0, clear_ticks = 0;
    bool increment = false, locked = false;
    uint8_t rows[8] = {};

    void release() {
        locked = false;
        irq.change(0);
    }

public:
    I8279(InterfaceManager *im, EmulatorConfigDevice *cd)
        : AddressableDevice(im, cd), irq(this, im, 1, "irq", MODE_W)
    {
        m_clocked = can_read = can_write = true;
        addresable_size = 2;
    }

    void reset(bool cold) override {
        AddressableDevice::reset(cold);
        mode = divider = cursor = clear_ticks = 0;
        increment = false;
        for (auto &row : rows) row = 0;
        release();
    }

    void clock(unsigned ticks) override {
        clear_ticks = ticks < clear_ticks ? clear_ticks - ticks : 0;
    }

    bool byte_wide() const override { return true; }
    unsigned get_direct(unsigned a) override {
        return a & 1 ? (clear_ticks ? 0200 : 0) : rows[cursor];
    }
    unsigned get_value(unsigned a) override {
        const unsigned value = get_direct(a);
        if (!(a & 1) && increment) cursor = (cursor + 1) & 7;
        return value;
    }
    unsigned get_value_word(unsigned a) override { return get_value(a); }
    void set_value_word(unsigned a, unsigned v, bool force=false) override {
        set_value(a, v & 255, force);
    }

    void set_value(unsigned a, unsigned v, bool force=false) override {
        if (force) return;
        if (!(a & 1)) {
            note_unsupported("i8279 display data");
            return;
        }
        switch (v & 0340) {
        case 0000:
            mode = v & 037;
            if ((mode & 7) != 4) note_unsupported("i8279 non-sensor mode");
            break;
        case 0040:
            divider = v & 037;
            if (!divider) note_unsupported("i8279 zero divider");
            break;
        case 0100:
            cursor = v & 7;
            increment = (v & 020) != 0;
            break;
        case 0300:
            if (v & 3) {
                cursor = 0; // CF or CA resets the sensor address, not the data.
                release();
            }
            // Model a display clear as one internal cycle per RAM cell.
            if (v & 021) clear_ticks = 16 * divider;
            break;
        case 0340:
            release();
            break;
        default:
            note_unsupported("i8279 display command");
        }
    }

    std::vector<DeviceFieldInfo> get_device_fields() override {
        auto fields = AddressableDevice::get_device_fields();
        fields.push_back({"sensor", "Mode, divider, row, auto-increment, locked, clear clocks left", false});
        return fields;
    }
    bool get_field(const std::string &field, unsigned from, unsigned to, DeviceFieldValue &out) override {
        if (field != "sensor") return AddressableDevice::get_field(field, from, to, out);
        out.numeric = true;
        out.width = 16;
        out.values = {mode, divider, cursor, increment, locked, clear_ticks};
        return true;
    }

    void save_state(StateWriter &w) override {
        AddressableDevice::save_state(w);
        w.n("mode", mode);
        w.n("divider", divider);
        w.n("cursor", cursor);
        w.n("clear_ticks", clear_ticks);
        w.b("increment", increment);
        w.b("locked", locked);
        w.array("rows", rows, 8);
    }
    emulator::Result load_state(const StateReader &r) override {
        emulator::Result res = AddressableDevice::load_state(r);
        if (!res) return res;
        r.u("mode", mode);
        r.u("divider", divider);
        r.u("cursor", cursor);
        r.u("clear_ticks", clear_ticks);
        r.b("increment", increment);
        r.b("locked", locked);
        r.array("rows", rows, 8);
        if (mode > 037 || divider > 037 || cursor > 7 || clear_ticks > 16 * 31)
            return emulator::Result::error(emulator::ErrorCode::ConfigError, "Invalid i8279 state");
        return emulator::Result::ok();
    }
};
}

ComputerDevice *create_i8279(InterfaceManager *im, EmulatorConfigDevice *cd)
{
    return new I8279(im, cd);
}
