// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: Intel 8253 (КР580ВИ53) programmable timer

#pragma once

#include "emulator/core.h"

class I8253:public AddressableDevice
{
private:
    bool m_low_byte = false;
    Interface i_address;
    Interface i_data;
    Interface i_output;
    Interface i_gate;
    Interface i_clk;

    uint8_t Modes[3];           //Режим работы счетчиков
    uint8_t IsBCD[3];           //Тип загруженных данных
    uint8_t Orders[3];          //Порядок загрузки данных
    uint8_t Indexes[3];         //Next byte for a read
    uint8_t Loaded[3];          //Загружены ли счетчики
    uint8_t Counting[3];        //0 stopped, 1 active, 2 wrapping after terminal count
    uint8_t StartData[6];       //Начальные данные
    uint8_t LowByte[3];         //Младший байт счета, ждущий старшего (порядок 3)
    uint8_t Counters[6];        //Текущие значения счетчиков
    uint8_t ReadData[6];        //Данные для считывания
    uint8_t Latched[3];         //Счетчик зафиксирован командой и еще не прочитан
    uint8_t Gates[3];           //Состояния входов GATE
    uint8_t NeedRestart[3];     //Старт счетчиков по следующему тактовому импульсу

    // Per-channel clock scaling (relative to device clock)
    unsigned int ch_clock_multiplier[3];
    unsigned int ch_clock_divider[3];
    unsigned int ch_clock_stored[3];
    bool per_channel_clock;
    // CLK rises latch GATE. The pin can change again before CE advances.
    unsigned gate_sample = 7, trigger_pending = 0;
    unsigned external_clocks() const { return i_clk.connected_bits() & 7; }
    unsigned pending_samples() const { return trigger_pending | (gate_sample ^ (i_gate.value & 7)); }
    bool enabled(unsigned ch) const { return (gate_sample & (1u << ch)) != 0; }
    void sample_gate(unsigned ch);
    unsigned next_output = 7;
    unsigned next_event(unsigned ch) const;
    uint8_t write_high[3] = {};
    uint8_t strobe[3] = {};
    uint32_t rises[3] = {};
    unsigned count_value(unsigned ch) const;
    void store_count(unsigned ch, unsigned n);
    void drive(unsigned ch, bool high);
    void sample_device_clock();
    void clock_channels(uint64_t units, unsigned scale);
    // Derived interval strictly before the next OUT, reload or strobe.
    unsigned linear_ticks = 0;
    unsigned decrement[3] = {};
    void advance_channel(unsigned ch, unsigned ticks);
    void init();
    void Reload(unsigned int A);
    void interface_callback(unsigned int callback_id, unsigned int new_value, unsigned int old_value) override;

public:
    // Shared clock source. Advance all counters before exposing any OUT.
    unsigned attach_clock(CPU *source, unsigned period);
    void sample_gates();
    unsigned ticks_to_edge(unsigned limit);
    void advance(unsigned ticks);
    void publish();

    I8253(InterfaceManager *im, EmulatorConfigDevice *cd);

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
    void system_clock(unsigned counter) override;
    void clock(unsigned int counter) override;
    void state_restored() override;

    std::vector<DeviceFieldInfo> get_device_fields() override;
    bool get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out) override;
    void save_state(StateWriter &w) override;
    emulator::Result load_state(const StateReader &r) override;
};

ComputerDevice * create_i8253(InterfaceManager *im, EmulatorConfigDevice *cd);
ComputerDevice *create_i8253_clock(InterfaceManager *im, EmulatorConfigDevice *cd);
