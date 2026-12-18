// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: PK-11/16 P10-P12 buffer port, address counter and disk selection.

#include "pk11_storage.h"
#include "emulator/state.h"
#include <algorithm>

namespace {
// Offsets from 161040. P10 has no A0 input.
enum { BUF = 0, SDH = 014, CSR = 016, FD_MSR = 030, FD_DATA = 032, FD_CNT = 036 };
}

PK11Storage::PK11Storage(InterfaceManager *im, EmulatorConfigDevice *cd)
    : AddressableDevice(im, cd), irq(this, im, 1, "irq", MODE_W),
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
    const auto hd = cd->get_parameter("hdc", false).value;
    const auto fd = cd->get_parameter("fdc", false).value;
    if (!hd.empty()) hdc = dynamic_cast<WD1010*>(im->dm->get_device_by_name(hd, false));
    if (!hdc || !hdc->attach_bus(*this))
        return emulator::Result::error(emulator::ErrorCode::ConfigError,
            name + ": expected an unassigned wd1010 in hdc");
    if (!fd.empty()) {
        fdc = dynamic_cast<UPD765*>(im->dm->get_device_by_name(fd, false));
        if (!fdc || !fdc->attach_bus(*this))
            return emulator::Result::error(emulator::ErrorCode::ConfigError,
                name + ": expected an unassigned upd765 in fdc");
    }
    return r;
}

emulator::Result PK11Storage::wiring_complete()
{
    // SDH selects FD0, FD1 or the hard disk. Code 2 must never start an FD.
    if (fdc && fdc->drive_count() > 2)
        return emulator::Result::error(emulator::ErrorCode::ConfigError,
            name + ": only FD0 and FD1 can be connected");
    return AddressableDevice::wiring_complete();
}

bool PK11Storage::reset_ready() const
{
    return !hdc->reset_pending && (!fdc || !fdc->reset_pending);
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
    hdc->set_value(6, sdh);
    if (fdc) fdc->select(drive(), sdh & 1, sdh & 020, sdh & 2);
}

void PK11Storage::reset(bool cold)
{
    AddressableDevice::reset(cold);
    if (!cold) return; // INIT does not drive FD.CNT or DCLO.
    std::fill(ram, ram + sizeof ram, 0);
    pos = sdh = cnt = reads = writes = dacks = tc = bcs = 0;
    fd_unsupported = 0;
    cpu_read = drq = bdrq = irq_fd = irq_hd = false;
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

bool PK11Storage::hd_grant(unsigned transferred, unsigned bytes) const
{
    // D65 may already have wrapped from the last page to the first.
    if (!bytes) return transferred < hd_capacity() && pos != 0;
    return bytes <= hd_capacity() && transferred <= hd_capacity() - bytes && pos <= hd_capacity() - bytes;
}

bool PK11Storage::hd_byte(bool to_sram, uint8_t &db)
{
    // D67.13/.14 float during /BCS. D62 drives a single /WR or /RD.
    if (to_sram) cpu_read = false;
    transfer(to_sram, db, true);
    ++bcs;
    // With /BCS asserted only A0..8 count. BDRQ carries to the next page.
    return (pos & 511) == 0;
}

unsigned PK11Storage::get_direct(unsigned a)
{
    switch (a & ~1u) {
    case BUF: return cpu_read ? ram[pos] : 0;
    case 2: case 4: case 6: case 010: case 012: case SDH: case CSR:
        return hdc->get_direct(a >> 1);
    case FD_MSR: return fdc ? fdc->get_direct(0) : 0;
    case FD_DATA: return fdc ? fdc->get_direct(1) : 0;
    default: return 0;
    }
}

unsigned PK11Storage::get_value(unsigned a)
{
    uint8_t db = 0;
    switch (a & ~1u) {
    case BUF:
        if (cpu_read) {
            hdc->consumed();
            transfer(false, db, false);
        }
        return db;
    case SDH:
        cpu_read = false;
        return sdh;
    case CSR:
        cpu_read = true;
        return hdc->get_value(7);
    case 2: case 4: case 6: case 010: case 012: case FD_MSR: break;
    case FD_DATA: return fdc ? fdc->get_value(1) : 0;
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
        hdc->set_value(7, db);
        break;
    case 2: case 4: case 6: case 010: case 012:
        hdc->set_value(a >> 1, db);
        break;
    case FD_MSR: break;
    case FD_DATA:
        if (fdc) fdc->set_value(1, db);
        break;
    case FD_CNT: {
        const bool changed = (cnt ^ db) & 020;
        cnt = db & 023;
        if (fdc && changed) fdc->set_reset(db & 020);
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
    // Preserve storage.fd_* and storage.hd_* in existing scripts.
    if (hdc) for (const auto &v : hdc->get_device_fields())
        if (v.name.compare(0, 3, "hd_") == 0) f.push_back(v);
    if (fdc) for (const auto &v : fdc->get_device_fields())
        if (v.name.compare(0, 3, "fd_") == 0) f.push_back(v);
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
    else if (hdc && field.compare(0, 3, "hd_") == 0) return hdc->get_field(field, from, to, out);
    else if (fdc && field.compare(0, 3, "fd_") == 0) return fdc->get_field(field, from, to, out);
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
    if (fdc) w.n("fd_unsupported", fd_unsupported);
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
    return emulator::Result::ok();
}

// Old .ecats bundles carry the pre-split configuration. Expand it once,
// before DeviceManager creates the devices. The normal state loader then
// restores each section, including interfaces, in its usual three passes.
emulator::Result upgrade_pk11_storage(EmulatorConfig &config, std::string &state)
{
    for (unsigned i = 0; i < config.get_devices_count(); ++i) {
        auto *board = config.get_device(i);
        if (board->type != "pk11-storage" || !board->find_parameters("hdc").empty()) continue;
        EmulatorConfig snapshot;
        auto res = snapshot.load_from_text(state);
        if (!res) return res;
        auto *old = snapshot.get_device(board->name);
        unsigned next = i + 1;
        auto split = [&](const std::string &prefix, const std::string &type) {
            const std::string key = prefix + "c";
            std::string name = board->name + "-" + key;
            while (config.get_device(name) || snapshot.get_device(name)) name += "1";
            board->add_parameter(key, "", name, "", "");
            auto *dev = config.insert_device(name, type, next++);
            dev->radix = board->radix;
            if (old) {
                auto *part = snapshot.insert_device(name, type, snapshot.get_devices_count());
                auto &params = old->parameters;
                for (auto it = params.begin(); it != params.end();) {
                    if (it->name.compare(0, 3, prefix + ".") != 0) { ++it; continue; }
                    it->name.erase(0, 3);
                    part->parameters.push_back(*it);
                    it = params.erase(it);
                }
                // Before D62 existed only the board had an SDH latch.
                if (key == "hdc" && part->parameters.empty())
                    part->add_parameter("select_reg", "", old->get_parameter("sdh", false).value, "", "");
            }
            return dev;
        };
        const auto a = board->get_parameter("fd0", false).value;
        const auto b = board->get_parameter("fd1", false).value;
        if (!a.empty() || !b.empty()) {
            auto *fdc = split("fd", "upd765");
            fdc->add_parameter("drives", "", a+"|"+b, "", "");
            auto spin = board->get_parameter("spinup_ms", false);
            if (!spin.value.empty()) fdc->set_parameter(spin);
        }
        auto *hdc = split("hd", "wd1010");
        auto hd = board->get_parameter("hd", false);
        if (!hd.value.empty()) hdc->add_parameter("drive", "", hd.value, "", "");
        auto &p = board->parameters;
        p.erase(std::remove_if(p.begin(), p.end(), [](const EmulatorConfigParameter &v) {
            return v.name == "fd0" || v.name == "fd1" || v.name == "hd" || v.name == "spinup_ms";
        }), p.end());
        state = serialize_config(snapshot);
    }
    return emulator::Result::ok();
}

ComputerDevice *create_pk11_storage(InterfaceManager *im, EmulatorConfigDevice *cd)
{
    return new PK11Storage(im, cd);
}
