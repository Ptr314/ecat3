// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: ДВК floppy controller MX (3.057.122)

#pragma once

#include <map>
#include <vector>

#include "emulator/core.h"
#include "emulator/devices/common/fdd.h"

#define DVK_MX_MAX_DRIVES   4

// ДВК MX floppy controller for up to four 5.25-inch FM drives.
// Transfer entire tracks as words. Software defines sectors
// and formatting. Only sync word 000363 is required.
// A read searches for it and delivers it as the first word.
//
//   177130  MXCS  Bit 1 inhibits selection (when clear, bits 2-3 select drive),
//                 4 step, 5 direction (1 inward), 6 motor,
//                 7 timer (write enables 2 kHz, read reports and clears tick),
//                 8 write underrun, 9 index, 10 write protect,
//                 11 track zero, 12 upper side, 13 write,
//                 14 start (momentary), 15 word ready (TR).
//   177132        Read the received word or supply the next word
//                 to write. Either access clears TR.
//                 The driver polls TR without interrupts.
//
// Start waits for index. Read from sync until the
// following index at 128 us per word (32 FM cells
// at 250 kHz). The next word overwrites unread data.
// Writing starts at index and continues past
// the next index onto the start of the same track.
// Each word consumes the write register and raises
// TR. Failure to refill by word end sets error
// and stops recording. Clearing write also stops it.
//
// The drive stores whole tracks as words (fm_dvk_mx),
// preserving custom formats and erased tracks.
// Flat dvk_mx_dsk images as in MAME hold 11 sectors
// of 256 bytes per track side, sides in sequence
// (80 x 2 tracks, 450560 bytes). Build RT-11
// tracks on load and extract sectors by sync
// word on save. Raw .mfm retains complete tracks.
//
// Writing bit 4 starts a 2 ms step pulse. Move the head
// at pulse end. Retriggering restarts the pulse, so the
// driver's two consecutive writes yield one step as in MAME.
class DVKMX: public FDC
{
private:
    Interface i_select;
    Interface i_side;
    Interface i_motor_on;

    struct Drive {
        FDD * fdd = nullptr;
        int track = 0;          // physical track under head
    };
    FDD * track_drive(Drive * d);
    // Legacy snapshot tracks keyed by track * 2 +
    // side. Copy to the drive in state_restored().
    std::map<unsigned int, std::vector<uint16_t>> m_legacy[DVK_MX_MAX_DRIVES];
    Drive m_drives[DVK_MX_MAX_DRIVES];
    unsigned int m_drives_count = 0;

    enum Op { OP_IDLE = 0, OP_WAIT_READ, OP_READ, OP_WAIT_WRITE, OP_WRITE };

    unsigned int m_csr = 0;         // latched MXCS bits
    unsigned int m_rbuf = 0;
    unsigned int m_wbuf = 0;
    bool m_tr = false;
    bool m_err = false;
    bool m_timer_tick = false;

    unsigned int m_op = OP_IDLE;
    std::vector<uint16_t> m_track;  // track under head in words
    unsigned int m_pos = 0;         // next track word
    unsigned int m_shift = 0;       // word being written
    // After crossing index overwrite the start of the same track.
    bool m_wrapped = false;
    unsigned int m_wrap = 0;

    // Domain clocks per revolution, word, index pulse and timer tick
    uint64_t m_rev_ticks = 0;
    uint64_t m_word_ticks = 0;
    uint64_t m_index_ticks = 0;
    uint64_t m_timer_ticks = 0;
    uint64_t m_angle = 0;           // position since index
    uint64_t m_word_left = 0;       // time to word end
    uint64_t m_timer_left = 0;
    uint64_t m_step_left = 0;       // step still pending

    unsigned int m_reads = 0;       // track read/write counts for scripts
    unsigned int m_writes = 0;
    unsigned int m_underruns = 0;
    unsigned int m_steps = 0;
    unsigned int m_written = 0;     // words in last track written
    std::vector<uint16_t> m_last_write;

    // Recent MXCS writes expose driver activity in trace.
    static const unsigned int TRACE_SIZE = 64;
    unsigned int m_trace[TRACE_SIZE] = {};
    unsigned int m_trace_count = 0;

    bool m_step_dir = false;        // direction of step pending pulse end

    Drive * current();
    bool selected_loaded();
    void update_drive_lines();
    int head_side(FDD * f);
    void build_track();
    void store_track();
    void start_word();
    void put_word(uint16_t w);

public:
    DVKMX(InterfaceManager *im, EmulatorConfigDevice *cd);
    emulator::Result load_config(SystemData *sd) override;
    void reset(bool cold) override;
    void clock(unsigned int counter) override;

    unsigned int get_value(unsigned int address) override;
    unsigned get_direct(unsigned address) override;
    void set_value(unsigned int address, unsigned int value, bool force=false) override;
    unsigned int get_value_word(unsigned int address) override;
    void set_value_word(unsigned int address, unsigned int value, bool force=false) override;

    bool get_busy() override;
    unsigned int get_selected_drive() override;

    std::vector<DeviceFieldInfo> get_device_fields() override;
    bool get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out) override;
    void save_state(StateWriter &w) override;
    emulator::Result load_state(const StateReader &r) override;
    void state_restored() override;
};

ComputerDevice * create_dvk_mx(InterfaceManager *im, EmulatorConfigDevice *cd);
