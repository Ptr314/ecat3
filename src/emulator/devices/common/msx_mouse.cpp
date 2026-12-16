// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: MSX mouse, four strobed nibbles and two live buttons.

#include "msx_mouse.h"
#include "mouse.h"
#include <algorithm>

namespace {
class MSXMouse : public PluggableDevice, public HostMouse
{
    Interface strobe, sample, contacts;
    unsigned packet = 0, phase = 0, elapsed = 0, timeout = 1;
    bool active = false;
    std::atomic<bool> connected{true}, used{false};
    compat_mutex mutex;
    int64_t dx = 0, dy = 0;
    std::atomic<unsigned> buttons{0};

    static unsigned take(int64_t &axis) {
        const int delta = int(std::max<int64_t>(-127, std::min<int64_t>(128, axis)));
        axis -= delta;
        return unsigned(-delta) & 255;
    }
    void drive() {
        // Set bits are contacts pulling an XP7 pin low. Buttons are
        // independent of both the packet latch and the idle timer.
        const unsigned nibble = active ? (packet >> (12 - 4 * phase)) & 15 : 15;
        const unsigned pins = m_plugged ? (nibble ^ 15) | (buttons.load() << 4) : 0;
        if (contacts.value != pins) contacts.change(pins);
    }
    void clear_host() {
        compat_lock_guard lock(mutex);
        dx = dy = 0;
        buttons = 0;
        used = false;
        connected = m_plugged;
    }
    void plug_changed() override { reset(false); }

public:
    MSXMouse(InterfaceManager *im, EmulatorConfigDevice *cd)
        : PluggableDevice(im, cd), strobe(this, im, 1, "strobe", MODE_R, 1),
          sample(this, im, 1, "sample", MODE_R, 2), contacts(this, im, 6, "contacts", MODE_W) {
        device_class = "mouse";
        m_clocked = true;
    }
    emulator::Result load_config(SystemData *sd) override {
        auto result = PluggableDevice::load_config(sd);
        if (result) timeout = std::max(1u, unsigned(uint64_t(m_system_clock) * 1500 / 1000000));
        return result;
    }
    const char *plug_title() const override { return QT_TRANSLATE_NOOP("DeviceOptions", "Mouse"); }
    bool mouse_plugged() const override { return connected.load(); }
    bool mouse_used() const override { return used.load(); }
    void move(int x, int y, int mask) override {
        compat_lock_guard lock(mutex);
        if (!connected) return;
        dx += x;
        dy += y;
        if (mask >= 0) buttons = unsigned(mask) & 3;
    }
    void reset(bool) override {
        clear_host();
        active = false;
        packet = phase = elapsed = 0;
        drive();
    }
    void clock(unsigned ticks) override {
        elapsed += std::min(ticks, timeout - elapsed);
        if ((contacts.value >> 4) != buttons.load()) drive();
    }
    void interface_callback(unsigned id, unsigned value, unsigned old) override {
        if (!m_plugged) return;
        if (id == 2) {
            if (value && active && elapsed < timeout) used = true;
            return;
        }
        // The firmware leaves MSTB high. After idle, a write of that
        // same high level starts XH too. Reads never advance the shifter.
        if (!active || elapsed >= timeout || phase == 3) {
            if (!(value & 1)) return;
            compat_lock_guard lock(mutex);
            packet = (take(dx) << 8) | take(dy);
            phase = 0;
            active = true;
        } else {
            if (!((value ^ old) & 1)) return;
            ++phase;
        }
        elapsed = 0;
        drive();
    }
    void save_state(StateWriter &w) override {
        PluggableDevice::save_state(w);
        w.u("packet", packet);
        w.u("phase", phase);
        w.u("elapsed", elapsed);
        w.b("active", active);
    }
    emulator::Result load_state(const StateReader &r) override {
        auto result = PluggableDevice::load_state(r);
        if (!result) return result;
        clear_host();
        r.u("packet", packet);
        r.u("phase", phase);
        r.u("elapsed", elapsed);
        r.b("active", active);
        if (phase > 3 || packet > 65535 || elapsed > timeout)
            return emulator::Result::error(emulator::ErrorCode::ConfigError, name + ": invalid mouse packet");
        return result;
    }
    void state_restored() override {
        if (!m_plugged) active = false;
        drive();
    }
    std::vector<DeviceFieldInfo> get_device_fields() override {
        auto fields = PluggableDevice::get_device_fields();
        fields.push_back({"packet", "XH, XL, YH, YL", false});
        fields.push_back({"phase", "Nibble index, elapsed clocks, active, polled", false});
        return fields;
    }
    bool get_field(const std::string &field, unsigned from, unsigned to, DeviceFieldValue &out) override {
        if (field != "packet" && field != "phase")
            return PluggableDevice::get_field(field, from, to, out);
        out.numeric = true;
        if (field == "phase") out.values = {phase, elapsed, unsigned(active), unsigned(mouse_used())};
        else for (unsigned i = 0; i < 4; ++i) out.values.push_back((packet >> (12-4*i)) & 15);
        return true;
    }
};
}

ComputerDevice *create_msx_mouse(InterfaceManager *im, EmulatorConfigDevice *cd)
{
    return new MSXMouse(im, cd);
}
