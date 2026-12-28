// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: DEC RX11 floppy controller (ДВК DX, ГМД-70)

#pragma once

#include "emulator/core.h"
#include "emulator/devices/common/fdd.h"
#include "emulator/devices/common/virq_line.h"

#define DVK_DX_DRIVES       2
#define DVK_DX_SECTOR_SIZE  128
#define DVK_DX_SECTORS      26
#define DVK_DX_TRACKS       77

// RX11 eight-inch floppy controller (ДВК DX, ГМД-7012). Two
// registers and an internal sector buffer accessed bytewise via RXDB.
//
//   177170  RXCS  Bit 0 go, 1-3 function, 4 unit, 5 done,
//                 6 interrupt enable, 7 TR (byte requested or available),
//                 14 initialize (write), 15 error.
//   177172  RXDB  Buffer byte or sector and track numbers. On completion
//                 returns RXES (bit 2 initialization complete, 7 drive ready)
//                 or an error code.
//
// Functions 0/1 fill/empty the buffer (128 bytes via RXDB on TR).
// Functions 2/3 write/read a sector (supply sector 1-26 then
// track 0-76 via RXDB on TR). 5 reads RXES, 6 writes deleted
// data, 7 reads error. Completion sets done and can interrupt
// through vector 264. Reset reads drive 0 track 1 sector 1.
//
// The drive keeps full IBM 3740 FM tracks (fdd mode fm_ibm).
// Locate sectors by header. Function 6 writes F8, reported
// by RXES DD on read. SIMH images hold 77 tracks of 26
// contiguous 128-byte sectors (256256 bytes). Build tracks
// on load and extract sectors on save, losing deleted marks.
// .mfm preserves raw tracks. Configure fdd with sides = _1,
// sectors = _26, sector_size = _128.
class DVKDX: public FDC
{
private:
    Interface i_virq;
    Interface i_vector;
    Interface i_virq_in;
    Interface i_vector_in;
    VirqLine m_irq;
    Interface i_iako;
    Interface i_init;
    Interface i_select;
    Interface i_motor_on;       // active low during disk transfer

    FDD * m_drives[DVK_DX_DRIVES] = {};
    unsigned int m_drives_count = 0;

    enum Phase { PH_IDLE = 0, PH_FILL, PH_EMPTY, PH_SECTOR, PH_TRACK, PH_BUSY };

    unsigned int m_phase = PH_IDLE;
    unsigned int m_func = 0;
    unsigned int m_unit = 0;
    bool m_done = true;
    bool m_ie = false;
    bool m_tr = false;
    bool m_err = false;
    bool m_pending = false;
    unsigned int m_db = 0;          // RXDB readback
    unsigned int m_rxes = 0;
    unsigned int m_error_code = 0;
    unsigned int m_sector = 1;
    unsigned int m_track = 0;
    unsigned int m_pos = 0;
    uint8_t m_buffer[DVK_DX_SECTOR_SIZE] = {};
    unsigned int m_vector = 0264;

    uint64_t m_op_ticks = 1;        // disk operation duration
    uint64_t m_left = 0;

    unsigned int m_reads = 0;
    unsigned int m_writes = 0;

    void update_irq();
    void finish(bool error, unsigned int code);
    void execute();
    void init_controller();
    FDD * track_drive(FDD * f);
    bool read_sector(FDD * drive, unsigned int track, unsigned int sector, bool &deleted);
    unsigned int status() const;

public:
    DVKDX(InterfaceManager *im, EmulatorConfigDevice *cd);
    emulator::Result load_config(SystemData *sd) override;
    void reset(bool cold) override;
    void clock(unsigned int counter) override;
    void interface_callback(unsigned int callback_id, unsigned int new_value, unsigned int old_value) override;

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
};

ComputerDevice * create_dvk_dx(InterfaceManager *im, EmulatorConfigDevice *cd);
