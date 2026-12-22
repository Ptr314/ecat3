// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: PK-11/16 functional MMU, nonlinear module selection and WE masks.

#include "pk11_mmu.h"
#include "emulator/state.h"
#include "emulator/utils.h"

namespace {
struct WriteMasks {
    uint8_t enabled[4][256];
    WriteMasks() {
        for (unsigned int mode = 0; mode < 4; ++mode)
            for (unsigned int data = 0; data < 256; ++data) {
                unsigned int mask = mode == 0 ? 255 : 0;
                const unsigned int group = mode == 1 ? 2 : 4;
                if (mode != 0)
                    for (unsigned int bit = 0; bit < 8; bit += group) {
                        const unsigned int bits = ((1u << group) - 1) << bit;
                        if (data & bits) mask |= bits;
                    }
                enabled[mode][data] = static_cast<uint8_t>(mask);
            }
    }
};
const WriteMasks masks;
}

PK11MMU::PK11MMU(InterfaceManager *im, EmulatorConfigDevice *cd)
    : AddressableDevice(im, cd), i_mode(this, im, 1, "mode", MODE_R, 1)
    , i_ioint(this, im, 1, "ioint", MODE_R, 2)
    , i_pc(this, im, 4, "pc", MODE_R, 3)
    , i_pc_enable(this, im, 1, "pc_enable", MODE_R, 4)
    , i_halt(this, im, 1, "halt", MODE_W)
    , i_pb(this, im, 4, "pb", MODE_W)
    , i_virq(this, im, 1, "virq", MODE_W)
{
    can_read = can_write = true;
    addresable_size = 0200000;
    rebuild();
}

emulator::Result PK11MMU::load_config(SystemData *sd)
{
    emulator::Result result = AddressableDevice::load_config(sd);
    if (!result) return result;
    m_ram = dynamic_cast<RAM*>(im->dm->get_device_by_name(cd->get_parameter("ram", false).value, false));
    const std::string mapper = cd->get_parameter("mapper", false).value;
    m_mapper = dynamic_cast<MemoryMapper*>(im->dm->get_device_by_name(mapper.empty() ? "mapper" : mapper, false));
    if (m_ram == nullptr || !m_ram->is_plain() || m_mapper == nullptr)
        return emulator::Result::error(emulator::ErrorCode::ConfigError, "pk11-mmu: plain ram and memory-mapper required");
    m_size = m_ram->get_size();
    if (m_size != 0x80000 && m_size != 0x100000 && m_size != 0x200000 && m_size != 0x400000)
        return emulator::Result::error(emulator::ErrorCode::ConfigError, "pk11-mmu: ram size must be 512 KiB, 1, 2 or 4 MiB");
    m_bytes = m_ram->get_buffer();
    return emulator::Result::ok();
}

bool PK11MMU::is_register(unsigned int address) { return (address & ~077u) == 0161200; }
bool PK11MMU::is_ram(unsigned int address)
{
    return address < 0160000 || (address >= 0174000 && address < 0177700);
}

uint16_t PK11MMU::reg(unsigned int address) const
{
    return (address & 020) ? m_ur[(address >> 1) & 7] : m_hr[(address >> 1) & 7];
}
uint16_t PK11MMU::window(unsigned int address) const
{
    return halted() ? m_hr[(address >> 13) & 7] : m_ur[(address >> 13) & 7];
}

void PK11MMU::rebuild(unsigned int mode, unsigned int n)
{
    const unsigned int b = ((mode ? m_hr[n] : m_ur[n]) >> 4) & 1023;
    for (unsigned int half = 0; half < 2; ++half) {
        const unsigned int q = b + half;
        // P3.10 ORs the carry with the old top bit, not a modulo-4-MiB sum.
        const unsigned int block = (q & 511) | ((b | q) & 512);
        m_pages[mode][n * 2 + half] = block << 12;
    }
}
void PK11MMU::rebuild()
{
    for (unsigned int mode = 0; mode < 2; ++mode)
        for (unsigned int n = 0; n < 8; ++n) rebuild(mode, n);
}
void PK11MMU::routes_changed() { if (m_mapper != nullptr) m_mapper->routing_changed(); }

void PK11MMU::reset(bool cold)
{
    // Deterministic cold register values; CPU INIT is not a register-file clear.
    if (cold) for (unsigned int n = 0; n < 8; ++n) m_hr[n] = m_ur[n] = 0;
    m_reads = m_writes = m_register_writes = m_denied_hr = 0;
    for (unsigned int &v : m_last) v = 0;
    m_ef = 3; m_captures = m_last_capture = 0;
    m_raw_halt = m_virtual_cycle = false;
    m_trace.clear(); m_trace_left = 0;
    rebuild(); routes_changed(); update_signals();
}
void PK11MMU::interface_callback(unsigned int id, unsigned int value, unsigned int old)
{
    if (id == 1) {
        if ((value ^ old) & 1) routes_changed();
        trace(6);
    } else {
        update_signals(); trace(5);
    }
}

unsigned int PK11MMU::pc_pins() const
{
    // Undriven C pins are pulled high, even after an output latch held zero.
    if (i_pc_enable.connected_bits() && !(i_pc_enable.value & 1)) return 15;
    return (i_pc.value | ~i_pc.connected_bits()) & 15;
}
unsigned int PK11MMU::pb_pins() const
{
    const unsigned int io = i_ioint.connected_bits() != 0 ? i_ioint.value & 1 : 0;
    return m_ef | (io << 2) | ((pc_pins() & 4) << 1);
}
void PK11MMU::update_signals()
{
    const unsigned int pb = pb_pins();
    const unsigned int halt = m_ef != 3 || (pb & 4) != 0 || (pc_pins() & 4) == 0 || m_raw_halt;
    const unsigned int virq = (pc_pins() & 8) == 0;
    if (i_pb.value != pb) i_pb.change(pb);
    if (i_halt.value != halt) i_halt.change(halt);
    if (i_virq.value != virq) i_virq.change(virq);
}
void PK11MMU::trace(unsigned int event, unsigned int address, unsigned int data,
                    unsigned int width, unsigned int flags)
{
    if (m_trace_left == 0) return;
    --m_trace_left;
    const unsigned int row[] = {event, address, data, width, flags, halted() ? 1u : 0u,
        m_hr[0], m_hr[1], m_ef, pb_pins(), i_halt.value, pc_pins()};
    m_trace.insert(m_trace.end(), row, row + 12);
}
void PK11MMU::bus_address(unsigned int address, bool write, unsigned int width,
                          bool continuation, bool reply)
{
    // Only the top 2 KiB can assert raw HALT or capture a USER address.
    // Other pin changes are delivered by interface_callback or register writes.
    if (address < 0174000 && !m_raw_halt && !m_virtual_cycle && !m_trace_left) return;
    m_raw_halt = address >= 0174000 && address <= 0177777;
    m_virtual_cycle = !halted() && address >= 0174000 && address < 0177700 && reply;
    if (m_virtual_cycle && !continuation) {
        const unsigned int slot = (m_ef & 1) ? 0 : 1;
        m_hr[slot] = static_cast<uint16_t>(address);
        rebuild(1, slot);
        m_ef &= ~1u;
        ++m_captures; m_last_capture = address;
    }
    update_signals();
    if (!continuation) trace(1, address, 0, width, (write ? 1 : 0) | (reply ? 2 : 0));
}
void PK11MMU::bus_complete(unsigned int address, bool write, unsigned int width,
                           unsigned int data, bool reply)
{
    // Only filter subsequent cycles. SYNC may have consumed the last
    // trace entry while this transfer still has to release raw HALT.
    if (!m_trace_left) m_observe_from = 0174000;
    if (!m_raw_halt && !m_virtual_cycle && !m_trace_left) return;
    if (m_virtual_cycle && write && reply) { m_ef &= ~2u; update_signals(); }
    trace(write ? 3 : 2, address, data, width, reply ? 2 : 0);
    m_raw_halt = m_virtual_cycle = false;
    update_signals();
    trace(4, address);
}

unsigned int PK11MMU::route(unsigned int address, unsigned int)
{
    if (is_register(address)) return ROUTE_ANSWER;
    if (!is_ram(address) || (halted() && address < 0040000) || (window(address) & 8))
        return ROUTE_TIMEOUT;
    return ROUTE_ANSWER;
}
unsigned int PK11MMU::physical_address(unsigned int address) const
{
    if (address >= 0160000) return address & 0xFFF;
    return m_pages[halted() ? 1 : 0][(address >> 12) & 15] | (address & 0xFFF);
}
unsigned int PK11MMU::physical_offset(unsigned int address) const
{
    if (address >= 0x400000 || m_bytes == nullptr) return ~0u;
    const bool second = (address & 0x200000) != 0;
    if (m_size <= 0x100000) { // pairs of M256: A19 and A20 are not decoded
        if (second && m_size == 0x80000) return ~0u;
        return (second ? 0x80000 : 0) | (address & 0x7FFFF);
    }
    if (second && m_size == 0x200000) return ~0u;
    return address;
}
unsigned int PK11MMU::physical_byte(unsigned int address) const
{
    const unsigned int offset = physical_offset(address);
    return offset == ~0u ? 0 : m_bytes[offset];
}

// The display reads two words at the first CAS. All module boundaries
// and aliases are aligned to four bytes, so decode the pair only once.
uint32_t PK11MMU::physical_pair(unsigned int address) const
{
    const unsigned offset = physical_offset(address & ~3u);
    if (offset == ~0u) return 0;
    const uint8_t *p = m_bytes + offset;
    return p[0] | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}

unsigned int PK11MMU::get_direct(unsigned int address)
{
    if (is_register(address)) return (reg(address) >> ((address & 1) * 8)) & 255;
    if (route(address, MODE_R) != ROUTE_ANSWER) return 255;
    return physical_byte(physical_address(address));
}
unsigned int PK11MMU::get_value(unsigned int address)
{
    if (is_register(address)) return get_direct(address);
    ++m_reads;
    m_last[0] = address; m_last[1] = physical_address(address);
    m_last[2] = 8; m_last[3] = get_direct(address); m_last[4] = 0;
    return m_last[3];
}
unsigned int PK11MMU::get_direct_word(unsigned int address)
{
    if (is_register(address)) return reg(address);
    return get_direct(address) | (get_direct(address + 1) << 8);
}
unsigned int PK11MMU::get_value_word(unsigned int address)
{
    if (is_register(address)) return reg(address);
    ++m_reads;
    m_last[0] = address; m_last[1] = physical_address(address);
    m_last[2] = 16; m_last[4] = 0;
    // Recheck the route at DIN, even though the mapper selected us at SYNC.
    // Both bytes of an aligned word share the same 4 KiB page and RAM bank.
    if (!(address & 1) && route(address, MODE_R) == ROUTE_ANSWER) {
        const unsigned offset = physical_offset(m_last[1]);
        m_last[3] = offset == ~0u ? 0 : (m_bytes[offset] | (m_bytes[offset + 1] << 8));
    } else m_last[3] = get_direct_word(address);
    return m_last[3];
}
void PK11MMU::write_register(unsigned int address, unsigned int value, unsigned int width)
{
    const bool user = (address & 020) != 0;
    if (!user && !halted()) { ++m_denied_hr; return; }
    const unsigned int n = (address >> 1) & 7;
    uint16_t &r = user ? m_ur[n] : m_hr[n];
    const unsigned int old = r;
    if (width == 8) {
        const unsigned int shift = (address & 1) * 8;
        r = static_cast<uint16_t>((r & ~(255u << shift)) | ((value & 255) << shift));
    } else r = static_cast<uint16_t>(value);
    ++m_register_writes;
    rebuild(user ? 0 : 1, n);
    // D37 holds EF through MMRA2/MMRA4; MMRA3 selects HR4/5 but is not
    // connected to this latch. A0 and the A5 mirror do not affect release.
    if (!user && (address & 004) == 0) { m_ef = 3; update_signals(); }
    // The device object is stable on a base/mask change. Only DIS changes
    // whether it answers; inactive-map changes need no cache invalidation.
    if (((old ^ r) & 8) && user != halted()) routes_changed();
}
void PK11MMU::write_memory(unsigned int address, unsigned int value, unsigned int width, bool force)
{
    if (route(address, MODE_W) != ROUTE_ANSWER) return;
    const unsigned int mode = force ? 0 : window(address) & 3;
    unsigned int enabled = 0;
    for (unsigned int byte = 0; byte < width / 8; ++byte) {
        const unsigned int data = (value >> (byte * 8)) & 255;
        const unsigned int mask = masks.enabled[mode][data];
        const unsigned int offset = physical_offset(physical_address(address + byte));
        // This is selective WE in the RAM array, not an extra DATI cycle.
        if (offset != ~0u) {
            if (mode == 0) m_bytes[offset] = static_cast<uint8_t>(data);
            else if (mask != 0) m_bytes[offset] = static_cast<uint8_t>((m_bytes[offset] & ~mask) | (data & mask));
        }
        enabled |= mask << (byte * 8);
    }
    if (!force) {
        ++m_writes;
        m_last[0] = address; m_last[1] = physical_address(address);
        m_last[2] = width; m_last[3] = value & (width == 8 ? 255 : 65535); m_last[4] = enabled;
    }
}
void PK11MMU::set_value(unsigned int address, unsigned int value, bool force)
{
    if (is_register(address)) write_register(address, value, 8);
    else write_memory(address, value, 8, force);
}
void PK11MMU::set_value_word(unsigned int address, unsigned int value, bool force)
{
    if (is_register(address)) write_register(address, value, 16);
    else write_memory(address, value, 16, force);
}
bool PK11MMU::debug_writable(unsigned int address) const
{
    return is_ram(address) && !(halted() && address < 0040000) && !(window(address) & 8);
}

std::vector<DeviceFieldInfo> PK11MMU::get_device_fields()
{
    std::vector<DeviceFieldInfo> f = AddressableDevice::get_device_fields();
    f.push_back({"hr", "HALT registers", false}); f.push_back({"ur", "USER registers", false});
    f.push_back({"active_map", "0 USER, 1 HALT", false});
    f.push_back({"phys_pages", "Physical 4 KiB bases: USER then HALT (page 7 is direct)", false});
    f.push_back({"bank_sizes", "Installed bytes in each module pair", false});
    f.push_back({"physical", "Physical RAM bytes, absent pairs read zero", true});
    f.push_back({"reads", "CPU RAM read strobes", false}); f.push_back({"writes", "CPU RAM write strobes", false});
    f.push_back({"register_writes", "Accepted register write strobes", false});
    f.push_back({"denied_hr", "USER writes to HR: reply without modification", false});
    f.push_back({"last", "Last CPU RAM VA, PA, width, data, enabled bits", false});
    f.push_back({"ef_pins", "EF0 then EF1, active low", false});
    f.push_back({"pb", "PPI B low nibble: EF0, EF1, INT, PC2", false});
    f.push_back({"halt_req", "Combined EF/INT/PC2/raw P2 request", false});
    f.push_back({"virq_req", "Pulled-up C3 inverted, independent of PIC", false});
    f.push_back({"captures", "New answered USER virtual address phases", false});
    f.push_back({"last_capture", "Full virtual address including original A0", false});
    f.push_back({"din", "DIN in trace: VA, data, width, reply flags", false});
    f.push_back({"dout", "DOUT in trace: VA, data, width, reply flags", false});
    f.push_back({"trace", "Rows: event,VA,data,width,flags,HALT,HR0,HR1,EF,PB,HALTreq,PC; 1 SYNC,2 DIN,3 DOUT,4 idle,5 pins,6 map", false});
    return f;
}
bool PK11MMU::get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out)
{
    out.numeric = true; out.width = 32;
    if (field == "hr" || field == "ur") {
        out.width = 16;
        for (unsigned int n = 0; n < 8; ++n) out.values.push_back(field == "hr" ? m_hr[n] : m_ur[n]);
    } else if (field == "active_map") out.values.push_back(halted() ? 1 : 0);
    else if (field == "phys_pages") {
        for (unsigned int mode = 0; mode < 2; ++mode)
            for (unsigned int n = 0; n < 16; ++n) out.values.push_back(n < 14 ? m_pages[mode][n] : 0);
    } else if (field == "bank_sizes") {
        out.values.push_back(m_size <= 0x100000 ? 0x80000 : 0x200000);
        out.values.push_back((m_size == 0x100000 || m_size == 0x400000) ? m_size / 2 : 0);
    } else if (field == "physical") {
        if (from > to || to >= 0x400000 || to - from >= 0x10000) return false;
        out.width = 8;
        for (unsigned int a = from; a <= to; ++a) out.values.push_back(physical_byte(a));
    } else if (field == "reads") out.values.push_back(m_reads);
    else if (field == "writes") out.values.push_back(m_writes);
    else if (field == "register_writes") out.values.push_back(m_register_writes);
    else if (field == "denied_hr") out.values.push_back(m_denied_hr);
    else if (field == "last") for (unsigned int v : m_last) out.values.push_back(v);
    else if (field == "ef_pins") { out.width = 1; out.values.push_back(m_ef & 1); out.values.push_back((m_ef >> 1) & 1); }
    else if (field == "pb") { out.width = 8; out.values.push_back(pb_pins()); }
    else if (field == "halt_req") out.values.push_back(i_halt.value);
    else if (field == "virq_req") out.values.push_back(i_virq.value);
    else if (field == "captures") out.values.push_back(m_captures);
    else if (field == "last_capture") { out.width = 16; out.values.push_back(m_last_capture); }
    else if (field == "din" || field == "dout") {
        const unsigned event = field == "din" ? 2 : 3;
        out.width = 16;
        for (size_t i = 0; i < m_trace.size(); i += 12)
            if (m_trace[i] == event)
                out.values.insert(out.values.end(), m_trace.begin()+i+1, m_trace.begin()+i+5);
    }
    else if (field == "trace") out.values = m_trace;
    else return AddressableDevice::get_field(field, from, to, out);
    return true;
}
std::vector<DeviceCommandInfo> PK11MMU::get_device_commands()
{
    std::vector<DeviceCommandInfo> c = AddressableDevice::get_device_commands();
    c.push_back({"trace", "trace(n): clear and record at most n functional phase events (0..4096)"});
    return c;
}
emulator::Result PK11MMU::send_command(const std::string &command, const std::string &parameters)
{
    if (command != "trace") return AddressableDevice::send_command(command, parameters);
    const unsigned int n = parameters.empty() ? 0 : parse_numeric_value(parameters);
    if (n > 4096) return emulator::Result::error(emulator::ErrorCode::BadParameters, "pk11 trace limit is 4096 events");
    m_trace.clear(); m_trace_left = n;
    m_observe_from = 0;
    return emulator::Result::ok();
}
void PK11MMU::save_state(StateWriter &w)
{
    AddressableDevice::save_state(w);
    w.array("hr", m_hr, 8); w.array("ur", m_ur, 8);
    w.n("reads", m_reads); w.n("writes", m_writes); w.n("register_writes", m_register_writes); w.n("denied_hr", m_denied_hr);
    w.array("last", m_last, 5);
    w.n("ef", m_ef); w.n("captures", m_captures); w.n("last_capture", m_last_capture);
    w.b("raw_halt", m_raw_halt); w.b("virtual_cycle", m_virtual_cycle);
}
emulator::Result PK11MMU::load_state(const StateReader &r)
{
    emulator::Result result = AddressableDevice::load_state(r);
    if (!result) return result;
    r.array("hr", m_hr, 8); r.array("ur", m_ur, 8);
    r.u("reads", m_reads); r.u("writes", m_writes); r.u("register_writes", m_register_writes); r.u("denied_hr", m_denied_hr);
    r.array("last", m_last, 5);
    r.u("ef", m_ef); r.u("captures", m_captures); r.u("last_capture", m_last_capture);
    r.b("raw_halt", m_raw_halt); r.b("virtual_cycle", m_virtual_cycle);
    if (m_ef > 3 || m_last_capture > 65535)
        return emulator::Result::error(emulator::ErrorCode::ConfigError, "pk11-mmu: invalid capture state");
    return emulator::Result::ok();
}
void PK11MMU::state_restored()
{
    // Let the first transfer settle any restored bus latches.
    m_observe_from = 0;
    if (m_ram != nullptr) m_bytes = m_ram->get_buffer();
    rebuild(); routes_changed(); update_signals();
}

ComputerDevice *create_pk11_mmu(InterfaceManager *im, EmulatorConfigDevice *cd) { return new PK11MMU(im, cd); }
