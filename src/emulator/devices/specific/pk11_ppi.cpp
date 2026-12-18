// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: PK-11 D26, D22 printer control and D27 data latch.

#include "pk11_ppi.h"
#include "emulator/devices/common/i8255.h"

namespace {
class PK11PPI : public I8255
{
    Interface mouse, joy, msd, mstb, sample, slct, lpt, pd;
    unsigned contacts() const {
        return (mouse.input_level(0) | joy.input_level(0)) & 63;
    }
    unsigned pa() {
        const unsigned control = I8255::get_value(3);
        // With PA released, pull-ups on XP7 and inactive printer controls.
        const unsigned latch = (control & 0x90) == 0x80 ? I8255::get_value(0) : 0xf0;
        return latch & ~(contacts() << 1 & 0x60) & (slct.input_level(0) ? 255 : 0xef);
    }
    void outputs() {
        const unsigned a = pa();
        // XP5 in /PRST, /PSTB, /PSEL, /PAFD order. P5.14 inverts
        // pin 2 (PA3), P5.13 inverts pin 3 (PA2).
        lpt.change(15 ^ ((a & 3) | ((a & 8) >> 1) | ((a & 4) << 1)));
        mstb.change((a >> 7) & 1);
    }
    void directions() { msd.change(15 ^ (contacts() & 15)); }

public:
    PK11PPI(InterfaceManager *im, EmulatorConfigDevice *cd)
        : I8255(im, cd), mouse(this, im, 6, "mouse", MODE_R, 5),
          joy(this, im, 6, "joy", MODE_R, 5), msd(this, im, 4, "msd", MODE_W),
          mstb(this, im, 1, "mstb", MODE_W), sample(this, im, 1, "sample", MODE_W),
          slct(this, im, 1, "slct", MODE_R), lpt(this, im, 4, "lpt", MODE_W),
          pd(this, im, 8, "pd", MODE_W) {}

    void reset(bool cold) override {
        I8255::reset(cold);
        if (cold) pd.change(0);
        outputs();
        sample.change(0);
        directions();
    }
    void interface_callback(unsigned id, unsigned v, unsigned old) override {
        if (id == 5) directions();
        else I8255::interface_callback(id, v, old);
    }
    unsigned get_direct(unsigned address) override {
        return (address & 3) == 0 ? pa() : I8255::get_value(address);
    }
    unsigned get_value(unsigned address) override {
        if ((address & 3) == 2 && (I8255::get_value(3) & 8)) {
            sample.change(1);
            sample.change(0);
        }
        return get_direct(address);
    }
    void set_value(unsigned address, unsigned value, bool force = false) override {
        I8255::set_value(address, value, force);
        if (force) return;
        switch (address & 3) {
        case 0:
            if ((I8255::get_value(3) & 0x90) == 0x80) outputs();
            break;
        case 1:
            // D22.12 selects D27 on /IOW independently of D26's PB direction.
            pd.change(value & 255);
            break;
        case 3:
            if (value & 128) outputs();
            break;
        }
    }
    std::vector<DeviceFieldInfo> get_device_fields() override {
        auto fields = I8255::get_device_fields();
        fields.push_back({"pins", "PA, PB, PC as read by D26", false});
        fields.push_back({"printer", "D27, /PRST, /PSTB, /PSEL, /PAFD", false});
        return fields;
    }
    bool get_field(const std::string &field, unsigned from, unsigned to, DeviceFieldValue &out) override {
        if (field != "pins" && field != "printer") return I8255::get_field(field, from, to, out);
        out.numeric = true;
        if (field == "pins") out.values = {pa(), get_direct(1), get_direct(2)};
        else {
            out.values.push_back(pd.value);
            for (unsigned i = 0; i < 4; ++i) out.values.push_back((lpt.value >> i) & 1);
        }
        return true;
    }
};
}

ComputerDevice *create_pk11_ppi(InterfaceManager *im, EmulatorConfigDevice *cd)
{
    return new PK11PPI(im, cd);
}
