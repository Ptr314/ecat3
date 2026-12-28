// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: AZBK controller of the БК (MAXIOL): Covox and sound DMA, header

#pragma once

#include <cstdint>

#include "emulator/core.h"
#include "emulator/devices/common/sound.h"

class AZBK;
class AY8910;

// AZBK sound (MAXIOL thread 5556). Stereo 16-bit Covox at 177200-177206,
// interception control at 177212 and audio DMA at 177160-177170
// (mono PCM16 or mono/stereo IMA ADPCM from AZ memory at 44100 Hz).
//
// The БК speaker mixes in a stereo sum of Covox and DMA via mix.
// MAXIOL does not specify whether they share a DAC. DMA follows
// emulated time and has no interrupts. Follow MAXIOL's encoder with
// standard IMA ADPCM and zero initial state. Each byte holds two
// mono samples (low first) or one stereo frame (low nibble left).
//
// BK-0011M-azbk.ext maps two ay8910 devices at
// 177172-177175. Bit 3 of 177212 selects YM2149 (0)
// or AY-3-8910 (1). The ym line is high for YM2149.
//
// Writes to 177714 still reach the БК port. When bit 1 of 177212 is
// clear, MAXIOL describes automatic Legacy AY/Covox detection. The first
// AY (ay parameter) uses the БК adapter protocol, complemented register
// word then complemented data byte. Covox targets 177200/177202 as via
// 177206. In mono (bit 0 clear) feed the low byte to both channels.
// Stereo writes update left from the low byte and, for words, right
// from the high byte. The detection rule is undocumented. Infer it from
// MAXIOL's AZPSG17 and SNDTST09. Words select AY registers and bytes
// supply data. Starting at the third consecutive write of one width,
// treat the stream as Covox. Commit a word sample only when another word
// follows, since a byte would indicate AY data. Speaker interception
// at 177716 (bit 2) is unimplemented. The БК speaker runs independently.
//
// Parameters
// board   azbk device
// ay      optional AY receiving writes via 177714
// rate    DMA sample rate in Hz (44100)
class AZBKSound: public AddressableDevice, public SoundSource
{
private:
    AZBK * m_board = nullptr;
    AY8910 * m_ay = nullptr;            // AY receiving 177714
    Interface i_ym;                     // high selects YM2149 for both chips
    unsigned int m_rate = 44100;

    // DMA
    unsigned int m_dma_csr = 0;         // 177160
    unsigned int m_dma_page = 0;        // 177162
    unsigned int m_dma_len_hi = 0;      // 177164
    unsigned int m_dma_len_lo = 0;      // 177166
    bool m_dma_on = false;
    uint32_t m_dma_pos = 0;             // byte offset from start
    uint32_t m_dma_bytes = 0;           // length in bytes
    unsigned int m_nibble = 0;          // second nibble of mono IMA byte
    int32_t m_pred[2]{};                // IMA sample and step index per channel
    int32_t m_index[2]{};
    uint64_t m_acc = 0;                 // clocks times sample rate
    int32_t m_dma_left = 0;
    int32_t m_dma_right = 0;
    uint32_t m_samples = 0;
    uint32_t m_hash = 2166136261u;      // DMA samples for scripts

    // Covox and control
    int32_t m_left = 0;
    int32_t m_right = 0;
    unsigned int m_control = 0;         // 177212

    // 177714 last write type (0 none, 1 word, 2
    // byte), consecutive count capped at 3 and
    // pending Covox word awaiting a following word.
    unsigned int m_legacy_last = 0;
    unsigned int m_legacy_run = 0;
    bool m_legacy_pending = false;
    unsigned int m_legacy_word = 0;

    unsigned int read_register(unsigned int address) const;
    void write_register(unsigned int address, unsigned int value, bool word);
    void legacy_write(unsigned int value, bool word);
    void covox_sample(unsigned int value, bool word);
    void dma_control(unsigned int value);
    void dma_start();
    void dma_sample();
    uint8_t dma_byte(uint32_t offset) const;
    static int32_t ima_step(int32_t &pred, int32_t &index, unsigned int nibble);

public:
    AZBKSound(InterfaceManager *im, EmulatorConfigDevice *cd);
    emulator::Result load_config(SystemData *sd) override;
    void reset(bool cold) override;
    void clock(unsigned int counter) override;

    unsigned int get_value(unsigned int address) override;
    unsigned int get_value_word(unsigned int address) override;
    void set_value(unsigned int address, unsigned int value, bool force=false) override;
    void set_value_word(unsigned int address, unsigned int value, bool force=false) override;

    int32_t sound_sample(int64_t amplitude) override;
    int32_t sound_sample_left(int64_t amplitude) override;
    int32_t sound_sample_mono(int64_t amplitude) override;
    bool sound_stereo() override { return true; }
    bool sound_volatile() override { return false; }

    void save_state(StateWriter &w) override;
    emulator::Result load_state(const StateReader &r) override;

    std::vector<DeviceFieldInfo> get_device_fields() override;
    bool get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out) override;
};

ComputerDevice * create_azbk_sound(InterfaceManager *im, EmulatorConfigDevice *cd);
