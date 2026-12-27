// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: УК-НЦ IDE hard disk controller, header

#pragma once

#include <string>

#include "emulator/core.h"
#include "emulator/devices/common/hdd_image.h"

// The УК-НЦ IDE board plugs into a ROM cartridge slot on the peripheral
// processor (PPU). The lower half of the cartridge window (100000-107777)
// holds the board firmware. The upper half (110000-117777) maps the
// controller registers.
//
// Inverted address bits 1-3 select the register. This register map repeats
// every 16 bytes. Addresses are octal.
//
//   110000  status (read) / command (write)
//   110002  drive and head
//   110004  cylinder high byte
//   110006  cylinder low byte
//   110010  sector number
//   110012  sector count
//   110014  error
//   110016  data
//
// The board passes the inverted signals on the 1801 bus straight through,
// so the CPU reads the complement of each drive register. A raw dump made
// on a conventional IDE host holds the drive's bytes, inverted relative to
// the sector data the guest sees. Like UKNCBTL, load_image() detects this
// inversion from sector 0 on the УК-НЦ. The CPU sees the original bytes
// of a plain image and the complement of each byte of an inverted image.
//
// WD and ID store sectors per track in byte 0 of sector 0 and the head
// count in byte 1. As in UKNCBTL, the image size gives the cylinder count.
// HD uses words 4 and 5 for sectors per track and per cylinder. For .hdi
// files, load_image() uses the IDENTIFY geometry if the disk has no layout,
// or just its cylinder count if heads and sectors per track agree. This
// preserves the capacity of a trimmed image.
//
// Each disk supplies its own driver, so the same board can use either
// addressing mode. At the drive, bit 6 of register 110002 selects CHS
// (cylinder/head/sector) when clear and 28-bit LBA when set. CHS sectors
// start at 1. In LBA mode, 110010 holds bits 0-7, 110006 holds bits 8-15,
// 110004 holds bits 16-23 and the low nibble of 110002 holds bits 24-27.
class UKNCHDD: public AddressableDevice, public HddImageOwner
{
private:
    // HddImage handles opening the file, write protection, in-memory writes
    // and snapshot copies for all hard disk controllers.
    HddImage m_image;
    bool m_inverted = false;        // Sector bits inverted relative to guest data

    // On the БК, the СМК-512 maps the АльтПро IDE registers at 177740-177757
    // (board = bk). The high bytes of 177740 and 177742 report the drive
    // address and alternate status respectively. A byte write to the control
    // register at 177743 resets the drive if the CPU writes bit 2 low.
    // Use the geometry from the partition table in block 7, then the .hdi
    // header if available, then the default of 16 heads and 63 sectors per track.
    bool m_bk = false;
    bool altpro_geometry(uint64_t size, unsigned int &cylinders,
                         unsigned int &heads, unsigned int &sectors, uint64_t base);
    unsigned int drive_address() const;
    // In .hdi files a 512-byte IDENTIFY block precedes sector 0. Cache it
    // at load time to preserve the model and serial number in the reply.
    // Adjust the geometry to match CHS addressing. For headerless images,
    // build the reply from the geometry. Snapshots include the entire image,
    // so load_image() reads the header again on restore.
    uint64_t m_data_offset = 0;
    bool m_has_passport = false;
    uint8_t m_passport[512];
    void fit_passport_geometry();

    unsigned int m_cylinders = 0;
    unsigned int m_heads = 0;
    unsigned int m_sectors = 0;

    // Store register values as the drive sees them. The bus accessors
    // handle inversion.
    unsigned int m_status = 0;
    unsigned int m_error = 0;
    unsigned int m_command = 0;
    unsigned int m_sectorcount = 0;
    unsigned int m_cursector = 0;
    unsigned int m_curcylinder = 0;
    unsigned int m_curhead = 0;
    unsigned int m_curheadreg = 0;

    uint8_t m_buffer[512];
    unsigned int m_bufferoffset = 0;

    // The board ROM polls the busy bit until it clears. Schedule completion
    // of resets and sector transfers to model the drive's response time.
    unsigned int m_event = 0;
    uint64_t m_timeout = 0;         // Microseconds until the event
    uint64_t m_acc = 0;             // Unconsumed clock domain ticks scaled by 1000000

    unsigned int m_sector_us = 0;   // Sector transfer time in microseconds
    unsigned int m_seek_us = 0;     // Seek time in microseconds

    unsigned int m_sectors_read = 0;
    unsigned int m_sectors_written = 0;

    unsigned int read_port(unsigned int reg, bool peek = false);
    void set_port(unsigned int reg, unsigned int value);
    void handle_command(unsigned int command);
    void identify_drive();
    void build_passport();
    bool lba_mode() const;
    uint64_t sector_offset() const;
    bool read_sector();
    bool write_sector();
    void read_sector_done();
    void write_sector_done();
    void next_sector();
    void continue_read();
    void continue_write();
    void schedule(unsigned int event, unsigned int us);
    void invert_buffer();

public:
    std::string files;
    HddImage & hdd_image() override { return m_image; }
    const std::string & hdd_files() const override { return files; }

    UKNCHDD(InterfaceManager *im, EmulatorConfigDevice *cd);
    ~UKNCHDD();

    emulator::Result load_config(SystemData *sd) override;
    emulator::Result load_image(const std::string &file_name);
    void unload();
    bool is_attached() const { return m_image.attached(); }
    bool is_protected() const { return m_image.is_protected(); }
    const std::string & image_name() const { return m_image.file_name(); }

    void reset(bool cold) override;
    void clock(unsigned int counter) override;

    unsigned int get_value(unsigned int address) override;
    void set_value(unsigned int address, unsigned int value, bool force=false) override;
    unsigned int get_value_word(unsigned int address) override;
    unsigned get_direct(unsigned address) override;
    void set_value_word(unsigned int address, unsigned int value, bool force=false) override;

    ConfigFields get_config_fields() override;
    std::vector<DeviceFieldInfo> get_device_fields() override;
    std::vector<DeviceCommandInfo> get_device_commands() override;
    bool get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out) override;
    void save_state(StateWriter &w) override;
    emulator::Result load_state(const StateReader &r) override;
    // The drive saves the live image, including any sectors written only
    // in memory. Omit the original image path from the snapshot configuration.
    bool state_owns_file(const std::string &parameter) const override
        { return parameter == "image"; }
    emulator::Result send_command(const std::string &command, const std::string &parameters) override;
};

ComputerDevice * create_uknc_hdd(InterfaceManager *im, EmulatorConfigDevice *cd);
