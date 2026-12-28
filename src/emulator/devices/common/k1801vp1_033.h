// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: К1801ВП1-033 as a byte parallel interface, printer output (LP11)

#pragma once

#include "emulator/core.h"
#include "emulator/devices/common/virq_line.h"

// КР1801ВП1-033 byte parallel interface controller (BPIC,
// github.com/1801BM1/k1801, 033/doc/bpic.md) with the КР1801ВП1-034 data
// register. RC2-RC0 select mode and addresses. Only RC = 000 is modelled,
// a DEC LP11-style printer output at 177514/177516 with vector 200.
//
//   +0 РСП holds ERR (input 15), TR (transfer
//   request 7), IET (writable interrupt enable 6)
//   and DONE (input 5). +2 РИ writes a printer byte.
//
// Writing РИ latches the byte (nOUT on ВП1-034) and strobes the printer
// (nSC-A, ~strobe = 1). Taking the byte drops request (nAC-A, ~request
// = 0) and releases the strobe. TR requires a request with no strobe,
// implemented on МС1201.04 by external gates D18.4 and D38 on REQ
// and TR. With IET set, TR generates a one-shot interrupt as on DL11.
//
// МС1201.04 leaves ERR and DONE off the printer cable (ERR grounded).
// Both read zero. Input modes RC = 001, 010 and 011 are unimplemented.
class K1801VP1_033: public AddressableDevice
{
private:
    Interface i_virq;
    Interface i_vector;
    Interface i_virq_in;
    Interface i_vector_in;
    VirqLine m_irq;
    Interface i_iako;
    Interface i_init;
    // Printer connection
    Interface i_data;                   // ВП1-034 latch
    // nSC-A, high for strobe. The printer must be the only
    // listener. It drops request inside change(), causing a nested
    // change(0). A second listener would receive a stale high.
    Interface i_strobe;
    Interface i_request;                // nAC-A, high when the printer requests a byte

    unsigned int m_csr = 0;             // only IET here
    unsigned int m_data = 0;
    bool m_strobe = false;
    bool m_tr = false;                  // previous TR for edge detection
    bool m_pending = false;
    unsigned int m_vector = 0200;

    bool request() const;
    void set_strobe(bool on);
    void update_tr();
    void update_irq();
    void init_registers();

public:
    K1801VP1_033(InterfaceManager *im, EmulatorConfigDevice *cd);

    emulator::Result load_config(SystemData *sd) override;
    void reset(bool cold) override;
    void interface_callback(unsigned int callback_id, unsigned int new_value, unsigned int old_value) override;

    unsigned int get_value(unsigned int address) override;
    void set_value(unsigned int address, unsigned int value, bool force=false) override;
    unsigned int get_value_word(unsigned int address) override;
    unsigned get_direct(unsigned address) override;
    void set_value_word(unsigned int address, unsigned int value, bool force=false) override;

    std::vector<DeviceFieldInfo> get_device_fields() override;
    bool get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out) override;
    void save_state(StateWriter &w) override;
    emulator::Result load_state(const StateReader &r) override;
};

ComputerDevice * create_k1801vp1_033(InterfaceManager *im, EmulatorConfigDevice *cd);
