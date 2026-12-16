// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: Intel 8253 (КР580ВИ53) programmable timer

#include <cstring>
#include <algorithm>

#include "i8253.h"
#include "emulator/utils.h"

I8253::I8253(InterfaceManager *im, EmulatorConfigDevice *cd):
      AddressableDevice(im, cd)
    , i_address(this, im, 2, "address", MODE_R)
    , i_data(this, im, 8, "data", MODE_R)
    , i_output(this, im, 3, "output", MODE_W)
    , i_gate(this, im, 3, "gate", MODE_R, 1)
    , i_clk(this, im, 3, "clk", MODE_R, 2)
    , per_channel_clock(false)
    , ext_clock_mask(0)
{
    m_clocked = true;   //clock() is overridden here
    for (int i = 0; i < 3; i++) {
        ch_clock_multiplier[i] = 1;
        ch_clock_divider[i] = 1;
        ch_clock_stored[i] = 0;
    }
    init();
    memset(&Gates, 1, sizeof(Gates)); //Allow counting just if gates are not connected
}

emulator::Result I8253::load_config(SystemData *sd)
{
    m_low_byte = read_confg_value(cd, "low_byte", false, false);
    emulator::Result res = AddressableDevice::load_config(sd);
    if (!res) return res;

    const std::string param_names[3] = {"clock0", "clock1", "clock2"};
    for (int ch = 0; ch < 3; ch++) {
        std::string s = cd->get_parameter(param_names[ch], false).value;
        if (!s.empty()) {
            size_t pos = s.find('/');
            if (pos != std::string::npos) {
                ch_clock_multiplier[ch] = parse_numeric_value(s.substr(0, pos));
                ch_clock_divider[ch] = parse_numeric_value(s.substr(pos + 1));
            } else {
                ch_clock_multiplier[ch] = parse_numeric_value(s);
                ch_clock_divider[ch] = 1;
            }
            if (!ch_clock_multiplier[ch] || !ch_clock_divider[ch])
                return emulator::Result::error(emulator::ErrorCode::ConfigError, "Invalid i8253 channel clock");
            per_channel_clock = true;
        }
    }

    //Канал с подведенной линией такта считает ее фронты, а не такты своего
    //домена: clock() его не трогает вовсе
    ext_clock_mask = (i_clk.linked == 0) ? 0 : (i_clk.linked_bits & 0x07);

    return emulator::Result::ok();
}

void I8253::reset(const bool cold)
{
    AddressableDevice::reset(cold);
    init();
    for (unsigned ch = 0; ch < 3; ++ch) Gates[ch] = (i_gate.value >> ch) & 1;
    next_output = 7;
    i_output.change(next_output);
}

void I8253::state_restored()
{
    next_output = i_output.value & 7;
    for (unsigned ch = 0; ch < 3; ++ch) Gates[ch] = (i_gate.value >> ch) & 1;
}

void I8253::init()
{
    memset(write_high, 0, sizeof(write_high));
    memset(strobe, 0, sizeof(strobe));
    memset(rises, 0, sizeof(rises));
    memset(ReadData, 0, sizeof(ReadData));
    memset(&Modes,       0, sizeof(Modes));
    memset(&IsBCD,       0, sizeof(IsBCD));
    memset(&Orders,      0, sizeof(Orders));
    memset(&Indexes,     0, sizeof(Indexes));
    memset(&Counting,    0, sizeof(Counting));
    memset(&StartData,   0, sizeof(StartData));
    memset(&LowByte,     0, sizeof(LowByte));
    memset(&Counters,    0, sizeof(Counters));
    memset(&NeedRestart, 0, sizeof(NeedRestart));
    memset(&Loaded,      0, sizeof(Loaded));
    memset(&Latched,     0, sizeof(Latched));
    memset(&ch_clock_stored, 0, sizeof(ch_clock_stored));
}

void I8253::Reload(unsigned int A)
{
    Counters[A*2] = StartData[A*2];
    Counters[A*2+1] = StartData[A*2+1];
}

unsigned int I8253::get_value(unsigned int address)
{
    const unsigned a = address & 0x03;
    unsigned result;
    if (a==3)
        result = 0;
    else {
        //A latched count stays until the program has read it; without a
        //latch the read sees the counter as it runs
        result = Latched[a] ? ReadData[a*2 + Indexes[a]] : Counters[a*2 + Indexes[a]];
        if (Orders[a] == 3) Indexes[a] ^= 1;
        if (Orders[a] != 3 || Indexes[a] == 0) Latched[a] = 0;
    }
    return result;
}

unsigned I8253::get_direct(unsigned address)
{
    //Same byte get_value() would return, but the high/low byte toggle is left
    //where it is: a LOG or an open port window must not shift what the next
    //read of the counter gives the program
    const unsigned a = address & 0x03;
    if (a==3) return 0;
    return Latched[a] ? ReadData[a*2 + Indexes[a]] : Counters[a*2 + Indexes[a]];
}

void I8253::set_value(const unsigned address, const unsigned value, MAYBE_UNUSED bool force)
{
    const unsigned a = address & 0x03;
    if (a == 3) {
        const unsigned ch = (value >> 6) & 3;
        if (ch == 3) return; // 8254 read-back is not an 8253 command
        const unsigned order = (value >> 4) & 3;
        if (!order) {
            if (Latched[ch]) return;
            ReadData[2*ch] = Counters[2*ch];
            ReadData[2*ch+1] = Counters[2*ch+1];
            Latched[ch] = 1;
            Indexes[ch] = Orders[ch] == 2;
            return;
        }
        IsBCD[ch] = value & 1;
        Orders[ch] = order;
        Modes[ch] = (value >> 1) & 7;
        if (Modes[ch] >= 6) Modes[ch] -= 4;
        Indexes[ch] = order == 2;
        Loaded[ch] = Counting[ch] = NeedRestart[ch] = 0;
        Latched[ch] = write_high[ch] = strobe[ch] = 0;
        drive(ch, Modes[ch] != 0);
        publish();
        return;
    }

    if (!Orders[a]) return;
    const unsigned mode = Modes[a];
    if (Orders[a] == 3 && !write_high[a]) {
        LowByte[a] = uint8_t(value);
        write_high[a] = 1;
        if (mode == 0) {
            Counting[a] = NeedRestart[a] = 0;
            drive(a, false);
            publish();
        }
        return;
    }
    StartData[2*a] = Orders[a] == 3 ? LowByte[a] : Orders[a] == 1 ? uint8_t(value) : 0;
    StartData[2*a+1] = Orders[a] == 1 ? 0 : uint8_t(value);
    write_high[a] = 0;
    Loaded[a] = 1;
    // Running generators take the new divisor on reload. Hardware-triggered
    // channels wait for GATE even when both bytes have arrived.
    if (mode == 0 || mode == 4 || ((mode == 2 || mode == 3) && !Counting[a]))
        NeedRestart[a] = 1;
}

unsigned I8253::count_value(unsigned ch) const
{
    const unsigned v = Counters[2*ch] | (Counters[2*ch+1] << 8);
    if (!IsBCD[ch]) return v ? v : 65536;
    return v ? (v >> 12)*1000 + ((v >> 8)&15)*100 + ((v >> 4)&15)*10 + (v&15) : 10000;
}

void I8253::store_count(unsigned ch, unsigned n)
{
    if (IsBCD[ch])
        n = ((n/1000 % 10) << 12) | ((n/100 % 10) << 8) | ((n/10 % 10) << 4) | (n % 10);
    Counters[2*ch] = uint8_t(n);
    Counters[2*ch+1] = uint8_t(n >> 8);
}

void I8253::drive(unsigned ch, bool high)
{
    const unsigned mask = 1u << ch;
    if (high) next_output |= mask;
    else next_output &= ~mask;
}

// All counters sharing an edge sample their inputs before any OUT changes.
void I8253::publish()
{
    if (next_output == (i_output.value & 7)) return;
    const unsigned rising = next_output & ~i_output.value;
    for (unsigned ch = 0; ch < 3; ++ch) rises[ch] += (rising >> ch) & 1;
    i_output.change(next_output);
}

void I8253::gated(unsigned ch, bool high)
{
    Gates[ch] = high;
    const unsigned mode = Modes[ch];
    if (mode == 2 || mode == 3) {
        Counting[ch] = 0;
        NeedRestart[ch] = high && Loaded[ch];
        if (!high) drive(ch, true);
    } else if (high && (mode == 1 || mode == 5) && Loaded[ch]) {
        NeedRestart[ch] = 1;
    }
}

// Bound a batch by the first load, terminal count or OUT transition. No
// channel can change another channel's inputs in the interior of the batch.
unsigned I8253::next_event(unsigned ch) const
{
    if (NeedRestart[ch] || strobe[ch]) return 1;
    if (Counting[ch] != 1 || (!Gates[ch] && (Modes[ch] == 0 || Modes[ch] == 4))) return UINT_MAX;
    const unsigned n = count_value(ch);
    if (Modes[ch] == 2 && n > 1) return n - 1;
    if (Modes[ch] == 3) return std::max(1u, (n + ((next_output >> ch) & 1)) / 2);
    return n;
}

unsigned I8253::ticks_to_edge(unsigned limit) const
{
    for (unsigned ch = 0; ch < 3; ++ch)
        limit = std::min(limit, next_event(ch));
    return limit;
}

void I8253::advance_channel(unsigned ch, unsigned ticks)
{
    const unsigned mode = Modes[ch];
    if (NeedRestart[ch]) {
        NeedRestart[ch] = strobe[ch] = 0;
        if (!Gates[ch] && (mode == 2 || mode == 3)) return;
        Reload(ch);
        Counting[ch] = 1;
        drive(ch, mode > 1);
        return;
    }
    if (strobe[ch]) {
        strobe[ch] = 0;
        drive(ch, true);
    }
    if (!Counting[ch] || (!Gates[ch] && (mode == 0 || mode == 4))) return;
    const unsigned n = count_value(ch);
    // Modes 0, 1, 4 and 5 keep wrapping after terminal count, but do
    // not retrigger OUT until a new load or trigger.
    if (Counting[ch] == 2) {
        const unsigned modulus = IsBCD[ch] ? 10000 : 65536;
        store_count(ch, (n + modulus - ticks % modulus) % modulus);
        return;
    }
    if (mode == 3) {
        // Odd N: first decrement by one on high, three on low, then by two.
        const bool high = (next_output >> ch) & 1;
        unsigned dec = ticks*2;
        if (n & 1) dec = high ? dec - 1 : dec + 1;
        if (dec < n) store_count(ch, n - dec);
        else {
            Reload(ch);
            drive(ch, !high);
        }
    } else if (mode == 2) {
        if (n == 1) {
            Reload(ch);
            drive(ch, true);
        } else {
            store_count(ch, n - ticks);
            if (n - ticks == 1) drive(ch, false);
        }
    } else {
        store_count(ch, n - ticks);
        if (n == ticks) {
            strobe[ch] = mode >= 4;
            drive(ch, !strobe[ch]);
            Counting[ch] = 2;
        }
    }
}

void I8253::advance(unsigned ticks)
{
    for (unsigned ch = 0; ch < 3; ++ch)
        if (Counting[ch] || NeedRestart[ch] || strobe[ch]) advance_channel(ch, ticks);
}

void I8253::clock(unsigned counter)
{
    while (counter) {
        if (!per_channel_clock && !ext_clock_mask) {
            const unsigned step = ticks_to_edge(counter);
            advance(step);
            counter -= step;
        } else {
            // Convert each next event to whole device clocks, keeping each
            // channel's fractional remainder. External CLK bypasses this path.
            unsigned step = counter;
            for (unsigned ch = 0; ch < 3; ++ch) {
                if (ext_clock_mask & (1u << ch)) continue;
                const unsigned event = next_event(ch);
                if (event == UINT_MAX) continue;
                const uint64_t need = uint64_t(event)*ch_clock_divider[ch] - ch_clock_stored[ch];
                const uint64_t clocks = 1 + (need-1)/ch_clock_multiplier[ch];
                if (clocks < step) step = unsigned(clocks);
            }
            for (unsigned ch = 0; ch < 3; ++ch) {
                if (ext_clock_mask & (1u << ch)) continue;
                const uint64_t scaled = uint64_t(step)*ch_clock_multiplier[ch] + ch_clock_stored[ch];
                ch_clock_stored[ch] = unsigned(scaled % ch_clock_divider[ch]);
                uint64_t ticks = scaled / ch_clock_divider[ch];
                while (ticks) {
                    const unsigned n = unsigned(std::min<uint64_t>(next_event(ch), ticks));
                    advance_channel(ch, n);
                    ticks -= n;
                    if (ticks) publish();
                }
            }
            counter -= step;
        }
        publish();
    }
}

void I8253::interface_callback(unsigned id, unsigned value, unsigned old)
{
    const unsigned changed = value ^ old;
    for (unsigned ch = 0; ch < 3; ++ch) {
        const unsigned mask = 1u << ch;
        if (!(changed & mask)) continue;
        if (id == 1) gated(ch, (value & mask) != 0);
        else if (value & mask & ext_clock_mask) advance_channel(ch, 1);
    }
    publish();
}

void I8253::save_state(StateWriter &w)
{
    AddressableDevice::save_state(w);
    w.array("write_high", write_high, 3);
    w.array("strobe", strobe, 3);
    w.array("rises", rises, 3);
    w.array("modes", Modes, 3);
    w.array("is_bcd", IsBCD, 3);
    w.array("orders", Orders, 3);
    w.array("indexes", Indexes, 3);
    w.array("loaded", Loaded, 3);
    w.array("counting", Counting, 3);
    w.array("start_data", StartData, 6);
    w.array("low_byte", LowByte, 3);
    w.array("counters", Counters, 6);
    w.array("read_data", ReadData, 6);
    w.array("latched", Latched, 3);
    w.array("gates", Gates, 3);
    w.array("need_restart", NeedRestart, 3);
    //Fractional phase of a divided channel clock, the same thing
    //ComputerDevice::clock_stored is for the device as a whole
    if (per_channel_clock) w.array("ch_clock_stored", ch_clock_stored, 3);
}

emulator::Result I8253::load_state(const StateReader &r)
{
    emulator::Result res = AddressableDevice::load_state(r);
    if (!res) return res;
    r.array("modes", Modes, 3);
    r.array("is_bcd", IsBCD, 3);
    r.array("orders", Orders, 3);
    r.array("indexes", Indexes, 3);
    r.array("loaded", Loaded, 3);
    r.array("counting", Counting, 3);
    r.array("start_data", StartData, 6);
    r.array("low_byte", LowByte, 3);
    r.array("counters", Counters, 6);
    r.array("read_data", ReadData, 6);
    r.array("latched", Latched, 3);
    r.array("gates", Gates, 3);
    r.array("need_restart", NeedRestart, 3);
    r.array("ch_clock_stored", ch_clock_stored, 3);
    const bool separate = r.array("write_high", write_high, 3);
    r.array("strobe", strobe, 3);
    r.array("rises", rises, 3);
    for (unsigned ch = 0; ch < 3; ++ch) {
        // Older snapshots shared the byte index for reads and writes.
        if (!separate && Orders[ch] == 3) write_high[ch] = Indexes[ch];
        if (Orders[ch] != 3) Indexes[ch] = Orders[ch] == 2;
        if (Modes[ch] == 6 || Modes[ch] == 7) Modes[ch] -= 4;
        if (Indexes[ch] > 1 || Orders[ch] > 3 || Modes[ch] > 5 || write_high[ch] > 1 ||
            Counting[ch] > 2 || Gates[ch] > 1 || strobe[ch] > 1 || NeedRestart[ch] > 1 ||
            IsBCD[ch] > 1 || ch_clock_stored[ch] >= ch_clock_divider[ch])
            return emulator::Result::error(emulator::ErrorCode::ConfigError, "Invalid i8253 state");
    }
    return emulator::Result::ok();
}

std::vector<DeviceFieldInfo> I8253::get_device_fields()
{
    std::vector<DeviceFieldInfo> r = AddressableDevice::get_device_fields();
    r.push_back({"rises", "Rising edges of each OUT", false});
    r.push_back({"counters",    "Current values of the three counters",     false});
    r.push_back({"start",       "Initial values of the three counters",     false});
    r.push_back({"modes",       "Operating modes of the three channels",    false});
    r.push_back({"outputs",     "State of the three output lines",          false});
    r.push_back({"gates",       "State of the three gate inputs",           false});
    return r;
}

bool I8253::get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out)
{
    if (field == "rises") {
        out.numeric = true;
        out.width = 32;
        out.values.assign(rises, rises + 3);
        return true;
    }
    //Counters are kept as low/high byte pairs, so they are joined back here
    if (field == "counters" || field == "start")
    {
        const uint8_t * src = (field == "counters")?Counters:StartData;
        out.numeric = true;
        out.width = 16;
        for (unsigned int i = 0; i < 3; i++)
            out.values.push_back(src[i*2] + (src[i*2+1] << 8));
        return true;
    }

    if (field == "modes" || field == "outputs" || field == "gates")
    {
        out.numeric = true;
        for (unsigned int i = 0; i < 3; i++)
        {
            if (field == "modes")   out.values.push_back(Modes[i]);
            else if (field == "gates") out.values.push_back(Gates[i]);
            else out.values.push_back((i_output.value >> i) & 1);
        }
        return true;
    }

    return AddressableDevice::get_field(field, from, to, out);
}

ComputerDevice * create_i8253(InterfaceManager *im, EmulatorConfigDevice *cd)
{
    return new I8253(im, cd);
}