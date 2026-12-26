// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: Host bus decoding and socket wiring for AY sound boards

#include "emulator/devices/common/ay8910.h"
#include "emulator/utils.h"

namespace {

// One adapter per mapped chip keeps the original device names, clock order,
// mixer inputs and snapshot sections. The mapper delivers the same transfer
// to both decoders on a dual board (through = 1).
class AYBoard : public AY8910
{
    enum Bus { Direct, BK, UKNC } m_bus = Direct;
    unsigned m_chip = 0;             // 0 for a single chip, otherwise 1 or 2
    bool m_selected = true;
    AYBoard *m_partner = nullptr;   // the second chip sharing this socket

    void bk_select(unsigned inverted);
    void plug_changed() override;

public:
    AYBoard(InterfaceManager *im, EmulatorConfigDevice *cd) : AY8910(im, cd) {}
    emulator::Result load_config(SystemData *sd) override;
    void reset(bool cold) override;
    unsigned get_value(unsigned address) override;
    unsigned get_value_word(unsigned address) override;
    void set_value(unsigned address, unsigned value, bool force) override;
    void set_value_word(unsigned address, unsigned value, bool force) override;
    bool sound_active() override;
    void save_state(StateWriter &w) override;
    emulator::Result load_state(const StateReader &r) override;
    std::vector<DeviceFieldInfo> get_device_fields() override;
    bool get_field(const std::string &field, unsigned from, unsigned to, DeviceFieldValue &out) override;
};

emulator::Result AYBoard::load_config(SystemData *sd)
{
    emulator::Result res = AY8910::load_config(sd);
    if (!res) return res;

    const std::string bus = str_tolower(cd->get_parameter("bus", false).value);
    if (bus == "bk")
        m_bus = BK;
    else if (bus == "word")
        m_bus = UKNC;
    else if (bus == "pins")
        m_pins = true;
    else if (!bus.empty() && bus != "direct")
        return emulator::Result::error(emulator::ErrorCode::ConfigError,
            "{AY8910|" + std::string(QT_TRANSLATE_NOOP("AY8910", "Unknown bus protocol")) + "} " + bus);

    m_chip = read_confg_value(cd, "chip", false, 0u);
    if (m_chip > 2 || (m_chip != 0 && m_bus != BK))
        return emulator::Result::error(emulator::ErrorCode::ConfigError,
            "{AY8910|" + std::string(QT_TRANSLATE_NOOP("AY8910", "Incorrect chip number")) + "}");
    m_selected = m_chip != 2;

    const std::string pair = cd->get_parameter("pair", false).value;
    if (!pair.empty()) {
        AYBoard *first = dynamic_cast<AYBoard*>(im->dm->get_device_by_name(pair, false));
        if (!first || first == this)
            return emulator::Result::error(emulator::ErrorCode::ConfigError,
                "{AY8910|" + std::string(QT_TRANSLATE_NOOP("AY8910", "Not an AY-3-8910")) + "} " + pair);
        m_socket = first;
        first->m_partner = this;
    }
    return emulator::Result::ok();
}

void AYBoard::reset(bool cold)
{
    m_selected = m_chip != 2;
    AY8910::reset(cold);
}

void AYBoard::plug_changed()
{
    reset(true);
    if (m_partner) m_partner->reset(true);
}

bool AYBoard::sound_active()
{
    // The second chip takes a share only after its first data write.
    return plugged() && (m_socket == this || was_written());
}

unsigned AYBoard::get_value(unsigned address)
{
    if (!plugged()) return _FFFF;
    if (m_bus == BK) return 0xFF;
    if (m_bus == UKNC) return 0;
    return get_direct(address);
}

unsigned AYBoard::get_value_word(unsigned address)
{
    if (!plugged()) return _FFFF;
    if (m_bus == BK) return 0xFFFF;
    if (m_bus == UKNC) return 0;
    return get_direct(address & ~1u) | (get_direct(address | 1) << 8);
}

void AYBoard::set_value(unsigned address, unsigned value, bool force)
{
    // Debugger writes can reach an unplugged chip.
    if (!plugged() && !force) return;
    if (m_bus == BK) {
        if (m_selected && !(address & 1)) write_data(value ^ 0xFF);
    } else if (m_bus == UKNC || (address & 1)) {
        // The UKNC module accepts either byte lane. Its buffers cancel
        // the inversion on the bus.
        write_data(value);
    } else {
        select(value);
    }
}

void AYBoard::set_value_word(unsigned, unsigned value, bool force)
{
    if (!plugged() && !force) return;
    if (m_bus == BK) {
        bk_select(value ^ 0xFFFF);
    } else {
        select(value);
        if (m_bus == Direct) write_data(value >> 8);
    }
}

void AYBoard::bk_select(unsigned inverted)
{
    if (m_chip != 0) {
        // TurboSound commands only switch chips, preserving both latches.
        // They take precedence over GryphonSound bits 15 and 14, as in
        // Ivan Kalininskiy's BK emulator (bk-catalog).
        const unsigned reg = inverted & 0xFF;
        if (reg == 0xFF || reg == 0xFE) {
            m_selected = (reg == 0xFF ? 1u : 2u) == m_chip;
            return;
        }
        if (inverted & 0xC000)
            m_selected = (inverted & (m_chip == 1 ? 0x8000 : 0x4000)) != 0;
        if (!m_selected) return;
    }
    select(inverted);
}

void AYBoard::save_state(StateWriter &w)
{
    AY8910::save_state(w);
    if (m_chip != 0) w.b("selected", m_selected);
}

emulator::Result AYBoard::load_state(const StateReader &r)
{
    emulator::Result res = AY8910::load_state(r);
    if (res && m_chip != 0) r.b("selected", m_selected);
    return res;
}

std::vector<DeviceFieldInfo> AYBoard::get_device_fields()
{
    std::vector<DeviceFieldInfo> fields = AY8910::get_device_fields();
    fields.push_back({"selected", "1 if the chip takes the data writes (a chip of a 2xAY board)", false});
    return fields;
}

bool AYBoard::get_field(const std::string &field, unsigned from, unsigned to, DeviceFieldValue &out)
{
    if (AY8910::get_field(field, from, to, out)) return true;
    if (field != "selected") return false;
    out.numeric = true;
    out.width = 0;
    out.values.push_back(m_selected ? 1 : 0);
    return true;
}

} // namespace

ComputerDevice * create_ay8910(InterfaceManager *im, EmulatorConfigDevice *cd)
{
    return new AYBoard(im, cd);
}
