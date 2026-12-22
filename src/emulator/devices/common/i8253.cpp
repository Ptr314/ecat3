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
    if (!clock_divider)
        return emulator::Result::error(emulator::ErrorCode::ConfigError, "Invalid i8253 clock");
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

    return emulator::Result::ok();
}

unsigned I8253::attach_clock(CPU *source, unsigned period)
{
    if (!m_clocked || cpu != source || per_channel_clock || external_clocks() ||
        clock_miltiplier != 1 || !clock_divider || (period && period != clock_divider))
        return 0;
    m_clocked = false;
    return clock_divider;
}

void I8253::reset(const bool cold)
{
    AddressableDevice::reset(cold);
    // The input clocks keep running. Preserve both clock_stored and ch_clock_stored.
    init();
    trigger_pending = 0;
    for (unsigned ch = 0; ch < 3; ++ch) Gates[ch] = (i_gate.value >> ch) & 1;
    next_output = 7;
    i_output.change(next_output);
    gate_sample = i_gate.value & 7;
}

void I8253::state_restored()
{
    invalidate_interval();
    next_output = i_output.value & 7;
    // Recover the shortcut conservatively, including older snapshots.
    unloaded = !trigger_pending && next_output == 7;
    for (unsigned ch = 0; ch < 3; ++ch) {
        Gates[ch] = (i_gate.value >> ch) & 1;
        if (Loaded[ch] || Counting[ch] || NeedRestart[ch] || strobe[ch]) unloaded = false;
    }
}

void I8253::init()
{
    invalidate_interval();
    unloaded = true;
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
    invalidate_interval();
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
        trigger_pending &= ~(1u << ch);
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
    unloaded = false;
    // Running generators take the new divisor on reload. Hardware-triggered
    // channels wait for GATE even when both bytes have arrived.
    if (mode == 0 || mode == 4 || ((mode == 2 || mode == 3) && !Counting[a]))
        NeedRestart[a] = 1;
}

unsigned I8253::count_value(unsigned ch) const
{
    const unsigned v = binary_count(ch);
    if (!IsBCD[ch]) return v ? v : 65536;
    return v ? (v >> 12)*1000 + ((v >> 8)&15)*100 + ((v >> 4)&15)*10 + (v&15) : 10000;
}

void I8253::store_count(unsigned ch, unsigned n)
{
    if (IsBCD[ch])
        n = ((n/1000 % 10) << 12) | ((n/100 % 10) << 8) | ((n/10 % 10) << 4) | (n % 10);
    store_binary(ch, n);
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

// Bound a batch by the first load, terminal count or OUT transition. No
// channel can change another channel's inputs in the interior of the batch.
unsigned I8253::next_event(unsigned ch) const
{
    if (NeedRestart[ch] || strobe[ch]) return 1;
    if (Counting[ch] != 1 || (!enabled(ch) && (Modes[ch] == 0 || Modes[ch] == 4))) return UINT_MAX;
    const unsigned n = count_value(ch);
    if (Modes[ch] == 2 && n > 1) return n - 1;
    if (Modes[ch] == 3) return square_edge(ch, n);
    return n;
}

bool I8253::stable_periodic() const
{
    if (pending_samples()) return false;
    // Keep the cached linear intervals for banks of square waves.
    if (Modes[0] == 3 && Modes[1] == 3 && Modes[2] == 3) return false;
    for (unsigned ch = 0; ch < 3; ++ch) {
        if (NeedRestart[ch] || strobe[ch]) return false;
        const bool periodic = Modes[ch] == 2 || Modes[ch] == 3;
        if (Counting[ch] && (!periodic || IsBCD[ch] || Counting[ch] != 1)) return false;
        // A low GATE can still stop CE on the next rise.
        if (periodic && !Gates[ch] && (Counting[ch] || !(next_output & (1u << ch)))) return false;
    }
    return true;
}

unsigned I8253::ticks_to_edge(unsigned limit)
{
    if (linear_ticks) return std::min(limit, linear_ticks + 1);
    // A pin changed after the rise. Only the first fall can still use
    // the old sample, even if the next counter event is far away.
    if (pending_samples()) return 1;
    unsigned edge = UINT_MAX;
    bool linear = true;
    for (unsigned ch = 0; ch < 3; ++ch) {
        edge = std::min(edge, next_event(ch));
        if (edge == 1) return 1;
        const unsigned mode = Modes[ch];
        // An odd square-wave count has a special first decrement. A low
        // periodic gate can still cancel the count on the next rising edge.
        if (IsBCD[ch] || (mode == 3 && (Counters[2*ch] & 1))) linear = false;
        if ((mode == 2 || mode == 3) && !Gates[ch] &&
            (Counting[ch] || !(next_output & (1u << ch)))) linear = false;
        const bool paused = !enabled(ch) && (mode == 0 || mode == 4);
        const unsigned stride = (mode == 3 && Counting[ch] == 1) ? 2 : 1;
        decrement[ch] = (!Counting[ch] || paused) ? 0 : stride;
    }
    if (linear) linear_ticks = edge - 1;
    return std::min(limit, edge);
}

void I8253::advance_channel(unsigned ch, unsigned ticks)
{
    const unsigned mode = Modes[ch];
    if (NeedRestart[ch]) {
        NeedRestart[ch] = strobe[ch] = 0;
        if (!enabled(ch) && (mode == 2 || mode == 3)) return;
        Reload(ch);
        Counting[ch] = 1;
        drive(ch, mode > 1);
        return;
    }
    if (strobe[ch]) {
        strobe[ch] = 0;
        drive(ch, true);
    }
    if (!Counting[ch]) return;
    if (!enabled(ch) && (mode == 0 || mode == 4)) return;
    const unsigned n = count_value(ch);
    // Modes 0, 1, 4 and 5 keep wrapping after terminal count, but do
    // not retrigger OUT until a new load or trigger.
    if (Counting[ch] == 2) {
        const unsigned modulus = IsBCD[ch] ? 10000 : 65536;
        store_count(ch, (n + modulus - ticks % modulus) % modulus);
        return;
    }
    if (mode == 3) {
        advance_square(ch, n, ticks, IsBCD[ch] != 0);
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
    // Update the actual CE bytes even inside an event-free interval:
    // reads, latches and snapshots can observe them after any call.
    if (ticks <= linear_ticks) return advance_linear(ticks);
    invalidate_interval();
    for (unsigned ch = 0; ch < 3; ++ch) {
        if (Counting[ch] || NeedRestart[ch] || strobe[ch]) advance_channel(ch, ticks);
        if (!Gates[ch] && (Modes[ch] == 2 || Modes[ch] == 3)) drive(ch, true);
    }
}

void I8253::sample_device_clock()
{
    const unsigned pending = pending_samples();
    for (unsigned ch = 0; ch < 3; ++ch)
        if (pending & (1u << ch))
            sample_gate(ch);
}

// A slice can end after the rise without delivering a single device tick.
// Phase is in numerator units, so odd and fractional periods need no rounding
// of successive edges. DeviceManager calls clock() directly at 1:1.
void I8253::system_clock(unsigned counter)
{
    if (per_channel_clock || external_clocks()) {
        clock_channels(uint64_t(counter)*clock_miltiplier, clock_divider);
        return;
    }
    const uint64_t scaled = uint64_t(counter)*clock_miltiplier + clock_stored;
    uint64_t ticks = scaled / clock_divider;
    const unsigned rise = clock_divider - clock_divider/2;
    while (ticks) {
        const unsigned n = unsigned(std::min<uint64_t>(ticks, UINT_MAX));
        clock(n);
        clock_stored = 0;
        ticks -= n;
    }
    const unsigned phase = unsigned(scaled % clock_divider);
    if (clock_stored < rise && phase >= rise && pending_samples()) sample_device_clock();
    clock_stored = phase;
}

void I8253::clock(unsigned counter)
{
    if (per_channel_clock || external_clocks()) {
        clock_channels(counter, 1);
        return;
    }
    bool sampled = clock_stored >= clock_divider - clock_divider/2;
    while (counter) {
        if (!sampled && pending_samples()) sample_device_clock();
        sampled = false;
        const unsigned step = ticks_to_edge(counter);
        advance(step);
        counter -= step;
        publish();
    }
}

// One device tick spans scale units. Keep the two snapshot remainders:
// ch_clock_stored at the last whole device tick, clock_stored since then.
// Combine them before locating either edge, including for channel multipliers.
void I8253::clock_channels(uint64_t units, unsigned scale)
{
    const unsigned ext = external_clocks();
    const uint64_t total = units + clock_stored;
    const uint64_t whole = total / scale;
    uint64_t period[3], phase[3];
    for (unsigned ch = 0; ch < 3; ++ch) {
        if (ext & (1u << ch)) continue;
        const unsigned m = ch_clock_multiplier[ch], d = ch_clock_divider[ch];
        period[ch] = uint64_t(d)*scale;
        const uint64_t base = uint64_t(ch_clock_stored[ch])*scale;
        const uint64_t extra = uint64_t(clock_stored)*m % period[ch];
        // Both terms fit in 64 bits, their sum need not.
        const uint64_t left = period[ch] - base;
        phase[ch] = extra >= left ? extra - left : base + extra;
        ch_clock_stored[ch] = unsigned((ch_clock_stored[ch] + (whole % d)*m) % d);
    }
    clock_stored = unsigned(total % scale);

    while (units) {
        unsigned step = unsigned(std::min<uint64_t>(units, UINT_MAX));
        for (unsigned ch = 0; ch < 3; ++ch) {
            if (ext & (1u << ch)) continue;
            // A new sample can start a stopped counter or allow just
            // one final count. Re-evaluate the batch after that fall.
            const unsigned event = (pending_samples() & (1u << ch)) ? 1 : next_event(ch);
            if (event == UINT_MAX) continue;
            const unsigned m = ch_clock_multiplier[ch];
            const uint64_t first = period[ch] - phase[ch];
            const uint64_t available = uint64_t(step)*m;
            if (available < first || (available-first)/period[ch] < event-1) continue;
            const uint64_t need = first + (event-1)*period[ch];
            step = unsigned(1 + (need-1)/m);
        }
        for (unsigned ch = 0; ch < 3; ++ch) {
            if (ext & (1u << ch)) continue;
            const uint64_t delta = uint64_t(step)*ch_clock_multiplier[ch];
            const uint64_t rise = period[ch] - period[ch]/2;
            if (phase[ch] < rise && delta >= rise - phase[ch]) sample_gate(ch);
            const uint64_t first = period[ch] - phase[ch];
            if (delta < first) {
                phase[ch] += delta;
                continue;
            }
            phase[ch] = (delta-first) % period[ch];
            uint64_t ticks = 1 + (delta-first) / period[ch];
            while (ticks) {
                // Only the first fall may use a previous GATE sample.
                const unsigned n = (pending_samples() & (1u << ch)) ? 1 :
                    unsigned(std::min<uint64_t>(next_event(ch), ticks));
                advance_channel(ch, n);
                if (!Gates[ch] && (Modes[ch] == 2 || Modes[ch] == 3)) drive(ch, true);
                ticks -= n;
                if (ticks) {
                    publish();
                    sample_gate(ch);
                }
            }
            if (phase[ch] >= rise) sample_gate(ch);
        }
        units -= step;
        publish();
    }
}

void I8253::sample_gate(unsigned ch)
{
    const unsigned mask = 1u << ch;
    gate_sample = (gate_sample & ~mask) | (i_gate.value & mask);
    if ((Modes[ch] == 2 || Modes[ch] == 3) && !(gate_sample & mask))
        Counting[ch] = NeedRestart[ch] = 0;
    else if (trigger_pending & mask)
        NeedRestart[ch] = 1;
    trigger_pending &= ~mask;
}

void I8253::sample_gates()
{
    if (linear_ticks) return;
    for (unsigned ch = 0; ch < 3; ++ch) sample_gate(ch);
}

void I8253::interface_callback(unsigned id, unsigned value, unsigned old)
{
    invalidate_interval();
    const unsigned changed = value ^ old;
    for (unsigned ch = 0; ch < 3; ++ch) {
        const unsigned mask = 1u << ch;
        if (!(changed & mask)) continue;
        const bool high = (value & mask) != 0;
        const bool periodic = Modes[ch] == 2 || Modes[ch] == 3;
        if (id == 1) {
            Gates[ch] = high;
            // A rise at time zero sees even drivers reset after this PIT.
            if (settling_reset) sample_gate(ch);
            if (high && Loaded[ch] && (periodic || Modes[ch] == 1 || Modes[ch] == 5))
                trigger_pending |= mask;
            // GATE forces OUT high immediately in modes 2/3. The count
            // enable for this falling edge was already sampled at CLK rise.
            if (!high && periodic) drive(ch, true);
        } else if (high) {
            sample_gate(ch);
        } else {
            advance_channel(ch, 1);
            if (periodic && !Gates[ch]) drive(ch, true);
        }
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
    w.n("gate_sample", gate_sample);
    w.n("trigger_pending", trigger_pending);
    w.array("need_restart", NeedRestart, 3);
    //Fractional phase of a divided channel clock, the same thing
    //ComputerDevice::clock_stored is for the device as a whole
    if (per_channel_clock) w.array("ch_clock_stored", ch_clock_stored, 3);
}

emulator::Result I8253::load_state(const StateReader &r)
{
    invalidate_interval();
    unloaded = false;
    clock_stored = 0; // zero phase is omitted from snapshots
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
    gate_sample = i_gate.value & 7;
    trigger_pending = 0;
    r.u("gate_sample", gate_sample);
    r.u("trigger_pending", trigger_pending);
    if (gate_sample > 7 || trigger_pending > 7 || clock_stored >= clock_divider)
        return emulator::Result::error(emulator::ErrorCode::ConfigError, "Invalid PIT clock state");
    r.array("need_restart", NeedRestart, 3);
    r.array("ch_clock_stored", ch_clock_stored, 3);
    const bool separate = r.array("write_high", write_high, 3);
    r.array("strobe", strobe, 3);
    r.array("rises", rises, 3);
    for (unsigned ch = 0; ch < 3; ++ch) {
        // Older snapshots shared the byte index for reads and writes.
        if (!separate && Orders[ch] == 3) write_high[ch] = Indexes[ch];
        if (Indexes[ch] > 1 || Loaded[ch] > 1 || Latched[ch] > 1)
            return emulator::Result::error(emulator::ErrorCode::ConfigError, "Invalid i8253 latch");
        if (Orders[ch] != 3) Indexes[ch] = Orders[ch] == 2;
        if (Modes[ch] == 6 || Modes[ch] == 7) Modes[ch] -= 4;
        if (Orders[ch] > 3 || Modes[ch] > 5 || write_high[ch] > 1 ||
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
