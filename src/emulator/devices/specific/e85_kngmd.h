// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: Электроника МС 0585 floppy interface for 8751 «Кочан» and КР1818ВГ93

#pragma once

#include "emulator/core.h"

class WD1793;

// i8051 firmware operates the controller. Model its host
// interface, transfer registers, 512-byte sector buffer with
// counter and bus latch (Alex_K, КОЧАН_ОЗУ_ПОРТЫ.TXT and ТО4).
//
// CPU side, no base offset. X00-X16 select eight read and eight
// write registers. X20 РЗЧ accesses the buffer, X22 РНА resets its
// pointer, X24 РСТ starts by granting the bus, X26 РЗ writes data.
//
// 8051 mapper ports at base 1000 decode only the low MOVX
// byte. Ports 00-0E access the same registers with bank
// selected by P1.3, 10 buffer, 12 pointer reset, 14 return
// bus to CPU, 16 buffer write, 18-1E ВГ93 registers.
//
// 8051 pins P1.0 side (1 lower), P1.1-2 inverted drive, P1.3 register
// bank, P1.4 INTB and P1.5 INTA (active low). P2.0 motor, P2.1 inhibit
// select, P2.4 INTRQ, P2.5 DRQ, P2.6 controller owns bus, P2.7 ready.
class E85Kngmd: public AddressableDevice
{
private:
    Interface i_p1;
    Interface i_p2;
    Interface i_pins;           // to processor P2 input
    Interface i_drq;
    Interface i_intrq;
    Interface i_init;
    Interface i_reset;          // initialize via CPU RST and ВГ93 MR
    Interface i_select;
    Interface i_side;
    Interface i_motor;
    Interface i_irqa;           // operation complete
    Interface i_irqb;           // drive status changed

    WD1793 * m_fdc = nullptr;

    uint8_t m_write[8] = {};    // CPU write registers
    uint8_t m_read[8] = {};     // CPU read registers
    uint8_t m_buffer[512];
    unsigned int m_pointer = 0;
    bool m_busy = false;        // controller owns bus
    unsigned int m_ready_wait = 0;

    unsigned int m_commands = 0;

    void update_pins();
    void update_outputs();
    unsigned int mcu_read(unsigned int address, bool peek);
    void mcu_write(unsigned int address, unsigned int value);
    unsigned int host_read(unsigned int address, bool peek);
    void host_write(unsigned int address, unsigned int value);
    void start();
    void board_init();

public:
    E85Kngmd(InterfaceManager *im, EmulatorConfigDevice *cd);

    emulator::Result load_config(SystemData *sd) override;
    void reset(bool cold) override;
    void clock(unsigned int counter) override;
    void interface_callback(unsigned int callback_id, unsigned int new_value, unsigned int old_value) override;

    unsigned int get_value(unsigned int address) override;
    unsigned get_direct(unsigned address) override;
    void set_value(unsigned int address, unsigned int value, bool force=false) override;
    unsigned int get_value_word(unsigned int address) override;
    void set_value_word(unsigned int address, unsigned int value, bool force=false) override;

    std::vector<DeviceFieldInfo> get_device_fields() override;
    bool get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out) override;
    void save_state(StateWriter &w) override;
    emulator::Result load_state(const StateReader &r) override;
};

ComputerDevice * create_e85_kngmd(InterfaceManager *im, EmulatorConfigDevice *cd);
