// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: NEC µPD765A execution phases, rotating IBM tracks and DMA.

#include "upd765.h"
#include "fdd.h"
#include "emulator/state.h"
#include "emulator/utils.h"
#include <algorithm>
#include <set>

namespace {
enum { EN=0x80, DE=0x20, Overrun=0x10, ND=4, NW=2, MA=1,
       CM=0x40, DD=0x20, WC=0x10, SH=8, SN=4, BC=2, MD=1 };

// A1 A1 A1 already shifted through the CCITT register.
void put_crc(std::vector<uint8_t> &track, unsigned mark, unsigned n)
{
    uint16_t crc = 0xcdb4;
    for (unsigned i = mark; i <= mark + n; ++i) {
        crc ^= track[i] << 8;
        for (unsigned b = 0; b < 8; ++b)
            crc = (crc << 1) ^ ((crc & 0x8000) ? 0x1021 : 0);
    }
    track[mark+n+1] = crc >> 8;
    track[mark+n+2] = crc & 255;
}
}

UPD765::UPD765(InterfaceManager *im, EmulatorConfigDevice *cd) : FDC(im, cd)
{
    can_read = can_write = m_clocked = true;
    addresable_size = 2;
}

emulator::Result UPD765::load_config(SystemData *sd)
{
    auto res = FDC::load_config(sd);
    if (!res) return res;
    res = reference_clock(8000000);
    if (!res) return res;
    res = load_drives(1, 4, disk);
    if (!res) return res;
    const unsigned motor_ms = read_confg_value(cd, "spinup_ms", false, 300u);
    if (std::set<FDD*>(disk.begin(), disk.end()).size() != disk.size() || !motor_ms || motor_ms > 5000)
        return emulator::Result::error(emulator::ErrorCode::ConfigError,
            name + ": expected distinct drives and 1..5000 ms spinup");
    d.resize(disk.size());
    spinup = us * 1000 * motor_ms;
    fixed_ready = read_confg_value(cd, "fixed_ready", false, false);
    return res;
}

emulator::Result UPD765::wiring_complete()
{
    if (!bus)
        return emulator::Result::error(emulator::ErrorCode::ConfigError, name + ": missing DMA bus");
    for (auto *drive : disk)
        if (!drive->strict_mfm() || drive->models_change())
            return emulator::Result::error(emulator::ErrorCode::ConfigError,
                name + ": expected strict_mfm drives without change_time");
    return FDC::wiring_complete();
}

unsigned UPD765::get_direct(unsigned a)
{
    return a & 1 ? peek() : status();
}

unsigned UPD765::get_value(unsigned a)
{
    return a & 1 ? read() : status();
}

void UPD765::set_value(unsigned a, unsigned v, bool force)
{
    if (!force && (a & 1)) write(uint8_t(v));
}

void UPD765::reset(bool cold)
{
    FDC::reset(cold);
    if (!cold) return; // INIT does not assert the controller RESET pin.
    std::fill(d.begin(), d.end(), Drive());
    selected = side = 0;
    timing = mode = 0;
    running = slow_rate = false;
    bytes_in = bytes_out = sectors_in = sectors_out = 0;
    set_reset(true);
    held = false;
    refresh_motion();
}

void UPD765::select(unsigned drive, unsigned h, bool run, bool slow)
{
    // A brief deselect during parameters must survive re-selection before Accept.
    if (phase == Command && (drive != active || (running && !run && op() != Seek && op() != Recal)))
        command_valid = false;
    selected = drive;
    side = h;
    slow_rate = slow;
    running = run && drive < d.size();
    for (unsigned i = 0; i < d.size(); ++i) {
        if (!running || i != selected) {
            d[i].spin = d[i].unload = 0;
            ready(i);
        } else if (!d[i].ready && !d[i].spin) d[i].spin = spinup;
    }
    if (phase == Execute && (!running || selected != active || h != (cmd[1] >> 2 & 1) ||
        byte_time != (slow_rate ? 32 : 16) * us))
        finish(0, 0, true);
    refresh_motion();
}

void UPD765::set_reset(bool asserted)
{
    held = asserted;
    if (!asserted) {
        // A strapped input stays high across RESET. The mechanical
        // state below is independent of the level at pin 35.
        if (fixed_ready) return;
        for (unsigned i = 0; i < d.size(); ++i)
            if (d[i].ready) enqueue(0xc0 | i, d[i].cylinder);
        return;
    }
    phase = Idle;
    delay = event = received = left = next = queued = 0;
    mode &= 0xfe;
    active = head = generation = byte_time = offset = length = size = index = sectors = comparison = 0;
    command_valid = terminal = fifo = data_irq = false;
    std::fill_n(cmd, sizeof cmd, 0);
    std::fill_n(res, sizeof res, 0);
    std::fill_n(id, sizeof id, 0);
    std::fill_n(sis, sizeof sis, 0);
    for (auto &drive : d) drive.step = drive.unload = 0;
    signal();
}

unsigned UPD765::busy() const
{
    unsigned bits = 0;
    for (const auto &drive : d)
        if (drive.step) bits |= 1u << (drive.unit & 3);
    for (unsigned i = 0; i < queued; i += 2)
        if (sis[i] & 0x20) bits |= 1u << (sis[i] & 3);
    return bits;
}

unsigned UPD765::status() const
{
    if (held) return 0;
    unsigned v = busy();
    if (phase == Idle) return v | 0x80;
    if (phase == Result) return v | 0xd0;
    if (phase == Command) return v | (delay ? 0x10 : 0x90);
    return v | 0x10 | ((mode & 1) ? 0x20 : 0) | (fifo ? (output() ? 0xc0 : 0x80) : 0);
}

void UPD765::signal()
{
    bus->interrupt(!held && (data_irq || fifo || (phase == Idle && queued)));
}

void UPD765::enqueue(unsigned st, unsigned pcn)
{
    // A bouncing READY cannot evict a completed seek.
    if (queued == sizeof sis) {
        unsigned i = 0;
        while (i < queued && (sis[i] & 0x20)) i += 2;
        if (i == queued) return;
        std::move(sis+i+2, sis+queued, sis+i);
        queued -= 2;
    }
    sis[queued++] = st;
    sis[queued++] = pcn;
    signal();
}

void UPD765::ready(unsigned i)
{
    Drive &v = d[i];
    const bool level = running && selected == i && !v.spin && disk[i]->is_ready();
    if (level != v.ready) {
        v.ready = level;
        if (!fixed_ready && !held && !(phase == Execute && active == i))
            enqueue(0xc0 | i | (level ? 0 : 8), v.cylinder);
    }
}

void UPD765::seek(unsigned i)
{
    Drive &v = d[i];
    // With RDY tied high, STEP and TRK0 work even with an empty drive.
    const bool can_step = fixed_ready ||
        (disk[i]->is_ready() && disk[i]->get_generation() == v.seek_generation);
    if (can_step && v.cylinder != v.target) {
        if (v.cylinder < v.target) ++v.cylinder;
        else --v.cylinder;
        if (v.cylinder != v.target) {
            v.step = v.period;
            return;
        }
    }
    v.step = 0;
    enqueue((can_step ? 0x20 : 0x68) | v.unit, v.cylinder);
}

void UPD765::schedule(Event what, unsigned ticks)
{
    event = what;
    delay = std::max(1u, ticks);
}

unsigned UPD765::command_size() const
{
    switch (op()) {
    case Read: case ReadDel: case Write: case WriteDel: case Track:
    case Equal: case Low: case High: return 9;
    case Format: return 6;
    case Specify: case Seek: return 3;
    case Sense: case Recal: case ReadID: return 2;
    default: return 1;
    }
}

uint8_t UPD765::peek() const
{
    if (phase == Result) return res[next];
    if (fifo && output()) return bytes[index];
    return 0;
}

uint8_t UPD765::read()
{
    if (fifo) check_media();
    const uint8_t value = peek();
    if (phase == Result) {
        data_irq = false;
        ++next;
        if (!--left) phase = Idle;
        signal();
    } else if (fifo && output()) transfer(value, false);
    return value;
}

void UPD765::write(uint8_t value)
{
    if (held || phase == Result) return;
    if (phase == Execute) {
        if (fifo && !output()) {
            check_media();
            if (fifo) transfer(value, false);
        }
        return;
    }
    if (delay) return;
    if (phase == Idle) {
        received = next = 0;
        std::fill_n(cmd, sizeof cmd, 0);
        // Bind before the first RQM delay, not after the final parameter.
        command_valid = selected < d.size();
        active = command_valid ? selected : 0;
        generation = command_valid ? disk[active]->get_generation() : 0;
        phase = Command;
        signal();
    }
    cmd[received++] = value;
    schedule(Accept, us * 2);
}

void UPD765::result(unsigned count, bool irq)
{
    phase = count ? Result : Idle;
    event = delay = next = 0;
    left = count;
    fifo = false;
    data_irq = irq;
    signal();
}

void UPD765::accept()
{
    if (received < command_size()) return;
    std::fill_n(res, sizeof res, 0);
    const unsigned unit = cmd[1] & 7;
    const unsigned i = active;
    Drive &v = d[i];
    switch (op()) {
    case Specify:
        timing = cmd[1];
        mode = cmd[2];
        return result(0);
    case Sense:
        if (!command_valid) {
            res[0] = unit | (fixed_ready ? 32 : 0);
            return result(1);
        }
        res[0] = unit | 8 | (v.cylinder ? 0 : 16) | (fixed_ready || v.ready ? 32 : 0) |
                 (disk[i]->is_protected() ? 64 : 0);
        return result(1);
    case SIS:
        if (!queued) {
            res[0] = 0x80;
            return result(1);
        }
        res[0] = sis[0];
        res[1] = sis[1];
        queued -= 2;
        std::move(sis + 2, sis + queued + 2, sis);
        return result(2);
    case Seek: case Recal:
        // STEP and TRK0 operate even with RUN off during firmware discovery.
        if (!command_valid || selected != i || (unit & 3) >= d.size() || v.step ||
            (!fixed_ready && generation != disk[i]->get_generation()))
            enqueue(0x68 | unit, command_valid ? v.cylinder : 0);
        else {
            v.seek_generation = generation;
            v.unit = unit;
            v.target = op() == Seek ? cmd[2] : 0;
            v.period = v.step = (16 - (timing >> 4)) * ms();
            v.unload = 0;
        }
        return result(0);
    default:
        if (command_size() == 1) {
            unsupported("fd-command");
            res[0] = 0x80;
            return result(1);
        }
    }

    head = side;
    byte_time = (slow_rate ? 32 : 16) * us;
    phase = Execute;
    index = size = length = offset = sectors = 0;
    std::copy_n(cmd + 2, 4, id);
    if (op() == Format) {
        id[0] = v.cylinder;
        id[1] = head;
        id[2] = 1;
        id[3] = cmd[2];
    }
    const bool media_ready = disk[i]->is_ready();
    if (!command_valid || !running || selected != i || (unit & 3) >= d.size() ||
        (!media_ready && !fixed_ready) || generation != disk[i]->get_generation()) return finish(0, 0, true);
    if (v.step || head != unit >> 2) return finish(ND);
    if (!(cmd[0] & 0x40)) {
        unsupported("fd-fm");
        return finish(MA | ND);
    }
    if (id[3] > 5 || (scanning() && cmd[8] != 1 && cmd[8] != 2)) return finish(ND);
    if (!media_ready) {
        // RDY cannot drop. Bound the search for an ID mark to two
        // nominal revolutions even when there are no index pulses.
        res[1] |= MA;
        return schedule(Missing, turn * 2);
    }
    if ((writing() || op() == Format) && disk[i]->is_protected()) return finish(NW);
    const unsigned hlt = (mode >> 1) ? mode >> 1 : 128;
    schedule(HeadLoad, v.spin + (v.unload ? 0 : hlt * 2 * ms()));
    v.unload = 0;
}

void UPD765::finish(unsigned st1, unsigned st2, bool nr)
{
    res[1] |= st1;
    res[2] |= st2;
    res[0] = (cmd[1] & 3) | (head << 2);
    if (nr || res[1] || (res[2] & ~SH)) res[0] |= 0x40;
    if (nr) res[0] |= 8;
    std::copy_n(id, 4, res + 3);
    const unsigned hut = (timing & 15) ? timing & 15 : 16;
    d[active].unload = nr ? 0 : hut * 16 * ms();
    result(7, true);
}

// Plan a single ID/DAM encounter. A DSK is already a marked track in
// the drive, so HFE, reformatted and synthetic tracks take the same path.
void UPD765::search()
{
    Drive &v = d[active];
    FDD &drive = *disk[active];
    std::vector<uint8_t> track, special;
    if (!drive.read_track(v.cylinder, head, track, &special) || track.empty()) {
        res[1] |= ND;
        return schedule(Missing, turn * 2);
    }
    if (op() == Format) {
        if (!cmd[3] || cmd[3] * ((128u << cmd[2]) + 62 + cmd[4]) + 146 > track.size() + cmd[4]) {
            unsupported("fd-format-size");
            return finish(ND);
        }
        size = length = cmd[3] * 4;
        return schedule(Byte, 162 * byte_time);
    }
    dsk_tools::IbmTrackFields fields;
    dsk_tools::ibm_track_fields(track.data(), track.size(), special.data(), true, fields);
    const dsk_tools::IbmSectorField *match = nullptr;
    unsigned wait = turn * 2, wrong = 0;
    for (const auto &f : fields.sectors) {
        if (op() != ReadID && op() != Track) {
            if (f.sector != id[2] || f.side != id[1] || f.size_code != id[3]) continue;
            if (f.track != id[0]) {
                wrong = WC | (f.track == 255 ? BC : 0);
                continue;
            }
        }
        const unsigned angle = uint64_t(f.id_pos) * turn / track.size();
        const unsigned delta = (angle + turn - v.angle) % turn;
        if (delta < wait) {
            match = &f;
            wait = delta;
        }
    }
    if (!match) {
        res[1] |= ND | (fields.sectors.empty() ? MA : 0);
        res[2] |= wrong;
        return schedule(Missing, wait);
    }

    const auto &f = *match;
    if (op() == Track || op() == ReadID) {
        if (op() == Track && (f.track != id[0] || f.side != id[1] ||
                              f.sector != id[2] || f.size_code != id[3])) res[1] |= ND;
        id[0] = f.track;
        id[1] = f.side;
        id[2] = f.sector;
        id[3] = f.size_code;
    }
    if (!f.id_crc_ok) res[1] |= DE;
    if (op() == Track && !f.id_crc_ok) {
        // The library cannot associate a data field with a damaged ID.
        // Keep looking for the next one, bounded by one track.
        if (++sectors >= cmd[6] || sectors >= fields.sectors.size()) return finish();
        return schedule(Search, wait + 7 * byte_time);
    }
    if (op() == ReadID || !f.id_crc_ok) return schedule(Missing, wait + 7 * byte_time);
    if (f.data_pos == dsk_tools::IBM_NO_DATA || f.size_code > 5) {
        res[1] |= MA;
        res[2] |= MD;
        return schedule(Missing, wait + 7 * byte_time);
    }
    size = length = f.size();
    if (!id[3] && !scanning() && cmd[8]) length = std::min(size, unsigned(cmd[8]));
    offset = f.data_pos;
    index = comparison = 0;
    if (!writing()) {
        std::copy_n(track.data()+offset+1, size, bytes);
        if (f.deleted != (op() == ReadDel)) res[2] |= CM;
        if (!f.data_crc_ok) {
            res[1] |= DE;
            res[2] |= DD;
        }
    }
    schedule(Address, wait + (offset + 1 - f.id_pos) * byte_time);
}

void UPD765::found()
{
    if (op() != Track && (res[2] & CM) && (cmd[0] & 0x20)) {
        res[1] = res[2] = 0;
        return advance(false);
    }
    schedule(Byte, byte_time);
}

void UPD765::request()
{
    if (fifo) return finish(Overrun);
    if (mode & 1) {
        fifo = true;
        signal();
        return schedule(Byte, byte_time);
    }
    uint8_t value = output() ? bytes[index] : 0;
    bool tc = false;
    if (!bus->dma(output(), value, tc)) return finish(Overrun);
    transfer(value, tc);
}

void UPD765::transfer(uint8_t value, bool tc)
{
    const unsigned remaining = fifo ? delay : byte_time;
    if (fifo) {
        fifo = false;
        signal();
    }
    if (output()) ++bytes_out;
    else {
        ++bytes_in;
        if (!scanning()) bytes[index] = value;
        else if (!comparison && value != 255 && bytes[index] != 255 && value != bytes[index])
            comparison = bytes[index] < value ? 1 : 2;
    }
    ++index;
    if (op() == Format) {
        if (tc && index < length) return finish(Overrun);
        if (index == length) return schedule(EndFormat, turn - d[active].angle);
        const unsigned gap = (index % 4) ? 0 : (128u << cmd[2]) + 58 + cmd[4];
        return schedule(Byte, remaining + gap * byte_time);
    }
    if (index < length && !tc) return schedule(Byte, remaining);
    // TC or DTL may end the host transfer early. Finish the magnetic
    // field before committing it, including the zero-filled write tail.
    if (index < size && !scanning()) {
        if (writing()) std::fill(bytes+index, bytes+size, 0);
        schedule(Tail, (size-index) * byte_time);
        terminal = tc;
    } else complete(tc);
}

bool UPD765::commit()
{
    FDD &drive = *disk[active];
    std::vector<uint8_t> track;
    const unsigned c = d[active].cylinder;
    if (drive.is_protected() || !drive.read_track(c, head, track) ||
        uint64_t(offset)+size+3 > track.size() || offset < 3) return false;
    track[offset] = op() == WriteDel ? 0xf8 : 0xfb;
    std::copy_n(bytes, size, track.data()+offset+1);
    put_crc(track, offset, size);
    return drive.write_track(c, head, track);
}

bool UPD765::format()
{
    FDD &drive = *disk[active];
    const unsigned c = d[active].cylinder;
    std::vector<uint8_t> track, special;
    if (drive.is_protected() || !drive.read_track(c, head, track)) return false;
    dsk_tools::IbmTrackFormat fmt;
    fmt.track_bytes = int(track.size());
    fmt.sectors = cmd[3];
    fmt.sector_size = 128 << cmd[2];
    fmt.gaps.index_mark = true;
    fmt.gaps.gap3 = cmd[4];
    std::vector<uint8_t> flat(fmt.sectors * fmt.sector_size, cmd[5]);
    if (!dsk_tools::ibm_format_track(fmt, c, head, flat.data(), 0, track, special)) return false;
    dsk_tools::IbmTrackFields fields;
    dsk_tools::ibm_track_fields(track.data(), track.size(), special.data(), true, fields);
    if (fields.sectors.size() != cmd[3]) return false;
    std::vector<int> marks;
    for (unsigned p = 0; p < special.size(); ++p)
        if (special[p] && (!p || !special[p-1])) marks.push_back(p);
    unsigned j = 0;
    for (const auto &f : fields.sectors) {
        std::copy_n(bytes+j, 4, id);
        if (id[3] != cmd[2]) return false;
        std::copy_n(id, 4, track.data()+f.id_pos+1);
        put_crc(track, f.id_pos, 4);
        j += 4;
    }
    if (!drive.write_track(c, head, track)) return false;
    drive.write_track_marks(c, head, marks);
    sectors_in += cmd[3];
    ++id[2];
    return true;
}

void UPD765::complete(bool tc)
{
    ++sectors;
    if (writing()) {
        if (!commit()) return finish(NW);
        ++sectors_in;
    } else ++sectors_out;
    if (op() == Track) {
        if (tc || sectors >= cmd[6]) return finish();
        ++id[2];
        return search();
    }
    if (res[1] || res[2]) return finish();
    if (scanning()) {
        if (!comparison) return finish(0, SH);
        if ((op() == Low && comparison == 1) || (op() == High && comparison == 2)) return finish();
        if (tc || id[2] + cmd[8] > cmd[6]) return finish(0, SN);
    }
    advance(tc);
}

void UPD765::advance(bool stop)
{
    // NEC table 6: after TC the result names the next logical ID.
    const unsigned step = scanning() ? cmd[8] : 1;
    if (id[2] == cmd[6] || (scanning() && id[2]+step > cmd[6])) {
        id[2] = 1;
        const bool mt = cmd[0] & 0x80;
        if (mt) {
            id[1] ^= 1;
            head ^= 1;
        }
        if (!mt || !head) {
            ++id[0];
            return finish(stop ? 0 : EN);
        }
    } else id[2] += step;
    if (stop) return finish();
    search();
}

void UPD765::tick()
{
    const unsigned action = event;
    event = None;
    switch (action) {
    case Accept: return accept();
    case HeadLoad:
        if (op() == Track || op() == Format) return schedule(Search, turn - d[active].angle);
        return search();
    case Search: return search();
    case Missing: return finish();
    case Address: return found();
    case Byte: return request();
    case Tail: return complete(terminal);
    case EndFormat:
        if (!format()) {
            unsupported("fd-format-layout");
            return finish(ND);
        }
        return finish();
    }
}

// A host eject or protection change can occur between RQM and an NDMA
// register access, without a controller clock in between.
void UPD765::check_media()
{
    // A failed search has no pending transfer to the newly inserted disk.
    if (fixed_ready && event == Missing) return;
    FDD *drive = disk[active];
    if (!drive->is_ready() || drive->get_generation() != generation) finish(0, 0, true);
    else if ((writing() || op() == Format) && drive->is_protected()) finish(NW);
}

void UPD765::clock(unsigned clocks)
{
    // With two drives, most calls during rotation end before the next
    // command event. STEP on either drive and spin-up need the sequencer.
    if (d.size() == 2) {
        const unsigned steps = d[0].step | d[1].step;
        if (!running && !delay && !steps) return;
        if (running && clocks && clocks < turn && (!delay || clocks < delay) &&
            !(steps | d[0].spin | d[1].spin) && d[selected].ready == disk[selected]->is_ready()) {
            Drive &v = d[selected];
            // Eject, replacement and write protection may change between
            // any two calls. A failed command can start head unload here.
            if (phase == Execute) check_media();
            if (delay) delay -= clocks;
            v.angle += clocks;
            if (v.angle >= turn) v.angle -= turn;
            d[0].unload -= std::min(clocks, d[0].unload);
            d[1].unload -= std::min(clocks, d[1].unload);
            refresh_motion();
            return;
        }
    } else if (!running && !delay &&
               std::none_of(d.begin(), d.end(), [](const Drive &v) { return v.step != 0; })) return;

    while (clocks) {
        if (phase == Execute) check_media();
        unsigned dt = clocks;
        if (delay) dt = std::min(dt, delay);
        for (auto &v : d) {
            if (v.step) dt = std::min(dt, v.step);
            if (v.spin) dt = std::min(dt, v.spin);
        }
        clocks -= dt;
        for (unsigned i = 0; i < d.size(); ++i) {
            Drive &v = d[i];
            if (running && selected == i) {
                v.angle = (v.angle + uint64_t(dt)) % turn;
                if (v.spin) v.spin -= dt;
                ready(i);
            }
            if (v.unload) v.unload -= std::min(dt, v.unload);
            if (v.step && !(v.step -= dt)) seek(i);
        }
        if (delay && !(delay -= dt)) tick();
    }
    refresh_motion();
}

void UPD765::state_restored()
{
    FDC::state_restored();
    refresh_motion();
}

void UPD765::refresh_motion()
{
    static_assert(turn % IBM_MFM_TRACK_BYTES == 0, "Whole controller ticks per byte");
    const auto publish = [this](unsigned i) {
        const Drive &v = d[i];
        const unsigned h = phase == Execute && active == i ? head : side;
        disk[i]->motion(v.cylinder, h, v.angle / (turn / IBM_MFM_TRACK_BYTES),
                        v.ready, v.ready && v.angle < us * 2000);
    };
    if (d.size() == 2) {
        publish(0);
        publish(1);
    } else {
        for (unsigned i = 0; i < d.size(); ++i) publish(i);
    }
}

std::vector<DeviceFieldInfo> UPD765::get_device_fields()
{
    auto list = FDC::get_device_fields();
    list.push_back({"fd_msr", "Main status", false});
    list.push_back({"fd_cmd", "Command and parameters", false});
    list.push_back({"fd_result", "ST0 ST1 ST2 CHRN or short result", false});
    list.push_back({"fd_id", "Current C H R N", false});
    list.push_back({"fd_sis", "SIS byte count followed by ST0/PCN pairs", false});
    list.push_back({"fd_phase", "Phase, event, clocks left, received, result bytes left, FIFO, byte, length", false});
    list.push_back({"fd_motion", "Cylinder, angle, spin, step, ready per drive in 125 ns ticks", false});
    list.push_back({"fd_media", "Command drive, generation, selection retained, seek generations", false});
    list.push_back({"fd_counts", "Bytes and sectors from disk, bytes and sectors to disk", false});
    return list;
}

bool UPD765::get_field(const std::string &name, unsigned from, unsigned to, DeviceFieldValue &out)
{
    out.numeric = true;
    out.width = 8;
    if (name == "fd_msr") out.values = {status()};
    else if (name == "fd_cmd") out.values.assign(cmd, cmd+sizeof cmd);
    else if (name == "fd_result") out.values.assign(res, res+sizeof res);
    else if (name == "fd_id") out.values.assign(id, id+sizeof id);
    else if (name == "fd_sis") {
        out.values = {queued};
        out.values.insert(out.values.end(), sis, sis+queued);
    } else {
        out.width = 32;
        if (name == "fd_phase") out.values = {phase,event,delay,received,left,fifo,index,length};
        else if (name == "fd_motion")
            for (const auto &v : d)
                out.values.insert(out.values.end(), {v.cylinder,v.angle,v.spin,v.step,v.ready});
        else if (name == "fd_media") {
            out.values = {active,generation,command_valid};
            for (const auto &v : d) out.values.push_back(v.seek_generation);
        }
        else if (name == "fd_counts") out.values = {bytes_out,sectors_out,bytes_in,sectors_in};
        else return FDC::get_field(name, from, to, out);
    }
    return true;
}

void UPD765::save_state(StateWriter &w)
{
    FDC::save_state(w);
    w.n("selected", selected);
    w.n("side", side);
    w.n("phase", phase);
    w.n("event", event);
    w.n("delay", delay);
    w.n("received", received);
    w.n("left", left);
    w.n("next", next);
    w.n("timing", timing);
    w.n("mode", mode);
    w.n("queued", queued);
    w.n("active", active);
    w.n("head", head);
    w.n("generation", generation);
    w.b("command_valid", command_valid);
    w.n("byte_time", byte_time);
    w.n("offset", offset);
    w.n("length", length);
    w.n("size", size);
    w.n("index", index);
    w.n("sectors", sectors);
    w.n("comparison", comparison);
    w.n("bytes_in", bytes_in);
    w.n("bytes_out", bytes_out);
    w.n("sectors_in", sectors_in);
    w.n("sectors_out", sectors_out);
    w.b("running", running);
    w.b("slow_rate", slow_rate);
    w.b("held", held);
    w.b("data_irq", data_irq);
    w.b("fifo", fifo);
    w.b("terminal", terminal);
    w.array("cmd", cmd, sizeof cmd);
    w.array("id", id, sizeof id);
    w.array("res", res, sizeof res);
    w.array("sis", sis, sizeof sis);
    for (unsigned i = 0; i < d.size(); ++i) {
        const auto &v = d[i];
        w.n_at("cylinder", i, v.cylinder);
        w.n_at("angle", i, v.angle);
        w.n_at("spin", i, v.spin);
        w.n_at("unload", i, v.unload);
        w.n_at("step", i, v.step);
        w.n_at("seek_generation", i, v.seek_generation);
        w.n_at("period", i, v.period);
        w.n_at("target", i, v.target);
        w.n_at("unit", i, v.unit);
        w.b(("ready" + std::to_string(i)).c_str(), v.ready);
    }
    if (phase == Execute && size) w.hex("sector", bytes, size);
}

emulator::Result UPD765::load_state(const StateReader &r)
{
    auto res = FDC::load_state(r);
    if (!res) return res;
    if (!read_state(r))
        return emulator::Result::error(emulator::ErrorCode::ConfigError, "Invalid UPD765 state");
    return res;
}

bool UPD765::read_state(const StateReader &r)
{
    r.u("selected", selected);
    r.u("side", side);
    r.u("phase", phase);
    r.u("event", event);
    r.u("delay", delay);
    r.u("received", received);
    r.u("left", left);
    r.u("next", next);
    r.u("timing", timing);
    r.u("mode", mode);
    r.u("queued", queued);
    r.u("active", active);
    r.u("head", head);
    r.u("generation", generation);
    command_valid = false; // old snapshots did not bind pending parameters
    r.b("command_valid", command_valid);
    r.u("byte_time", byte_time);
    r.u("offset", offset);
    r.u("length", length);
    r.u("size", size);
    r.u("index", index);
    r.u("sectors", sectors);
    r.u("comparison", comparison);
    r.u("bytes_in", bytes_in);
    r.u("bytes_out", bytes_out);
    r.u("sectors_in", sectors_in);
    r.u("sectors_out", sectors_out);
    r.b("running", running);
    r.b("slow_rate", slow_rate);
    r.b("held", held);
    r.b("data_irq", data_irq);
    r.b("fifo", fifo);
    r.b("terminal", terminal);
    r.array("cmd", cmd, sizeof cmd);
    r.array("id", id, sizeof id);
    r.array("res", res, sizeof res);
    r.array("sis", sis, sizeof sis);
    for (unsigned i = 0; i < d.size(); ++i) {
        auto &v = d[i];
        r.u_at("cylinder", i, v.cylinder);
        r.u_at("angle", i, v.angle);
        r.u_at("spin", i, v.spin);
        r.u_at("unload", i, v.unload);
        r.u_at("step", i, v.step);
        v.seek_generation = 0;
        r.u_at("seek_generation", i, v.seek_generation);
        r.u_at("period", i, v.period);
        r.u_at("target", i, v.target);
        r.u_at("unit", i, v.unit);
        r.b(("ready" + std::to_string(i)).c_str(), v.ready);
        if (v.angle >= turn || v.cylinder > 255 || v.target > 255 || v.unit > 7 ||
            v.spin > spinup || v.period > 32000 * us || v.step > v.period || v.unload > 512000 * us) return false;
    }
    if (clock_stored >= clock_divider || selected > 4 || (running && selected >= d.size()) ||
        side > 1 || active >= d.size() || head > 1 || phase > Result ||
        event > EndFormat || bool(delay) != bool(event) || delay > spinup + 3*turn ||
        queued > sizeof sis || (queued & 1) || received > command_size() ||
        next > sizeof res || left > sizeof res - next || (phase == Result) != (left != 0) ||
        (phase == Command && (!received || (received == command_size() && !delay))) ||
        (phase != Execute && (fifo || event > Accept)) || (event == Accept && phase != Command) ||
        (held && phase != Idle) || length > size || size > sizeof bytes || index > length)
        return false;
    if (phase == Execute) {
        if (received != command_size() || !running || selected != active || event < HeadLoad ||
            (byte_time != 16*us && byte_time != 32*us) ||
            !(output() || writing() || scanning() || op() == Format || op() == ReadID) ||
            (op() == Format && (cmd[2] > 5 || (size && size != 4u * cmd[3]))) ||
            (event == Search && op() != Track && op() != Format) ||
            (event == Byte && op() == ReadID) || comparison > 2 ||
            (event == Byte && index >= length) || (fifo && event != Byte) ||
            (size && op() != Format && (offset < 3 || uint64_t(offset) + size + 3 > IBM_MFM_TRACK_BYTES)) ||
            (event == EndFormat && (op() != Format || !size || index != size)) ||
            (event == Tail && (!size || op() == Format)) ||
            (event == Address && (!size || index || op() == Format)) ||
            (size && !r.hex("sector", bytes, size, 8, true))) return false;
    }
    return r.ok();
}

ComputerDevice *create_upd765(InterfaceManager *im, EmulatorConfigDevice *cd)
{
    return new UPD765(im, cd);
}
