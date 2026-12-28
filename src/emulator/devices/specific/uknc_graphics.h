// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: УК-НЦ graphics unit - indirect plane access and octet drawing

#pragma once

#include "emulator/core.h"

// Registers 177016-177026 on the peripheral processor's bus: how the УК-НЦ
// draws. The three before them - 177010 address, 177012 plane 0, 177014
// planes 1 and 2 - are indirect-memory (pp-indirect), and its address output
// is where the octets go (~address = pp-indirect.address).
//
//   177016  Pixel colour, one bit per plane (three bits)
//   177020  Background colour for pixels 1-4
//   177022  Background colour for pixels 5-8
//   177024  Pixel octet. Read loads background from RAM, write draws.
//   177026  Mask, each set bit inhibits writes to its plane
//
// The ROM draws everything through this: it puts the foreground colour in
// 177016, the background of eight dots in 177020/177022, and writes a slice of
// a character to 177024. Every bit set in that octet takes the foreground
// colour, every clear bit the background, and the three plane bytes go to
// memory at once - eight dots of any of eight colours in one bus cycle.
class UKNCGraphics: public AddressableDevice
{
private:
    RAM * m_plane[3]{};

    Interface i_address;            // 177010, the plane address of pp-indirect
    unsigned int address() const { return i_address.value & 0xFFFF; }

    unsigned int m_color = 0;       // 177016, three bits
    unsigned int m_bg_low = 0;      // 177020, dots 0-3
    unsigned int m_bg_high = 0;     // 177022, dots 4-7
    unsigned int m_octet = 0;       // 177024
    unsigned int m_mask = 0;        // 177026, three bits

    unsigned int m_draws = 0;       // octets drawn, for scripts

    void load_background();                     // reading 177024 takes the dots under the cursor
    void draw_octet(unsigned int octet);        // writing 177024 puts eight dots down

    void unpack_background(uint8_t out[3]) const;
    void pack_background(const uint8_t in[3]);

public:
    UKNCGraphics(InterfaceManager *im, EmulatorConfigDevice *cd);
    emulator::Result load_config(SystemData *sd) override;
    void reset(bool cold) override;

    unsigned int get_value(unsigned int address) override;
    void set_value(unsigned int address, unsigned int value, bool force=false) override;
    unsigned int get_value_word(unsigned int address) override;
    unsigned get_direct(unsigned address) override;
    unsigned int read_register(unsigned int address, bool peek);
    void set_value_word(unsigned int address, unsigned int value, bool force=false) override;

    std::vector<DeviceFieldInfo> get_device_fields() override;
    bool get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out) override;
    void save_state(StateWriter &w) override;
    emulator::Result load_state(const StateReader &r) override;
};

ComputerDevice * create_uknc_graphics(InterfaceManager *im, EmulatorConfigDevice *cd);
