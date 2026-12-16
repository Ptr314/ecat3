// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: Intel 8251 (КР580ВВ51) programmable communication interface (USART)

#pragma once

#include "emulator/core.h"

class I8251:public AddressableDevice
{
private:
    bool m_low_byte = false;
    bool buffered_tx = false;
    bool shifting = false;
    uint8_t tx_shift = 0;
    bool clear_to_send() const { return !i_cts.linked || !(i_cts.value & 1); }
    void shift_clock();
    Interface i_address;
    Interface i_data;
    Interface i_txrdy;          // Transmitter ready output
    Interface i_rxrdy;          // Receiver ready output
    Interface i_txe;            // Transmitter empty output
    Interface i_dtr;            // Data Terminal Ready output
    Interface i_rts;            // Request To Send output
    Interface i_dsr;            // Data Set Ready input
    Interface i_cts;            // Clear To Send input
    Interface i_syndet;         // Sync detect
    Interface i_txd;            // Transmitted data output (byte-wide for emulation)
    Interface i_rxd;            // Received data input (byte-wide for emulation)
    Interface i_txc;            // Transmitter clock input
    Interface i_rxc;            // Receiver clock input
    Interface i_c;              // External clock input (alternative to clock() method)

    // Mode word fields
    uint8_t mode_word;
    bool    sync_mode;          // true=synchronous, false=asynchronous
    uint8_t baud_factor;        // Async: 1, 16, 64
    uint8_t char_length;        // 5, 6, 7, 8
    bool    parity_enable;
    bool    even_parity;
    uint8_t stop_bits;          // Async: 1, 1.5, 2 (stored as 1, 2, 3)
    uint8_t sync_chars[2];      // Sync mode: sync characters
    bool    single_sync;        // true=1 sync char, false=2

    // Command word fields
    uint8_t command_word;
    bool    tx_enable;
    bool    rx_enable;
    bool    send_break;
    bool    hunt_mode;
    bool    sync_second_seen = false;   // Пришел первый символ двойной синхронизации

    // Счетчики для отладки обмена. Приемник в синхронном режиме отдает не все,
    // что слышит: до синхросимвола он выбрасывает, и по одному лишь регистру
    // состояния не видно, идет ли прием вообще. Поле traffic это показывает,
    // не останавливая машину, - точками останова такое не поймать, запись в
    // 33 байта проходит за сотню миллисекунд
    unsigned int m_rx_count = 0;        // Байт отдано процессору
    unsigned int m_tx_count = 0;        // Байт передано
    unsigned int m_hunt_count = 0;      // Входов в режим охоты
    unsigned int m_sync_count = 0;      // Пойманных синхросимволов
    unsigned int m_hunt_dropped = 0;    // Байт выброшено в охоте
    unsigned int m_overruns = 0;        // Потерь по переполнению приемника

    // Control port state machine
    enum ControlState {
        STATE_MODE,             // Expecting mode word (after reset)
        STATE_SYNC_CHAR,        // Expecting sync character(s)
        STATE_COMMAND           // Expecting command word (normal operation)
    };
    ControlState control_state;
    uint8_t sync_chars_remaining; // Sync chars still to load

    // Status
    uint8_t status;

    // Data buffers
    uint8_t tx_buffer;
    uint8_t rx_buffer;
    bool    tx_buffer_full;
    bool    rx_buffer_full;

    // Baud rate clock dividers
    unsigned int tx_clock_count;
    unsigned int rx_clock_count;
    unsigned int tx_clock_divider;
    unsigned int rx_clock_divider;

    bool ext_clock;             // true if txc or c is connected, or once an edge arrives on c

    void init();
    void do_clock(unsigned int counter);
    void update_status();
    void update_command(uint8_t value);
    void parse_mode_word(uint8_t value);
    //Тактов передатчика на символ - см. set_char_clocks()
    void set_char_clocks();
    void interface_callback(unsigned int callback_id, unsigned int new_value, unsigned int old_value) override;

public:
    I8251(InterfaceManager *im, EmulatorConfigDevice *cd);

    emulator::Result load_config(SystemData *sd) override;
    void reset(bool cold) override;
    unsigned int get_value(unsigned int address) override;
    bool byte_wide() const override { return m_low_byte; }
    unsigned get_value_word(unsigned a) override {
        return m_low_byte ? get_value(a) & 255 : AddressableDevice::get_value_word(a);
    }
    void set_value_word(unsigned a, unsigned v, bool force=false) override {
        if (m_low_byte) set_value(a, v & 255, force);
        else AddressableDevice::set_value_word(a, v, force);
    }
    unsigned get_direct(unsigned address) override;
    void set_value(unsigned int address, unsigned int value, bool force=false) override;
    void clock(unsigned int counter) override;

    std::vector<DeviceFieldInfo> get_device_fields() override;
    bool get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out) override;
    void save_state(StateWriter &w) override;
    emulator::Result load_state(const StateReader &r) override;
};

ComputerDevice * create_i8251(InterfaceManager *im, EmulatorConfigDevice *cd);