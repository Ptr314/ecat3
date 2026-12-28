// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: DEC DL11 serial line unit, going out through a host serial port

#pragma once

#include <vector>

#include "emulator/core.h"
#include "emulator/devices/common/serial_line.h"
#include "emulator/devices/common/byte_tap.h"
#include "emulator/devices/common/virq_line.h"

// A serial line of the PDP-11 kind: four registers, a receiver and a
// transmitter, each with its ready flag, interrupt enable and vector.
// The УК-НЦ С2 interface uses 176570-176576 and vectors 370 and 374.
//
//   +0  RCSR  Bit 7 received, 6 interrupt enable, 12 overrun.
//             Only bit 6 is normally writable.
//   +2  RBUF  Received byte. Reading clears RCSR bits 7 and 12.
//   +4  XCSR  Bit 7 transmitter ready, 6 interrupt enable,
//             2 loopback to receiver, 0 break.
//   +6  XBUF  Writing queues a byte and clears XCSR bit 7.
//
// Each byte takes ten bit periods (8N1) at baud. Connect
// a host serial port via the port parameter or connect command.
// A script can act as the remote end with send and sendfile.
// Alternatively connect ~txd/~rxd to another emulated
// device such as the КСМ terminal's 8251 for byte transfers.
//
// The УК-НЦ network adapter (СА, 176560-176566, vectors
// 360 and 364) also exposes station in bits 8-11
// and 13-14 of every register, skipping overrun
// bit 12. RCSR bit 2 is writable too (rcsr_mask).
//
// Request once when ready rises with interrupts enabled
// or interrupts become enabled while ready. Clear on CPU
// acknowledgement (~iako) or loss of the condition.
// Otherwise an idle transmitter would interrupt indefinitely.
class DL11: public AddressableDevice, public ByteTap
{
private:
    Interface i_virq;
    Interface i_vector;
    Interface i_virq_in;
    Interface i_vector_in;
    VirqLine m_irq;
    Interface i_iako;
    Interface i_init;                   // Bus INIT (RESET instruction)
    // Link to another emulated device (КСМ terminal). As with
    // i8251 a complete byte arrives at the end of its character
    // time. Accept immediately or signal overrun if busy.
    Interface i_txd;
    Interface i_rxd;
    // ВП1-065 handshake between channels on one board
    // (КЦГД D9/D10 with pins 29 and 31 crossed). Each
    // receiver enables the opposite transmitter. The next
    // character waits until software consumes the previous
    // one, preventing loss even if software remains busy.
    Interface i_rx_free;
    Interface i_cts;

    unsigned int m_rcsr = 0;
    unsigned int m_rbuf = 0;
    unsigned int m_xcsr = 0200;         // transmitter ready even before first reset
    unsigned int m_xbuf = 0;

    unsigned int m_rcsr_mask = 0100;    // writable RCSR bits
    unsigned int m_xbuf_read = 0;       // XBUF readback
    bool m_plug = false;                // loopback plug connects output to input
    int m_station = -1;                 // СА station number, -1 if absent
    unsigned int m_station_bits = 0;    // station in register bit positions

    unsigned int m_rx_vector = 060;
    unsigned int m_tx_vector = 064;
    bool m_rx_pending = false;
    bool m_tx_pending = false;

    // Character duration in domain clocks and countdowns
    // to transmission completion and the next receive poll
    unsigned int m_baud = 9600;
    uint64_t m_char_ticks = 0;
    bool m_tx_busy = false;
    bool m_tx_hold = false;             // character waiting for ~cts
    int64_t m_tx_left = 0;
    int64_t m_rx_left = 0;

    SerialLine m_line;                  // host port and script input

    unsigned int m_sent = 0;
    unsigned int m_received = 0;
    unsigned int m_overruns = 0;

    void receive(uint8_t value);
    void update_rx_free();
    bool tx_blocked();
    void transmit_done();
    void set_rcsr(unsigned int value);
    void set_xcsr(unsigned int value);
    void update_irq();
    void set_station(int station);
    void init_registers();

public:
    DL11(InterfaceManager *im, EmulatorConfigDevice *cd);

    emulator::Result load_config(SystemData *sd) override;
    void reset(bool cold) override;
    void clock(unsigned int counter) override;
    void interface_callback(unsigned int callback_id, unsigned int new_value, unsigned int old_value) override;

    unsigned int get_value(unsigned int address) override;
    void set_value(unsigned int address, unsigned int value, bool force=false) override;
    unsigned int get_value_word(unsigned int address) override;
    unsigned get_direct(unsigned address) override;
    void set_value_word(unsigned int address, unsigned int value, bool force=false) override;

    ConfigFields get_config_fields() override;
    std::vector<DeviceFieldInfo> get_device_fields() override;
    bool get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out) override;
    void save_state(StateWriter &w) override;
    emulator::Result load_state(const StateReader &r) override;
    std::vector<DeviceCommandInfo> get_device_commands() override;
    emulator::Result send_command(const std::string &command, const std::string &parameters) override;
};

ComputerDevice * create_dl11(InterfaceManager *im, EmulatorConfigDevice *cd);
