// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: ZX Spectrum keyboard overlay on the machine keyboard

#pragma once

#include "emulator/core.h"

class Keyboard;

// Spectrum ROM reads port $FE with an active-low half-row
// mask on the high address byte. Bits 0-4 return five
// active-low keys per row. Games frequently select
// several half-rows and expect their bitwise AND.
//
// Ask the machine keyboard for held keys (ids_held())
// and map them onto the Spectrum matrix. Арго has its
// own keys but the tape supplies an unmodified ROM
// ($028E: LD L,$2F, LD DE,$FFFF, LD BC,$FEFE, IN A,(C)).
// Something must therefore present a Spectrum matrix in ZX
// mode. The schematic does not identify that circuit.
// Use the Spectrum legends printed on the machine's keys.
class ZXKeyboard: public AddressableDevice
{
private:
    Interface i_port;               // Full port address
    // Tape input shares bit 6 of the same
    // read. The ROM loader reads half-row
    // $7F for tape level and aborts if
    // bit 0 of that result indicates space.
    Interface i_ear;
    // Arrow keys drive the transport in ZX mode. Video
    // of the hardware shows LOAD "" followed by Up to start
    // tape, even with controls available during a game.
    // Games occupy the CPU and the Spectrum ROM has no hooks
    // at $0038, $0066, $028E, $0556 or $05E7. NMIADD is empty.
    // This points to the matrix hardware decoding these keys.
    Interface i_control;
    Keyboard * Source = nullptr;    // Source of held keys

    // Eight half-rows of five machine key names
    std::string m_matrix[8][5];
    unsigned int m_last = 0xFF;     // Last response for LOG

    void set_default_matrix();
    bool ear_level() const;
    void sample_keys();

    // Scan enable. On the real machine ZX mode
    // has no keyboard until Ф10. The video author
    // describes this as enabling keyboard scanning.
    bool m_scan = false;
    bool m_f10_down = false;
    // Rebuild the guest matrix during millisecond polling.
    // Spectrum ROM loops on $FE throughout tape loading
    // (LD-EDGE-1 at $05E7, roughly every fifty clocks).
    // Locking and copying the vector on each read would
    // do that work tens of thousands of times per second.
    uint8_t m_rows[8] = {0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F};
    unsigned int m_control = 0;     // Latched tape transport command
    unsigned int m_ticks = 0;       // Millisecond key poll

public:
    ZXKeyboard(InterfaceManager *im, EmulatorConfigDevice *cd);

    emulator::Result load_config(SystemData *sd) override;

    void clock(unsigned int counter) override;
    void reset(bool cold) override;
    void save_state(StateWriter &w) override;
    emulator::Result load_state(const StateReader &r) override;

    unsigned int get_value(unsigned int address) override;
    unsigned int get_direct(unsigned int address) override;
    void set_value(unsigned int address, unsigned int value, bool force=false) override;

    std::vector<DeviceFieldInfo> get_device_fields() override;
    bool get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out) override;
};

ComputerDevice * create_zx_keyboard(InterfaceManager *im, EmulatorConfigDevice *cd);
