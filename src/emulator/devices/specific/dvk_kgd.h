// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: ДВК monochrome graphics controller КГД

#pragma once

#include <vector>

#include "emulator/core.h"

#define KGD_WIDTH       400
#define KGD_HEIGHT      286
#define KGD_LINE_BYTES  50
#define KGD_VRAM_SIZE   16384

// КГД graphics controller with 16 KiB video RAM accessible
// to the CPU only via registers. Double each pixel horizontally
// in the 400 x 286 image. The terminal (КСМ or 15ИЭ) shares
// its monitor with КГД. ksm-display implements the overlay.
//
//   176640  Control bit 15 enables graphics, bit 14 blanks
//           terminal text.
//   176642  Video byte at the address in 176644
//   176644  14-bit address
//   176646  Raster counter, row bits 11-15 and column bits 0-10
//
// Each line occupies 50 consecutive bytes, bit 0
// leftmost (MAME dvk_kgd.cpp and forth32 replica).
class DVKKGD: public AddressableDevice
{
private:
    unsigned int m_cr = 0;
    unsigned int m_ar = 0;
    std::vector<uint8_t> m_vram;
    uint64_t m_ticks = 0;           // for the raster counter
    unsigned int m_line_ticks = 1;  // clocks per 64.9 us terminal scan line

public:
    DVKKGD(InterfaceManager *im, EmulatorConfigDevice *cd);
    emulator::Result load_config(SystemData *sd) override;
    void reset(bool cold) override;
    void clock(unsigned int counter) override;

    unsigned int get_value(unsigned int address) override;
    unsigned get_direct(unsigned address) override;
    void set_value(unsigned int address, unsigned int value, bool force=false) override;
    unsigned int get_value_word(unsigned int address) override;
    void set_value_word(unsigned int address, unsigned int value, bool force=false) override;

    // ksm-display samples pixels directly like КСМ RAM, without reading CPU registers.
    bool graphics_on() const { return (m_cr & 0100000) != 0; }
    bool text_off() const { return (m_cr & 0040000) != 0; }
    bool pixel(unsigned x, unsigned y) const
    {
        const unsigned bit = y * KGD_WIDTH + x;
        return ((m_vram[bit >> 3] >> (bit & 7)) & 1) != 0;
    }

    std::vector<DeviceFieldInfo> get_device_fields() override;
    bool get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out) override;
    void save_state(StateWriter &w) override;
    emulator::Result load_state(const StateReader &r) override;
};

ComputerDevice * create_dvk_kgd(InterfaceManager *im, EmulatorConfigDevice *cd);
