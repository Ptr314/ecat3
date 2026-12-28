// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: A block device on an image file, for a controller that keeps several of them

#pragma once

#include <string>

#include "emulator/core.h"
#include "emulator/devices/common/hdd_image.h"

// Geometry-free drive of 512-byte blocks. A controller
// can use several (AZ supports up to 32 virtual disks).
// DW and УК-НЦ instead embed the image in the controller.
// The window and web page discover class hdd for drive
// buttons, insertion, ejection and write protection.
//
// Parameters
// image          optional image, slot may be empty
// files          file picker filter
// title          button label
// write_protect  block writes
// volatile       keep writes in memory to preserve the shipped file
class HddUnit: public ComputerDevice, public HddImageOwner
{
private:
    HddImage m_image;
    std::string m_files;
    unsigned int m_reads = 0;
    unsigned int m_writes = 0;
    bool m_volatile_config = false;     // configured volatile setting

    emulator::Result load_image(const std::string &file_name);

public:
    static const unsigned int BLOCK_SIZE = HddImage::SECTOR_SIZE;

    HddUnit(InterfaceManager *im, EmulatorConfigDevice *cd);
    emulator::Result load_config(SystemData *sd) override;

    HddImage & hdd_image() override { return m_image; }
    const std::string & hdd_files() const override { return m_files; }

    bool attached() const { return m_image.attached(); }
    // Writes fail if protected or read-only without an in-memory overlay.
    bool is_protected() const
        { return m_image.write_protect() || (m_image.is_protected() && !m_image.is_volatile()); }
    // Count a partial last block too.
    uint64_t blocks() const { return m_image.size() / BLOCK_SIZE; }
    bool read_block(uint64_t block, uint8_t * buffer);
    bool write_block(uint64_t block, const uint8_t * buffer);

    // Controller mount (AZ commands 004 and 014). Use a host file with
    // direct (writable) or in-memory writes, or supply file bytes with no
    // backing file and keep writes in memory. Display name in the window.
    bool attach_file(const std::string &host_path, bool writable);
    bool attach_data(const std::string &name, const std::vector<uint8_t> &data);
    unsigned int writes() const { return m_writes; }
    // Mount chooses its own volatile mode. Unmount,
    // eject and insert restore the configured setting.
    void detach();

    ConfigFields get_config_fields() override;
    // The drive owns its media. Snapshots
    // preserve guest writes and empty slots.
    bool state_owns_file(const std::string &parameter) const override
        { return parameter == "image"; }
    void save_state(StateWriter &w) override;
    emulator::Result load_state(const StateReader &r) override;

    std::vector<DeviceFieldInfo> get_device_fields() override;
    bool get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out) override;
    std::vector<DeviceCommandInfo> get_device_commands() override;
    emulator::Result send_command(const std::string &command, const std::string &parameters) override;
};

ComputerDevice * create_hdd_unit(InterfaceManager *im, EmulatorConfigDevice *cd);
