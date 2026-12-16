// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: NEC µPD765A command, positioning and data sequencer.

#pragma once

#include "emulator/core.h"

class FDD;

// Embedded controller. The board owns the DMA handshake, the motor and
// the drive multiplexer. FDD owns all persistent tracks and clock marks.
class UPD765
{
public:
    struct Bus {
        virtual bool dma(bool to_memory, uint8_t &data, bool &tc) = 0;
        virtual void interrupt(bool level) = 0;
        virtual void unsupported_fd(const char *reason) = 0;
    };
    explicit UPD765(Bus &bus) : bus(bus) {}
    void connect(FDD *a, FDD *b, unsigned clocks_per_us, unsigned motor_ms);
    void power_on();
    void select(unsigned drive, unsigned head, bool run, bool slow);
    void reset(bool asserted);
    void clock(unsigned clocks);
    unsigned status() const;
    uint8_t peek() const;
    uint8_t read();
    void write(uint8_t data);
    void fields(std::vector<DeviceFieldInfo> &list) const;
    bool field(const std::string &name, DeviceFieldValue &out) const;
    void save(StateWriter &w) const;
    bool load(const StateReader &r);
    void restored();

private:
    enum Phase { Idle, Command, Execute, Result };
    enum Event { None, Accept, HeadLoad, Search, Missing, Address, Byte, Tail, EndFormat };
    enum CommandCode { Track=2, Specify, Sense, Write, Read, Recal, SIS, WriteDel,
                       ReadID, ReadDel=12, Format, Seek=15, Equal=17, Low=25, High=29 };
    struct Drive {
        unsigned cylinder = 0, angle = 0, spin = 0, unload = 0;
        unsigned step = 0, period = 0, target = 0, unit = 0;
        bool ready = false;
    };
    Bus &bus;
    FDD *disk[2] = {};
    Drive d[2];
    unsigned us = 8, spinup = 2400000, turn = 1600000;
    unsigned selected = 0, side = 0;
    bool running = false, slow_rate = false, held = false;

    unsigned phase = Idle, event = None, delay = 0;
    uint8_t cmd[9] = {}, res[7] = {}, id[4] = {};
    unsigned received = 0, left = 0, next = 0;
    uint8_t timing = 0, mode = 0;
    uint8_t sis[16] = {}; // ST0,PCN pairs
    unsigned queued = 0;
    bool data_irq = false, fifo = false, terminal = false;
    unsigned active = 0, head = 0, generation = 0, byte_time = 0;
    unsigned offset = 0, length = 0, size = 0, index = 0, sectors = 0;
    uint8_t bytes[4096] = {};
    unsigned comparison = 0;
    unsigned bytes_in = 0, bytes_out = 0, sectors_in = 0, sectors_out = 0;
    unsigned op() const { return cmd[0] & 31; }
    bool writing() const { return op() == Write || op() == WriteDel; }
    bool scanning() const { return op() == Equal || op() == Low || op() == High; }
    bool output() const { return op() == Read || op() == ReadDel || op() == Track; }
    unsigned ms() const { return us * (slow_rate ? 2000 : 1000); }
    unsigned busy() const;
    unsigned command_size() const;
    void schedule(Event what, unsigned ticks);
    void signal();
    void enqueue(unsigned st, unsigned pcn);
    void ready(unsigned i);
    void seek(unsigned i);
    void accept();
    void result(unsigned count, bool irq = false);
    void finish(unsigned st1 = 0, unsigned st2 = 0, bool nr = false);
    void search();
    void found();
    void request();
    void transfer(uint8_t value, bool tc);
    void complete(bool tc);
    void advance(bool stop);
    bool format();
    bool commit();
    void tick();
};
