// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: WD1010-05 command timing, physical MFM sectors and SRAM transfers.

#include "wd1010.h"
#include "hdd_unit.h"
#include "emulator/state.h"
#include <algorithm>
#include <cstring>

namespace {
// One 9 KiB payload per track, followed (after ALL payloads) by
// a block of IDs per track and a geometry block. No partition knowledge.
const unsigned Blocks = 18;
const unsigned Sizes[] = {256, 512, 1024, 128};

bool fits(unsigned n, unsigned bytes, unsigned gap)
{
    // 32 byte times per ID, sync and CRC in this digital model.
    return n && n <= 72 && n * bytes <= Blocks * 512 &&
           n * (bytes + gap + 32) <= 10416;
}

bool valid_opcode(unsigned cmd)
{
    switch (cmd & 0360) {
    case 020: case 0160: return true;
    case 040: return !(cmd & 2);
    case 060: return !(cmd & 012);
    case 0100: return !(cmd & 016);
    default: return cmd == 0120;
    }
}
}

WD1010::WD1010(InterfaceManager *im, EmulatorConfigDevice *cd) : AddressableDevice(im, cd)
{
    can_read = can_write = m_clocked = true;
    addresable_size = 8;
}

emulator::Result WD1010::load_config(SystemData *sd)
{
    auto res = AddressableDevice::load_config(sd);
    if (!res) return res;
    const auto drive = cd->get_parameter("drive", false).value;
    if (!drive.empty()) {
        disk = dynamic_cast<HddUnit*>(im->dm->get_device_by_name(drive, false));
        if (!disk)
            return emulator::Result::error(emulator::ErrorCode::ConfigError, name + ": expected hdd-unit");
    }
    if (m_system_clock != 8000000 || !clock_ratio_one())
        return emulator::Result::error(emulator::ErrorCode::ConfigError, name + ": expected 8 MHz (1:1)");
    return res;
}

emulator::Result WD1010::wiring_complete()
{
    if (!bus)
        return emulator::Result::error(emulator::ErrorCode::ConfigError, name + ": missing buffer bus");
    return AddressableDevice::wiring_complete();
}

void WD1010::reset(bool cold)
{
    AddressableDevice::reset(cold);
    if (!cold) return;
    generation = phase = delay = angle = cylinder = rate = 0;
    precomp = count = id = target = select_reg = command = error = pending_error = 0;
    stale = drq = fault = false;
    slot = index = left = used = 0;
    std::memset(data, 0, sizeof data);
    read_bytes = write_bytes = reads = writes = formats = scans = ignored = requests = 0;
}

unsigned WD1010::size() const
{
    return Sizes[(select_reg >> 5) & 3];
}

bool WD1010::ready() const
{
    return (select_reg & 010) && disk && disk->attached();
}

void WD1010::select(unsigned value)
{
    if (phase != Idle && select_reg != value) finish(Abort);
    select_reg = value;
}

unsigned WD1010::get_direct(unsigned reg)
{
    switch (reg) {
    case 0: return 0; // external buffer, decoded by the board
    case 1: return error;
    case 2: return count;
    case 3: return id;
    case 4: return target & 255;
    case 5: return target >> 8;
    case 6: return select_reg;
    default:
        return (error ? 1 : 0) | (phase != Idle ? 0202 : 0) | (drq ? 010 : 0) |
               (fault ? 040 : 0) | (ready() ? (phase == Step || phase == Settle ? 0100 : 0120) : 0);
    }
}

unsigned WD1010::get_value(unsigned reg)
{
    if (reg == 7) bus->hd_irq(false);
    return get_direct(reg);
}

void WD1010::set_value(unsigned reg, unsigned value, bool force)
{
    if (force) return;
    value &= 255;
    if (reg == 6) { select(value); return; }
    if (phase != Idle) { ++ignored; return; }
    switch (reg) {
    case 1: precomp = value; break;
    case 2: count = value; break;
    case 3: id = value; break;
    case 4: target = (target & 0x700) | value; break;
    case 5: target = (target & 255) | ((value & 7) << 8); break;
    case 7:
        bus->hd_irq(false);
        command = value;
        if (!valid_opcode(command)) {
            note_unsupported("hd-command");
            bus->unsupported_hd("hd-command");
        }
        error = pending_error = index = slot = used = 0;
        fault = drq = false;
        left = ((op() == Read || op() == Write) && (command & 4)) ? (count ? count : 256) : 1;
        generation = disk ? disk->hdd_image().generation() : 0;
        stale = !ready();
        schedule(Accept, 128 * CLC);
        break;
    }
}

void WD1010::finish(unsigned reason, bool write_fault)
{
    schedule(Idle, 0);
    error = reason;
    fault = write_fault;
    if (reason || op() != Read) drq = false;
    bus->hd_irq(true);
}

void WD1010::pulse()
{
    ++requests;
    bus->hd_bdrq(true);
    bus->hd_bdrq(false);
}

bool WD1010::geometry(unsigned &heads, unsigned &cylinders)
{
    uint8_t footer[512];
    if (!disk->blocks() || disk->hdd_image().file_bytes() != disk->blocks()*512 ||
        !disk->read_block(disk->blocks()-1, footer) || std::memcmp(footer, "ECATMF01", 8))
        return false;
    heads = footer[10];
    cylinders = footer[8] + 256u * footer[9];
    return heads && heads <= 8 && cylinders && cylinders <= 2048 &&
           disk->blocks() == 1 + uint64_t(heads) * cylinders * (Blocks+1);
}

bool WD1010::sector(bool store)
{
    unsigned heads, cylinders;
    if (!geometry(heads, cylinders) || target >= cylinders || (select_reg & 7) >= heads ||
        (slot+1)*size() > TrackBytes) return false;
    const uint64_t offset = track(heads)*TrackBytes + slot*size();
    uint8_t temp[512];
    for (unsigned i = 0; i < size(); i += 512) {
        const uint64_t block = (offset+i)/512;
        if (size() >= 512) {
            if (!(store ? disk->write_block(block, data+i) : disk->read_block(block, data+i)))
                return false;
        } else {
            if (!disk->read_block(block, temp)) return false;
            if (!store) std::memcpy(data, temp + offset%512, size());
            else {
                std::memcpy(temp + offset%512, data, size());
                if (!disk->write_block(block, temp)) return false;
            }
        }
    }
    if (store && pending_error) {
        // Rewriting a damaged data field replaces its mark and CRC.
        const uint64_t record = uint64_t(heads)*cylinders*Blocks + track(heads);
        if (!disk->read_block(record, temp)) return false;
        temp[256+slot] = 0;
        if (!disk->write_block(record, temp)) return false;
    }
    return true;
}

bool WD1010::format()
{
    unsigned heads, cylinders;
    if (!geometry(heads, cylinders) || target >= cylinders || (select_reg & 7) >= heads ||
        !fits(count, size(), id)) return false;
    uint8_t block[512] = {};
    for (unsigned i = 0; i < Blocks; ++i)
        if (!disk->write_block(track(heads)*Blocks+i, block)) return false;
    block[0] = uint8_t(count);
    block[1] = uint8_t((select_reg >> 5) & 3);
    block[2] = uint8_t(id); // GAP3
    std::memcpy(block+4, data, count*2);
    return disk->write_block(uint64_t(heads)*cylinders*Blocks + track(heads), block);
}

void WD1010::search()
{
    unsigned heads, cylinders;
    if (!geometry(heads, cylinders)) { finish(Abort); return; }
    const bool valid = target < cylinders && (select_reg & 7) < heads;
    if (op() == Write || op() == Format) {
        if (disk->is_protected()) { finish(Abort, true); return; }
    }
    if (op() == Format) {
        if (!valid || !fits(count, size(), id)) { finish(Abort); return; }
        start_data();
        return;
    }

    // Missing IDs time out after one turn with T, three otherwise.
    schedule(Missing, (command & 1 ? 1 : 3)*Turn);
    if (!valid) return;
    uint8_t meta[512];
    if (!disk->read_block(uint64_t(heads)*cylinders*Blocks + track(heads), meta)) {
        finish(Abort);
        return;
    }
    if (meta[1] != ((select_reg >> 5) & 3) || !fits(meta[0], size(), meta[2])) return;
    // Duplicates are physical marks too. Pick the next one under the head.
    unsigned nearest = Turn+1;
    for (unsigned i = 0; i < meta[0]; ++i) {
        if (meta[5+2*i] != id || (meta[256+i] & NoID)) continue;
        const unsigned mark = i * (size()+32+meta[2])*ByteTime;
        const unsigned distance = mark > angle ? mark-angle : Turn-angle+mark;
        if (distance >= nearest) continue;
        nearest = distance;
        slot = i;
        pending_error = meta[4+2*i] ? unsigned(Bad) : (meta[256+i] & (NoMark|DataCRC));
    }
    if (nearest <= Turn) {
        // Data errors in this image are permanent. Skip the two failed
        // revolutions without exposing intermediate fields to the host.
        if (op() != Write && pending_error && pending_error != Bad && !(command & 1))
            nearest += 2*Turn;
        schedule(Address, nearest);
    }
}

void WD1010::start_data()
{
    index = 0;
    if (op() != Scan) {
        // P16HDC prepares the preceding page for a write (including
        // FORMAT). Its first BDRQ advances D65 before /BCS goes low.
        if (!used && (op() == Write || op() == Format)) pulse();
        if (used + length() > 2048 || bus->buffer_position() + length() > 2048) {
            finish(Abort);
            return;
        }
        drq = true;
    }
    schedule(Data, op() == Format ? ByteTime : 25*ByteTime);
}

void WD1010::byte()
{
    if (op() != Scan) {
        bus->hd_byte(op() == Read, data[index]);
        if (op() == Read) ++read_bytes;
        else ++write_bytes;
        ++used;
        // /BCS holds A9:10. A full 512-byte page has just wrapped.
        if (!(bus->buffer_position() & 511) && (index+1 < length() || left > 1 || op() == Read))
            pulse();
    }
    if (++index < length()) schedule(Data, ByteTime);
    else complete();
}

void WD1010::complete()
{
    drq = false;
    if (op() == Format) { schedule(Index, Turn-angle); return; }
    if (op() == Write) {
        if (!sector(true)) { finish(Abort, true); return; }
        ++writes;
    } else {
        if (pending_error) { finish(pending_error); return; }
        if (op() == Scan) ++scans;
        else ++reads;
    }
    if ((op() == Read || op() == Write) && (command & 4)) count = (count-1) & 255;
    if (--left) {
        if (id == 255) { finish(NoID); return; }
        ++id;
        if (used == 2048 || !bus->buffer_position()) { finish(Abort); return; }
        search();
        return;
    }
    if (op() == Read) {
        drq = true;
        bus->hd_irq(true);
        if (command & 010) { schedule(Tail, 8*ByteTime); return; }
    }
    finish();
}

void WD1010::event()
{
    if (!valid_opcode(command) || stale || !ready() || generation != disk->hdd_image().generation()) {
        finish(valid_opcode(command) && op() == Restore ? NoZero : Abort);
        return;
    }
    switch (phase) {
    case Accept:
        if (op() == Seek || op() == Restore) rate = command & 017;
        if (cylinder == goal()) {
            if (op() == Restore || op() == Seek) schedule(Settle, 8000*CLC);
            else search();
            break;
        }
        schedule(Step, (rate ? rate*4000 : 280)*CLC);
        break;
    case Step:
        if (cylinder < goal()) ++cylinder;
        else --cylinder;
        if (cylinder == goal()) schedule(Settle, 8000*CLC);
        else schedule(Step, (rate ? rate*4000 : 280)*CLC);
        break;
    case Settle:
        if (op() == Restore) { target = 0; finish(); }
        else if (op() == Seek) {
            unsigned heads, cylinders;
            finish(geometry(heads, cylinders) && target < cylinders ? 0 : NoID);
        } else search();
        break;
    case Missing: finish(NoID); break;
    case Address:
        if (pending_error == Bad) { finish(Bad); break; }
        if (op() != Write) {
            if (pending_error & NoMark) { finish(NoMark); break; }
            if (!sector(false)) { finish(DataCRC); break; }
        }
        start_data();
        break;
    case Data: byte(); break;
    case Index: schedule(EndFormat, Turn); break;
    case EndFormat:
        if (!format()) finish(Abort, true);
        else { ++formats; finish(); }
        break;
    case Tail: finish(); break;
    }
}

void WD1010::clock(unsigned clocks)
{
    uint64_t ticks = uint64_t(clocks)*CLC;
    if (phase == Idle && angle + ticks < Turn) {
        angle += unsigned(ticks);
        return;
    }
    if (phase != Idle && phase != Accept &&
        (stale || !ready() || generation != disk->hdd_image().generation())) finish(Abort);
    while (phase != Idle && ticks >= delay) {
        angle = (angle + delay) % Turn;
        ticks -= delay;
        event();
    }
    if (phase != Idle) delay -= unsigned(ticks);
    angle = unsigned((angle + ticks) % Turn);
}

std::vector<DeviceFieldInfo> WD1010::get_device_fields()
{
    auto list = AddressableDevice::get_device_fields();
    list.push_back({"hd_csr", "D62 status without acknowledgement", false});
    list.push_back({"hd_err", "D62 error", false});
    list.push_back({"hd_cmd", "Command, precompensation, count, ID, cylinder, SDH", false});
    list.push_back({"hd_phase", "Event, delay in CLC/15, slot, next byte, sectors left, SRAM bytes", false});
    list.push_back({"hd_motion", "Cylinder, angle in CLC/15, rate, ready", false});
    list.push_back({"hd_counts", "Read bytes/sectors, output bytes/sectors, formats, scans, busy writes, BDRQ pulses", false});
    return list;
}

bool WD1010::get_field(const std::string &name, unsigned from, unsigned to, DeviceFieldValue &out)
{
    out.numeric = true;
    if (name == "hd_csr") out.values = {get_direct(7)};
    else if (name == "hd_err") out.values = {error};
    else if (name == "hd_cmd") out.values = {command, precomp, count, id, target, select_reg};
    else if (name == "hd_phase") out.values = {phase, delay, slot, index, left, used};
    else if (name == "hd_motion") out.values = {cylinder, angle, rate, ready()};
    else if (name == "hd_counts") out.values = {read_bytes, reads, write_bytes, writes, formats, scans, ignored, requests};
    else return AddressableDevice::get_field(name, from, to, out);
    out.width = 32;
    return true;
}

void WD1010::save_state(StateWriter &w)
{
    AddressableDevice::save_state(w);
    w.n("phase", phase);
    w.n("delay", delay);
    w.n("angle", angle);
    w.n("cylinder", cylinder);
    w.n("rate", rate);
    w.n("precomp", precomp);
    w.n("count", count);
    w.n("id", id);
    w.n("target", target);
    w.n("select_reg", select_reg);
    w.n("command", command);
    w.n("error", error);
    w.n("pending_error", pending_error);
    w.n("slot", slot);
    w.n("index", index);
    w.n("left", left);
    w.n("used", used);
    w.n("read_bytes", read_bytes);
    w.n("write_bytes", write_bytes);
    w.n("reads", reads);
    w.n("writes", writes);
    w.n("formats", formats);
    w.n("scans", scans);
    w.n("ignored", ignored);
    w.n("requests", requests);
    w.b("drq", drq);
    w.b("fault", fault);
    w.b("stale", phase != Idle && (stale || !ready() || generation != disk->hdd_image().generation()));
    w.hex("data", data, sizeof data);
}

emulator::Result WD1010::load_state(const StateReader &r)
{
    auto res = AddressableDevice::load_state(r);
    if (!res) return res;
    if (!read_state(r))
        return emulator::Result::error(emulator::ErrorCode::ConfigError, "Invalid WD1010 state");
    return res;
}

bool WD1010::read_state(const StateReader &r)
{
    if (!r.u("phase", phase)) { // a snapshot predating the controller
        r.u("select_reg", select_reg);
        return select_reg <= 255 && r.ok();
    }
    r.u("delay", delay);
    r.u("angle", angle);
    r.u("cylinder", cylinder);
    r.u("rate", rate);
    r.u("precomp", precomp);
    r.u("count", count);
    r.u("id", id);
    r.u("target", target);
    r.u("select_reg", select_reg);
    r.u("command", command);
    r.u("error", error);
    r.u("pending_error", pending_error);
    r.u("slot", slot);
    r.u("index", index);
    r.u("left", left);
    r.u("used", used);
    r.u("read_bytes", read_bytes);
    r.u("write_bytes", write_bytes);
    r.u("reads", reads);
    r.u("writes", writes);
    r.u("formats", formats);
    r.u("scans", scans);
    r.u("ignored", ignored);
    r.u("requests", requests);
    r.b("drq", drq);
    r.b("fault", fault);
    r.b("stale", stale);
    if (!r.hex("data", data, sizeof data, 8, true) || select_reg > 255 ||
        phase > EndFormat || delay > 3*Turn || ((delay == 0) != (phase == Idle)) ||
        angle >= Turn || cylinder >= 2048 || target >= 2048 || rate > 15 ||
        precomp > 255 || count > 255 || id > 255 || command > 255 ||
        error > 255 || pending_error > 255 || slot >= 72 || index > sizeof data ||
        left > 256 || used > 2048) return false;
    if (phase == Idle) return true;
    if (index > length()) return false;
    if (phase == Accept) return left && !index && !used;
    if (!valid_opcode(command) || (phase != Tail && !left)) return false;
    if (phase == Step) return cylinder != goal();
    if (phase == Settle) return cylinder == goal();
    if (phase == Tail) return op() == Read && !left && (command & 010);
    if (op() == Seek || op() == Restore || cylinder != target) return false;
    if (phase == Index || phase == EndFormat)
        return op() == Format && index == 512 && fits(count, size(), id);
    if (phase == Data) return index < length() && (op() == Scan || used+length()-index <= 2048);
    return op() != Format;
}

void WD1010::state_restored()
{
    AddressableDevice::state_restored();
    // Host mount identity is local to this machine. A replacement that
    // already happened before the snapshot must still cancel the command.
    generation = disk ? disk->hdd_image().generation() : 0;
}

ComputerDevice *create_wd1010(InterfaceManager *im, EmulatorConfigDevice *cd)
{
    return new WD1010(im, cd);
}
