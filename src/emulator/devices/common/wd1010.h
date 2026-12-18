// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: WD1010-05 compatible MFM sequencer and buffer interface.

#pragma once

#include "emulator/core.h"

class HddUnit;

class WD1010 : public AddressableDevice
{
public:
    struct Bus {
        // The host selects the drive and grants transfers. Only the host
        // knows its buffer organization and when it needs another BDRQ.
        virtual bool hd_selected() const = 0;
        virtual unsigned hd_capacity() const = 0;
        // A zero-length query tests continuation after a completed sector.
        virtual bool hd_grant(unsigned transferred, unsigned bytes) const = 0;
        virtual bool hd_byte(bool to_buffer, uint8_t &data) = 0;
        virtual void hd_bdrq(bool level) = 0;
        virtual void hd_irq(bool level) = 0;
        virtual void unsupported_hd(const char *reason) = 0;
    };
    WD1010(InterfaceManager *im, EmulatorConfigDevice *cd);
    emulator::Result load_config(SystemData *sd) override;
    emulator::Result wiring_complete() override;
    bool attach_bus(Bus &owner) {
        if (bus) return false;
        bus = &owner;
        return true;
    }
    void reset(bool cold) override;
    void clock(unsigned clocks) override;
    bool byte_wide() const override { return true; }
    unsigned get_direct(unsigned a) override;
    unsigned get_value(unsigned a) override;
    void set_value(unsigned a, unsigned v, bool force = false) override;
    std::vector<DeviceFieldInfo> get_device_fields() override;
    bool get_field(const std::string &field, unsigned from, unsigned to, DeviceFieldValue &out) override;
    void save_state(StateWriter &w) override;
    emulator::Result load_state(const StateReader &r) override;
    void state_restored() override;
    void consumed() { if (phase == Idle || phase == Tail) drq = false; }

private:
    void select(unsigned value);
    bool read_state(const StateReader &r);
    enum Phase { Idle, Accept, Step, Settle, Missing, Address, Data, Tail, Index, EndFormat };
    enum Op { Restore=020, Read=040, Write=060, Scan=0100, Format=0120, Seek=0160 };
    enum Error { NoMark=1, NoZero=2, Abort=4, NoID=020, DataCRC=0100, Bad=0200 };
    // 8 MHz internal time base. Fifteenths of a tick express both 60 rps
    // and 5 Mbit/s exactly, even when an ID falls between clocks.
    enum { CLC=15, Turn=2000000, ByteTime=192, TrackBytes=9216 };
    Bus *bus = nullptr;
    HddUnit *disk = nullptr;
    unsigned generation = 0;
    bool stale = false;
    unsigned phase = Idle, delay = 0, angle = 0, cylinder = 0, rate = 0;
    unsigned precomp = 0, count = 0, id = 0, target = 0, select_reg = 0;
    unsigned command = 0, error = 0, pending_error = 0;
    bool drq = false, fault = false;
    unsigned slot = 0, index = 0, left = 0, used = 0;
    uint8_t data[1024] = {};
    unsigned read_bytes = 0, write_bytes = 0, reads = 0, writes = 0;
    unsigned formats = 0, scans = 0, ignored = 0, requests = 0;
    unsigned op() const { return command & 0360; }
    unsigned goal() const { return op() == Restore ? 0 : target; }
    unsigned size() const;
    unsigned length() const { return op() == Format ? 512 : size(); }
    bool ready() const;
    bool geometry(unsigned &heads, unsigned &cylinders);
    uint64_t track(unsigned heads) const { return uint64_t(target)*heads + (select_reg & 7); }
    bool sector(bool store);
    bool format();
    void schedule(unsigned event, unsigned ticks) { phase = event; delay = ticks; }
    void finish(unsigned reason = 0, bool write_fault = false);
    void pulse();
    void search();
    void start_data();
    void byte();
    void complete();
    void event();
};

ComputerDevice *create_wd1010(InterfaceManager *im, EmulatorConfigDevice *cd);
