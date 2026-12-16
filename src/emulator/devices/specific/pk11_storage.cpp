// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: PK-11/16 P10-P12 buffer port, address counter and disk selection.

#include "pk11_storage.h"
#include "emulator/devices/common/fdd.h"
#include "emulator/state.h"
#include "emulator/utils.h"
#include <algorithm>

namespace {
// Offsets from 161040. P10 has no A0 input.
enum { BUF = 0, SDH = 014, CSR = 016, FD_MSR = 030, FD_DATA = 032, FD_CNT = 036 };
}

PK11Storage::PK11Storage(InterfaceManager *im, EmulatorConfigDevice *cd)
    : AddressableDevice(im, cd), fdc(*this), irq(this, im, 1, "irq", MODE_W),
      select(this, im, 2, "select", MODE_W), side(this, im, 1, "side", MODE_W),
      motor(this, im, 1, "motor_on", MODE_W)
{
    can_read = can_write = true;
    addresable_size = 040;
}

emulator::Result PK11Storage::load_config(SystemData *sd)
{
    auto r = AddressableDevice::load_config(sd);
    if (!r) return r;
    const auto a = cd->get_parameter("fd0", false).value;
    const auto b = cd->get_parameter("fd1", false).value;
    if (a.empty() && b.empty()) return r; // bare buffer test fixture
    fd[0] = dynamic_cast<FDD*>(im->dm->get_device_by_name(a, false));
    fd[1] = dynamic_cast<FDD*>(im->dm->get_device_by_name(b, false));
    const unsigned spin = read_confg_value(cd, "spinup_ms", false, 300u);
    if (!fd[0] || !fd[1] || fd[0] == fd[1] || !spin || spin > 5000 ||
        m_system_clock != 8000000 || clock_miltiplier != 1 || clock_divider != 1)
        return emulator::Result::error(emulator::ErrorCode::ConfigError,
            "pk11-storage: expected two drives, 1..5000 ms spinup and 8 MHz (1:1)");
    fdc.connect(fd[0], fd[1], m_system_clock / 1000000, spin);
    m_clocked = true;
    return r;
}

emulator::Result PK11Storage::wiring_complete()
{
    for (auto *f : fd)
        if (f && (!f->strict_mfm() || f->models_change()))
            return emulator::Result::error(emulator::ErrorCode::ConfigError,
                "pk11-storage: expected strict_mfm drives without change_time");
    return AddressableDevice::wiring_complete();
}

bool PK11Storage::dma(bool to_memory, uint8_t &data, bool &end)
{
    if (to_memory == cpu_read) return false;
    const Ack grant = fd_drq(true, data);
    fd_drq(false, data);
    end = grant == TerminalCount;
    return grant != NoAck;
}

void PK11Storage::select_drive()
{
    // P11 HN0 and RUN are active low at the standard fdd inputs.
    side.change((~sdh) & 1);
    if (!(sdh & 020)) motor.change(1);
    select.change(drive());
    if (sdh & 020) motor.change(0);
    if (fd[0]) fdc.select(drive(), sdh & 1, sdh & 020, sdh & 2);
}

void PK11Storage::reset(bool cold)
{
    AddressableDevice::reset(cold);
    if (!cold) return; // INIT does not drive FD.CNT or DCLO.
    std::fill(ram, ram + sizeof ram, 0);
    pos = sdh = cnt = reads = writes = dacks = tc = bcs = 0;
    fd_unsupported = 0;
    cpu_read = drq = bdrq = irq_fd = irq_hd = false;
    if (fd[0]) fdc.power_on();
    select_drive();
    irq.change(0);
}

void PK11Storage::fd_irq(bool level)
{
    irq_fd = level && !(cnt & 020);
    irq.change(irq_fd || irq_hd);
}

void PK11Storage::hd_irq(bool level)
{
    irq_hd = level;
    irq.change(irq_fd || irq_hd);
}

void PK11Storage::transfer(bool to_sram, uint8_t &db, bool hd)
{
    if (to_sram) {
        ram[pos] = db;
        ++writes;
    } else {
        db = ram[pos];
        ++reads;
    }

    // D60 counts /HDBUFCS releases. With /BCS high D65 carries
    // normally on falling A7. Low /BCS holds A9:A10 (P11.16/.14).
    if ((pos & 255) != 255) ++pos;
    else if (bdrq) pos = (pos & ~255u) | 256; // feedback stops with A8 high
    else if (hd) pos = (pos & ~255u) ^ 256;
    else pos = (pos + 1) & 2047;
}

PK11Storage::Ack PK11Storage::fd_drq(bool level, uint8_t &db)
{
    if (cnt & 020 || drq == level) return NoAck;
    drq = level;
    if (!level) return NoAck;
    // D67.18 and .17 form one handshake. D67.16 low: /FL-RD
    // from D59 to SRAM. High: /FL-WR from SRAM to D59.
    transfer(!cpu_read, db, false);
    ++dacks;
    if (pos) return Dack;
    ++tc;
    return TerminalCount; // Functional C17/R41 model, only on an FD byte.
}

void PK11Storage::hd_bdrq(bool level)
{
    if (level == bdrq) return;
    bdrq = level;
    // Between /BCS strobes, A7 low: D65.19 feeds CLK. With BDRQ
    // high, the first rise sets A8, stopping the feedback. Releasing
    // BDRQ clocks once more and carries into the next page.
    if (pos & 128) return;
    if (level) pos |= 256;
    else pos = (pos + 256) & 2047;
}

void PK11Storage::hd_byte(bool to_sram, uint8_t &db)
{
    // D67.13/.14 float during /BCS. D62 drives a single /WR or /RD.
    if (to_sram) cpu_read = false;
    transfer(to_sram, db, true);
    ++bcs;
}

unsigned PK11Storage::get_direct(unsigned a)
{
    switch (a & ~1u) {
    case BUF: return cpu_read ? ram[pos] : 0;
    case SDH: return sdh;
    case FD_MSR: return fd[0] ? fdc.status() : 0;
    case FD_DATA: return fd[0] ? fdc.peek() : 0;
    default: return 0;
    }
}

unsigned PK11Storage::get_value(unsigned a)
{
    uint8_t db = 0;
    switch (a & ~1u) {
    case BUF:
        if (cpu_read) transfer(false, db, false);
        return db;
    case SDH:
        cpu_read = false;
        return sdh;
    case CSR:
        cpu_read = true;
        hd_irq(false);
        break;
    case FD_MSR: break;
    case FD_DATA: return fd[0] ? fdc.read() : 0;
    case 034: case FD_CNT: break; // no D59 read select at 161074-77
    default: note_unsupported("disk-register-read"); break;
    }
    return get_direct(a);
}

void PK11Storage::set_value(unsigned a, unsigned v, bool force)
{
    if (force) return;
    uint8_t db = v & 255;
    switch (a & ~1u) {
    case BUF:
        if (!cpu_read) transfer(true, db, false);
        break;
    case SDH:
        cpu_read = false;
        sdh = db;
        // NET00001 also clears D60 on an SDH write. A falling A7
        // clocks D65 with preset high and A1 low: clear A8 and
        // carry the old A8, without loading DB1:0 as a page.
        if ((pos & 128) && !bdrq) pos = (pos + 256) & 1536;
        else pos &= ~255u;
        select_drive();
        break;
    case CSR:
        cpu_read = true;
        hd_irq(false);
        note_unsupported("hd-command");
        break;
    case FD_MSR: break;
    case FD_DATA:
        if (fd[0]) fdc.write(db);
        break;
    case FD_CNT: {
        const bool changed = (cnt ^ db) & 020;
        cnt = db & 023;
        if (fd[0] && changed) fdc.reset(db & 020);
        pos = (cnt & 3) << 9;
        if (cnt & 020) {
            drq = false;
            fd_irq(false);
        }
        break;
    }
    case 034: break;
    default: note_unsupported("disk-register-write"); break;
    }
}

std::vector<DeviceFieldInfo> PK11Storage::get_device_fields()
{
    auto f = AddressableDevice::get_device_fields();
    if (fd[0]) fdc.fields(f);
    f.push_back({"fd_unsupported", "Unsupported D59 operations only", false});
    f.push_back({"sdh", "Size, drive and head register", false});
    f.push_back({"fd_cnt", "Page preset and D59 reset", false});
    f.push_back({"selection", "FD0/FD1/HD (0/1/2), head, low density, RUN, HD sector bytes, ECC", false});
    f.push_back({"buffer_pos", "Next logical byte in the buffer", false});
    f.push_back({"hdbufa", "D61 address pins A10..0", false});
    f.push_back({"buffer_dir", "0 CPU writes, 1 CPU reads", false});
    f.push_back({"sram", "D61 bytes by logical offset", true});
    f.push_back({"irq_fd", "D59 interrupt", false});
    f.push_back({"irq_hd", "D62 interrupt", false});
    f.push_back({"ir1", "Shared interrupt line", false});
    f.push_back({"drq", "FD DRQ and HD BDRQ", false});
    f.push_back({"tc", "FD terminal count pulses", false});
    f.push_back({"transfers", "D61 reads, writes, DACK, HD buffer strobes", false});
    return f;
}

bool PK11Storage::get_field(const std::string &field, unsigned from, unsigned to, DeviceFieldValue &out)
{
    out.numeric = true;
    out.width = 16;
    if (field == "sdh") out.values = {sdh};
    else if (field == "fd_cnt") out.values = {cnt};
    else if (field == "selection") {
        const unsigned sizes[] = {256, 512, 1024, 128};
        const bool hd = drive() == 2;
        out.values = {drive(), sdh & (hd ? 7u : 1u), !hd && (sdh & 2),
                      (sdh >> 4) & 1, hd ? sizes[(sdh >> 5) & 3] : 0u, hd && (sdh & 0200)};
    } else if (field == "buffer_pos") out.values = {pos};
    // P11.14 loads !DB1, whereas .16 loads DB0. Number the two
    // halves in firmware order everywhere except this pin view.
    else if (field == "hdbufa") out.values = {pos ^ 1024u};
    else if (field == "buffer_dir") out.values = {cpu_read};
    else if (field == "sram") {
        if (from >= sizeof ram || to >= sizeof ram) return false;
        out.width = 8;
        out.has_start = true;
        out.start = from;
        out.values.assign(ram + from, ram + std::max(from, to) + 1);
    } else if (field == "irq_fd") out.values = {irq_fd};
    else if (field == "irq_hd") out.values = {irq_hd};
    else if (field == "ir1") out.values = {irq.value};
    else if (field == "drq") out.values = {drq, bdrq};
    else if (field == "tc") { out.width = 32; out.values = {tc}; }
    else if (field == "transfers") { out.width = 32; out.values = {reads, writes, dacks, bcs}; }
    else if (field == "fd_unsupported") { out.width = 32; out.values = {fd_unsupported}; }
    else if (fd[0] && fdc.field(field, out)) return true;
    else {
        out.numeric = false;
        out.width = 0;
        return AddressableDevice::get_field(field, from, to, out);
    }
    return true;
}

void PK11Storage::save_state(StateWriter &w)
{
    AddressableDevice::save_state(w);
    w.blob("sram", name + ".sram", ram, sizeof ram);
    w.u("pos", pos);
    w.u("sdh", sdh, 8);
    w.u("cnt", cnt, 8);
    w.b("cpu_read", cpu_read);
    w.b("drq", drq);
    w.b("bdrq", bdrq);
    w.b("irq_fd", irq_fd);
    w.b("irq_hd", irq_hd);
    w.n("reads", reads);
    w.n("writes", writes);
    w.n("dacks", dacks);
    w.n("bcs", bcs);
    w.n("tc", tc);
    if (fd[0]) {
        w.n("fd_unsupported", fd_unsupported);
        w.push("fd");
        fdc.save(w);
        w.pop();
    }
}

emulator::Result PK11Storage::load_state(const StateReader &r)
{
    auto result = AddressableDevice::load_state(r);
    if (!result) return result;
    r.u("pos", pos);
    r.u("sdh", sdh);
    r.u("cnt", cnt);
    r.b("cpu_read", cpu_read);
    r.b("drq", drq);
    r.b("bdrq", bdrq);
    r.b("irq_fd", irq_fd);
    r.b("irq_hd", irq_hd);
    r.u("reads", reads);
    r.u("writes", writes);
    r.u("dacks", dacks);
    r.u("bcs", bcs);
    r.u("tc", tc);
    if (!r.blob_into("sram", ram, sizeof ram) || pos >= sizeof ram || sdh > 255 || (cnt & ~023u)
        || ((cnt & 020) && (irq_fd || drq)) || irq.value != unsigned(irq_fd || irq_hd)
        || select.value != drive() || side.value != !(sdh & 1) || motor.value != !(sdh & 020))
        return emulator::Result::error(emulator::ErrorCode::ConfigError, "Invalid PK-11 disk buffer state");
    r.u("fd_unsupported", fd_unsupported);
    if (fd[0] && !fdc.load(r.sub("fd")))
        return emulator::Result::error(emulator::ErrorCode::ConfigError, "Invalid D59 state");
    return emulator::Result::ok();
}

void PK11Storage::state_restored()
{
    AddressableDevice::state_restored();
    if (fd[0]) fdc.restored();
}

ComputerDevice *create_pk11_storage(InterfaceManager *im, EmulatorConfigDevice *cd)
{
    return new PK11Storage(im, cd);
}
