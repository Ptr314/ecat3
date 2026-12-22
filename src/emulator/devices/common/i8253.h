// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: Intel 8253 (КР580ВИ53) programmable timer

#pragma once

#include "emulator/core.h"

class I8253:public AddressableDevice
{
private:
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
    // No completed divisor write since reset. GATE still gets sampled,
    // but there is no trigger, count, reload or strobe to process.
    bool unloaded = true;
    // Stable periodic channels can cross OUT edges without reclassification.
    bool periodic_ready = false;
    void invalidate_interval() { linear_ticks = 0; periodic_ready = false; }
    bool stable_periodic() const;
    unsigned square_edge(unsigned ch, unsigned n) const {
        const unsigned ticks = (n + ((next_output >> ch) & 1)) / 2;
        return ticks ? ticks : 1;
    }
    void advance_square(unsigned ch, unsigned n, unsigned ticks, bool bcd) {
        // Odd N: first decrement by one on high, three on low, then by two.
        unsigned dec = ticks*2;
        if (n & 1) dec = (next_output & (1u << ch)) ? dec - 1 : dec + 1;
        if (dec >= n) {
            Reload(ch);
            next_output ^= 1u << ch;
        } else if (bcd) store_count(ch, n - dec);
        else store_binary(ch, n - dec);
    }
    unsigned binary_count(unsigned ch) const {
        return Counters[2*ch] | (Counters[2*ch+1] << 8);
    }
    void store_binary(unsigned ch, unsigned value) {
        Counters[2*ch] = uint8_t(value);
        Counters[2*ch+1] = uint8_t(value >> 8);
    }
    void advance_linear(unsigned ticks) {
        linear_ticks -= ticks;
        for (unsigned ch = 0; ch < 3; ++ch)
            store_binary(ch, binary_count(ch) - decrement[ch]*ticks);
    }
    unsigned decrement[3] = {};
    void advance_channel(unsigned ch, unsigned ticks);
    void init();
    void Reload(unsigned int A);
    void interface_callback(unsigned int callback_id, unsigned int new_value, unsigned int old_value) override;

public:
    // Shared clock source. Advance all counters before exposing any OUT.
    unsigned attach_clock(CPU *source, unsigned period);
    // A GATE change since the last rise still needs the normal clock path.
    bool shared_idle() const { return unloaded && !pending_samples(); }
    void sample_gates();
    void shared_sample() {
        if (unloaded) gate_sample = i_gate.value & 7;
        else if (!linear_ticks && !periodic_ready) sample_gates();
    }
    unsigned shared_limit(unsigned limit) {
        // A GATE change after the rise still delimits the first fall.
        if (unloaded) return pending_samples() ? 1 : limit;
        if (linear_ticks) return limit <= linear_ticks ? limit : linear_ticks + 1;
        if (!periodic_ready) {
            periodic_ready = stable_periodic();
            if (!periodic_ready) return ticks_to_edge(limit);
        }
        // CE=0 denotes 65536. Mode 2 reloads at CE=1, mode 3 at
        // the end of the current half-period (which may be odd).
        for (unsigned ch = 0; ch < 3 && limit > 1; ++ch) {
            if (!Counting[ch]) continue;
            const unsigned n = binary_count(ch);
            const unsigned edge = Modes[ch] == 3 ? square_edge(ch, n ? n : 65536) :
                                  n == 1 ? 1 : uint16_t(n - 1);
            if (edge < limit) limit = edge;
        }
        return limit;
    }
    void shared_advance(unsigned ticks) {
        if (unloaded) return;
        if (ticks <= linear_ticks) return advance_linear(ticks);
        if (!periodic_ready) return advance(ticks);
        // shared_limit never crosses an OUT transition or reload.
        for (unsigned ch = 0; ch < 3; ++ch) {
            if (!Counting[ch]) continue;
            const unsigned n = binary_count(ch);
            if (Modes[ch] == 3) {
                advance_square(ch, n ? n : 65536, ticks, false);
            } else if (n == 1) {
                Reload(ch);
                next_output |= 1u << ch;
            } else {
                const uint16_t next = uint16_t(n - ticks);
                store_binary(ch, next);
                if (next == 1) next_output &= ~(1u << ch);
            }
        }
    }
    void shared_publish() {
        if (next_output != (i_output.value & 7)) publish();
    }
    unsigned ticks_to_edge(unsigned limit);
    void advance(unsigned ticks);
    void publish();

    I8253(InterfaceManager *im, EmulatorConfigDevice *cd);

    emulator::Result load_config(SystemData *sd) override;
    void reset(bool cold) override;
    unsigned int get_value(unsigned int address) override;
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
