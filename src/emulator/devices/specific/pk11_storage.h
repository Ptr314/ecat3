// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: PK-11/16 D61 and the shared FD/HD buffer control lines.

#pragma once

#include "emulator/core.h"
#include "emulator/devices/common/upd765.h"
#include "emulator/devices/common/wd1010.h"

class PK11Storage : public AddressableDevice, private UPD765::Bus, private WD1010::Bus
{
public:
    PK11Storage(InterfaceManager *im, EmulatorConfigDevice *cd);
    emulator::Result load_config(SystemData *sd) override;
    bool reset_ready() const override;
    void reset(bool cold) override;
    bool byte_wide() const override { return true; }
    unsigned get_direct(unsigned a) override;
    unsigned get_direct_word(unsigned a) override { return get_direct(a); }
    unsigned get_value(unsigned a) override;
    unsigned get_value_word(unsigned a) override { return get_value(a); }
    void set_value(unsigned a, unsigned v, bool force = false) override;
    void set_value_word(unsigned a, unsigned v, bool force = false) override { set_value(a, v, force); }

    // Controller side. DB is sampled or driven during the acknowledged cycle.
    enum Ack { NoAck, Dack, TerminalCount };
    Ack fd_drq(bool level, uint8_t &db);
    void hd_bdrq(bool level) override;
    void hd_byte(bool to_sram, uint8_t &db) override;
    void fd_irq(bool level);
    void hd_irq(bool level) override;

    std::vector<DeviceFieldInfo> get_device_fields() override;
    bool get_field(const std::string &field, unsigned from, unsigned to, DeviceFieldValue &out) override;
    void save_state(StateWriter &w) override;
    emulator::Result load_state(const StateReader &r) override;

private:
    UPD765 *fdc = nullptr;
    WD1010 *hdc = nullptr;
    unsigned buffer_position() const override { return pos; }
    void unsupported_hd(const char *reason) override { note_unsupported(reason); }
    bool dma(bool to_memory, uint8_t &data, bool &end) override;
    void interrupt(bool level) override { fd_irq(level); }
    unsigned fd_unsupported = 0;
    void unsupported_fd(const char *reason) override { ++fd_unsupported; note_unsupported(reason); }
    Interface irq, select, side, motor;
    uint8_t ram[2048] = {};
    unsigned pos = 0, sdh = 0, cnt = 0;
    bool cpu_read = false, drq = false, bdrq = false;
    bool irq_fd = false, irq_hd = false;
    unsigned reads = 0, writes = 0, dacks = 0, tc = 0, bcs = 0;

    unsigned drive() const { return sdh & 010 ? 2 : (sdh >> 2) & 1; }
    void select_drive();
    void transfer(bool to_sram, uint8_t &db, bool hd);
};

// Convert pre-split snapshot sections before devices are constructed.
emulator::Result upgrade_pk11_storage(EmulatorConfig &config, std::string &state);

ComputerDevice *create_pk11_storage(InterfaceManager *im, EmulatorConfigDevice *cd);
