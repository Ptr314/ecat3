// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: КЦГД (ДВК colour graphics display controller): video memory, registers, video output

#include <cstring>

#include "dvk_kcgd.h"
#include "emulator/utils.h"
#include "dsk_tools/core.h"

#define CALLBACK_CHAIN  1
#define CALLBACK_IAKO   2
#define CALLBACK_INIT   3

#define HIRES_BIT       (1u << 16)

#define CSR_PAGE        0000001
#define CSR_INTERLACE   0000002
#define CSR_IEB         0000040
#define CSR_IEA         0000100
#define CSR_REQA        0000200
#define CSR_REQB        0100000
#define CSR_WRITE       (CSR_PAGE | CSR_INTERLACE | CSR_IEB | CSR_IEA)

#define CTRL_INV_REQA   0100
#define CTRL_LORES      0200

#define WINDOW_END      0100000     // Video RAM window at 000000-077777
#define REG_RA_BASE     0160000
#define REG_RA_END      0164000
#define REG_PIC_BASE    0167770

//=============================== КЦГД ======================================//

KCGD::KCGD(InterfaceManager *im, EmulatorConfigDevice *cd):
      AddressableDevice(im, cd)
    , i_virq(this, im, 1, "virq", MODE_W)
    , i_vector(this, im, 16, "vector", MODE_W)
    , i_virq_in(this, im, 1, "virq_in", MODE_R, CALLBACK_CHAIN)
    , i_vector_in(this, im, 16, "vector_in", MODE_R)
    , m_irq(i_virq, i_vector)
    , i_iako(this, im, 16, "iako", MODE_R, CALLBACK_IAKO)
    , i_init(this, im, 1, "init", MODE_R, CALLBACK_INIT)
    , i_evnt(this, im, 1, "evnt", MODE_W)
{
    m_clocked = true;   // Raster scan
    can_read = true;
    can_write = true;
    addresable_size = 0200000;
    m_vram.assign(VRAM_WORDS, 0);
}

emulator::Result KCGD::load_config(SystemData *sd)
{
    emulator::Result res = AddressableDevice::load_config(sd);
    if (!res) return res;
    m_vector_a = read_confg_value(cd, "vector_a", false, (unsigned int)0300);
    m_vector_b = read_confg_value(cd, "vector_b", false, (unsigned int)0304);
    const std::string mouse = cd->get_parameter("mouse", false).value;
    m_mouse = nullptr;
    if (!mouse.empty()) {
        m_mouse = dynamic_cast<KCGDMouse*>(im->dm->get_device_by_name(mouse, false));
        if (m_mouse == nullptr)
            return emulator::Result::error(emulator::ErrorCode::ConfigError,
                "{KCGD|" + std::string(QT_TRANSLATE_NOOP("KCGD", "KCGD mouse device is expected")) + "} " + mouse);
    }
    // Build the scan tables from the D61, D62 and D63 PROM dumps (256 nibbles each).
    std::vector<uint8_t> prom[3];
    static const char * const names[3] = {"image_d61", "image_d62", "image_d63"};
    for (unsigned i = 0; i < 3; i++) {
        const std::string name = cd->get_parameter(names[i]).value;
        const std::string file = find_file_location(sd, name);
        if (file.empty())
            return emulator::Result::error(emulator::ErrorCode::FileError,
                "{KCGD|" + std::string(QT_TRANSLATE_NOOP("KCGD", "File not found")) + "} " + name);
        const std::string data = dsk_tools::utf8_read_file(file);
        if (data.size() != 256)
            return emulator::Result::error(emulator::ErrorCode::ConfigError,
                "{KCGD|" + std::string(QT_TRANSLATE_NOOP("KCGD", "A scan PROM image must be 256 bytes")) + "} " + name);
        prom[i].assign(data.begin(), data.end());
    }
    // The netlist connects D63 output V9 (bit 1) to EVNT. V9 stays high in the
    // supplied dump, so the ДВК configs select vertical sync V8 (bit 2).
    m_evnt_bit = read_confg_value(cd, "evnt_bit", false, (unsigned int)1) & 3;
    res = build_scan(prom[0], prom[1], prom[2]);
    if (!res) return res;
    // The scan logic grants the КЦГД CPU access to video RAM in time slots.
    wait_source = this;
    i_virq.change(1);
    i_evnt.change(1);
    return emulator::Result::ok();
}

// Simulate the scan half a character cell at a time (8 clocks at 30.8 MHz,
// or 2 CPU clocks). Pull-ups on the open-collector PROM outputs make an
// unselected chip read as all ones. Bit 0 of each dump nibble is pin 12
// and bit 3 is pin 9. Only this order puts the D62 line strobe (V6, pin 10)
// at the end of the line instead of keeping it high throughout the line.
// D68 and D69 latch the outputs at the end of each half-cell on U31n.
// D70 latches them at the end of each full cell on U33.
emulator::Result KCGD::build_scan(const std::vector<uint8_t> &d61, const std::vector<uint8_t> &d62,
                                  const std::vector<uint8_t> &d63)
{
    const auto fail = [this](const char * what) {
        return emulator::Result::error(emulator::ErrorCode::ConfigError,
            "{KCGD|" + std::string(what) + "} " + name);
    };

    // Count cells up to the first V6 (D62 bit 2). Latched at the end of the
    // cell, V6 resets Q1-Q7 and advances the line counter via U41.
    unsigned line = 0;
    for (unsigned q = 0; q < 128 && line == 0; q++) {
        if (d62[q * 2] & 4) return fail(QT_TRANSLATE_NOOP("KCGD", "The line ends in the middle of a character cell"));
        if (d62[q * 2 + 1] & 4) line = q + 1;
    }
    if (line == 0) return fail(QT_TRANSLATE_NOOP("KCGD", "The scan PROM never ends a line"));
    m_line_clocks = line * 4;

    // At the end of each cell D70 samples U37, the open-collector line shared
    // by D61 bit 3, the data strobe and the video RAM select signal. A high
    // sample (U1) grants the CPU access. D30 asserts RPLY on U38 at the end
    // of the first cell where D70 samples a low again.
    std::vector<bool> win(line);
    bool any = false;
    for (unsigned s = 0; s < line; s++) any |= (win[s] = (d61[s * 2 + 1] & 8) != 0);
    if (!any) return fail(QT_TRANSLATE_NOOP("KCGD", "The scan PROM gives the processor no memory window"));
    m_reply.assign(m_line_clocks, 0);
    for (unsigned t = 0; t < m_line_clocks; t++) {
        const unsigned s = t / 4;           // First cell to end after the strobe
        unsigned n = 0;
        while (!win[(s + n) % line]) n++;
        while (win[(s + n) % line]) n++;
        m_reply[t] = (uint16_t)(4 * (s + n + 1) - t);
    }

    // D59/D60 count lines on U41 and reload 061 on U45. Carry toggles D85.1
    // and U45 sets it. A rising edge on D85.1 toggles D85.2. Q16 and Q17 are
    // their respective inverted outputs. D85.1 low selects D63, addressed by
    // Q7, Q8-Q13 and Q17. At each cell end D70 latches V10 (U45, reload) and
    // the selected EVNT output from D63. Run with interlace enabled to build
    // the tables for both field parities.
    const unsigned max_steps = line * 2 * 2048;
    std::vector<uint8_t> ev(max_steps), rb(max_steps), qq(max_steps), vis(max_steps);
    std::vector<uint16_t> hp(max_steps);
    std::vector<unsigned> loads;
    unsigned q = 0, half = 0, c = 0, ff1 = 1, q17 = 0, evnt = 1;
    for (unsigned k = 0; k < max_steps && loads.size() < 3; k++) {
        hp[k] = (uint16_t)((q * 2 + half) * 2);
        const unsigned v63 = ff1 ? 0xF : (d63[((q >> 6) & 1) | ((c & 63) << 1) | (q17 << 7)] & 0xF);
        // D62 pin 11 and D63 pin 9 share the open-collector blanking line V7.
        // D69 latches V7 onto U48 for the video shift registers. High enables
        // the picture.
        vis[k] = (uint8_t)((d62[q * 2 + half] >> 1) & (v63 >> 3) & 1);
        bool load = false;
        if (half) {
            const unsigned v = v63;
            evnt = (v >> m_evnt_bit) & 1;
            const bool line_end = (q + 1 == line);
            q = line_end ? 0 : q + 1;
            if (line_end) {
                if (c == 255) {
                    c = 0;
                    ff1 ^= 1;
                    if (ff1) q17 ^= 1;
                } else c++;
            }
            if ((v & 1) == 0) {
                c = 061;
                if (!ff1) { ff1 = 1; q17 ^= 1; }
                load = true;
            }
        }
        ev[k] = (uint8_t)evnt;
        rb[k] = (uint8_t)((c >> 4) & 1);
        qq[k] = (uint8_t)q17;
        if (load) loads.push_back(k);
        half ^= 1;
    }
    if (loads.size() < 3) return fail(QT_TRANSLATE_NOOP("KCGD", "The scan PROM never ends a field"));

    // A field runs from one reload to the next. A change at the end of
    // half-cell k takes effect at CPU clock 2 * (k - a) within the field.
    for (unsigned f = 0; f < 2; f++) {
        const unsigned a = loads[f], b = loads[f + 1];
        std::vector<ScanStep> &steps = m_field[qq[a]];
        steps.clear();
        steps.push_back({0, ev[a], rb[a]});
        for (unsigned k = a + 1; k < b; k++)
            if (ev[k] != ev[k - 1] || rb[k] != rb[k - 1])
                steps.push_back({2 * (k - a), ev[k], rb[k]});
        m_field_clocks[qq[a]] = 2 * (b - a);
        if (qq[a] == 0) m_field_hpos = hp[a + 1];
        // Record the start of active video after the D69 latch. In the supplied
        // dumps it starts at half-cell 31 of 246 and spans 100 cells (100 words).
        std::vector<uint32_t> &lines = m_lines[qq[a]];
        lines.clear();
        for (unsigned k = a + 1; k <= b; k++)
            if (vis[k] && !vis[k - 1]) lines.push_back(2 * (k - a));
    }
    if (m_field[0].empty() || m_field[1].empty())
        return fail(QT_TRANSLATE_NOOP("KCGD", "The scan PROM gives no interlaced fields"));
    if (m_lines[0].size() != LINES || m_lines[1].size() != LINES)
        return fail(QT_TRANSLATE_NOOP("KCGD", "The scan PROMs do not give 240 visible lines a field"));
    return emulator::Result::ok();
}

void KCGD::scan_apply(unsigned evnt, unsigned reqb)
{
    if (i_evnt.value != evnt) i_evnt.change(evnt);
    if ((reqb != 0) != m_reqb) {
        m_reqb = reqb != 0;
        update_requests();
    }
}

// Locate m_fpos in the field tables. If apply is set, also update EVNT and REQB.
void KCGD::scan_seek(bool apply)
{
    const std::vector<ScanStep> &f = m_field[m_q17];
    unsigned i = 0;
    while (i + 1 < f.size() && f[i + 1].t <= m_fpos) i++;
    m_step = i + 1;
    const std::vector<uint32_t> &l = m_lines[m_q17];
    m_line = 0;
    while (m_line < l.size() && l[m_line] <= m_fpos) m_line++;
    if (apply) scan_apply(f[i].evnt, f[i].reqb);
}

// offset counts CPU clocks from the current scan position to the КЦГД CPU's
// data strobe. The video RAM window and data register 160002 (including its
// aliases) wait for a slot. Other registers add no delay here.
unsigned int KCGD::wait_states(unsigned int address, MAYBE_UNUSED bool write, unsigned int offset)
{
    const unsigned a = address & 0177776;
    if (a >= WINDOW_END && !(a >= REG_RA_BASE && a < REG_RA_END && (a & 2))) return 0;
    return m_reply[(m_hpos + offset) % m_line_clocks];
}

void KCGD::reset_registers()
{
    m_csr &= ~(CSR_PAGE | CSR_INTERLACE | CSR_IEB | CSR_IEA);
    m_pending_a = m_pending_b = false;
    m_line_a = m_line_b = false;
    update_irq();
}

void KCGD::reset(bool cold)
{
    AddressableDevice::reset(cold);
    if (cold) {
        std::fill(m_vram.begin(), m_vram.end(), 0);
        for (unsigned i = 0; i < 16; i++) m_palette[i] = 0;
        m_ra = 0;
        m_control = 0;
        m_out = 0;
        m_reqa = false;
        m_csr = 0;
        // Power-up starts at a field boundary. INIT leaves the scan running.
        m_q17 = 0;
        m_fpos = 0;
        m_hpos = m_field_hpos;
        m_fields = 0;
    }
    m_irq.clear();
    i_virq.change(1);
    reset_registers();
    if (cold) scan_seek(true);
}

void KCGD::clock(unsigned int counter)
{
    m_hpos = (m_hpos + counter) % m_line_clocks;
    m_fpos += counter;
    for (;;) {
        const std::vector<ScanStep> &f = m_field[m_q17];
        while (m_step < f.size() && f[m_step].t <= m_fpos) {
            scan_apply(f[m_step].evnt, f[m_step].reqb);
            m_step++;
        }
        const std::vector<uint32_t> &l = m_lines[m_q17];
        while (m_line < l.size() && l[m_line] <= m_fpos) m_line++;
        if (m_fpos < m_field_clocks[m_q17]) break;
        m_fpos -= m_field_clocks[m_q17];
        m_fields++;
        // With interlace off, D85.2 stays set (Q17 = 0).
        m_q17 = interlace() ? (m_q17 ^ 1) : 0;
        m_step = 0;
        m_line = 0;
    }
}

void KCGD::interface_callback(unsigned int callback_id, unsigned int new_value, MAYBE_UNUSED unsigned int old_value)
{
    if (callback_id == CALLBACK_INIT) {
        if (new_value & 1) reset_registers();
        return;
    }
    if (callback_id == CALLBACK_IAKO) {
        const unsigned vector = new_value & 0xFFFF;
        if (vector == 0) return;
        if (vector == m_vector_a) m_pending_a = false;
        if (vector == m_vector_b) m_pending_b = false;
    }
    update_irq();
}

void KCGD::update_irq()
{
    const unsigned own = m_pending_a ? m_vector_a : (m_pending_b ? m_vector_b : 0);
    m_irq.offer(VirqLine::chain(own, i_virq_in, i_vector_in));
}

// REQA is the latched bit 16 of the last word read through 160002 XOR
// the current value of control bit 6. The factory test KC.SAV (error 130)
// toggles bit 6 and expects REQA to change immediately.
bool KCGD::reqa() const
{
    return m_reqa != ((m_control & CTRL_INV_REQA) != 0);
}

// Latch each interrupt on the rising edge of (enabled AND asserted).
// This includes enabling A while REQA is high (KC.SAV error 132).
// IAKO clears the pending request, as does disabling the interrupt.
void KCGD::update_requests()
{
    const bool a = (m_csr & CSR_IEA) && reqa();
    const bool b = (m_csr & CSR_IEB) && m_reqb;
    if (a && !m_line_a) m_pending_a = true;
    if (b && !m_line_b) m_pending_b = true;
    if (!(m_csr & CSR_IEA)) m_pending_a = false;
    if (!(m_csr & CSR_IEB)) m_pending_b = false;
    m_line_a = a;
    m_line_b = b;
    update_irq();
}

// Even byte writes take bit 16 from control bit 7. The mask selects which
// of the low 16 bits to replace.
void KCGD::write_vram(unsigned index, unsigned value, unsigned mask)
{
    uint32_t &w = m_vram[index & (VRAM_WORDS - 1)];
    w = (w & ~mask & 0xFFFF) | (value & mask);
    if (m_control & CTRL_LORES) w |= HIRES_BIT;
}

unsigned int KCGD::get_value_word(unsigned int address)
{
    address &= 0177776;
    if (address < WINDOW_END) return m_vram[address >> 1] & 0xFFFF;
    if (address >= REG_RA_BASE && address < REG_RA_END) {
        if ((address & 2) == 0) return m_ra;
        const uint32_t w = m_vram[m_ra];
        m_reqa = ((w >> 16) & 1) != 0;
        update_requests();
        return w & 0xFFFF;
    }
    switch (address & 7) {
    case 0: return (m_csr & CSR_WRITE) | (reqa() ? CSR_REQA : 0) | (m_reqb ? CSR_REQB : 0);
    // The low byte holds the control bits. The high byte reads back the
    // palette register selected by bits 2-5 (KC.SAV errors 40-43).
    case 2: return (m_control & 0xFF) | (m_palette[(m_control >> 2) & 15] << 8);
    case 4:
        // Control bit 2 selects the mouse axis on AD08-AD11.
        return (m_mouse != nullptr) ? (m_mouse->read((m_control >> 2) & 1) << 8) : 0;
    default: return 0;
    }
}

// Byte reads by the debugger and LOG kcgd.value leave REQA and mouse.used
// untouched. LOG kcgd.value16 goes through get_value_word(), so a read of
// 160002 latches bit 16 and a read of 167774 marks the mouse as used.
unsigned KCGD::get_direct(unsigned address)
{
    unsigned w;
    const unsigned a = address & 0177776;
    if (a >= REG_RA_BASE && a < REG_RA_END && (a & 2)) w = m_vram[m_ra] & 0xFFFF;
    else if (a >= REG_RA_END && (a & 7) == 4)
        w = (m_mouse != nullptr) ? (m_mouse->value((m_control >> 2) & 1) << 8) : 0;
    else w = get_value_word(a);
    return (address & 1) ? ((w >> 8) & 0xFF) : (w & 0xFF);
}

unsigned int KCGD::get_value(unsigned int address)
{
    const unsigned w = get_value_word(address);
    return (address & 1) ? ((w >> 8) & 0xFF) : (w & 0xFF);
}

void KCGD::set_value_word(unsigned int address, unsigned int value, MAYBE_UNUSED bool force)
{
    address &= 0177776;
    value &= 0xFFFF;
    if (address < WINDOW_END) { write_vram(address >> 1, value, 0xFFFF); return; }
    if (address >= REG_RA_BASE && address < REG_RA_END) {
        if ((address & 2) == 0) m_ra = value;
        else write_vram(m_ra, value, 0xFFFF);
        return;
    }
    switch (address & 7) {
    case 0:
        m_csr = (m_csr & ~CSR_WRITE) | (value & CSR_WRITE);
        update_requests();
        if (!interlace() && m_q17 != 0) {
            m_q17 = 0;
            scan_seek(true);
        }
        break;
    case 2:
        m_out = value;
        m_control = value & 0xFF;
        m_palette[(m_control >> 2) & 15] = (value >> 8) & 0xFF;
        update_requests();
        break;
    default:
        break;
    }
}

// The debugger can write only to the video RAM window.
bool KCGD::debug_writable(unsigned int address) const
{
    return address < WINDOW_END;
}

// A byte write changes one half of the video data word. The firmware also
// writes the two halves of 167772 separately. The low byte sets the control
// bits and the high byte writes the palette register selected by those bits.
void KCGD::set_value(unsigned int address, unsigned int value, bool force)
{
    const unsigned a = address & 0177776;
    const bool high = (address & 1) != 0;
    value &= 0xFF;
    if (a < WINDOW_END) { write_vram(a >> 1, high ? (value << 8) : value, high ? 0xFF00 : 0x00FF); return; }
    if (a >= REG_RA_BASE && a < REG_RA_END) {
        if ((a & 2) == 0) m_ra = high ? ((m_ra & 0x00FF) | (value << 8)) : ((m_ra & 0xFF00) | value);
        else write_vram(m_ra, high ? (value << 8) : value, high ? 0xFF00 : 0x00FF);
        return;
    }
    if ((a & 7) == 2) {
        if (high) {
            m_out = (m_out & 0x00FF) | (value << 8);
            m_palette[(m_control >> 2) & 15] = value & 0xFF;
        } else {
            m_out = (m_out & 0xFF00) | value;
            m_control = value;
            update_requests();
        }
        return;
    }
    if ((a & 7) == 0 && !high) {
        set_value_word(a, (m_csr & 0xFF00) | value, force);
    }
}

std::vector<DeviceFieldInfo> KCGD::get_device_fields()
{
    std::vector<DeviceFieldInfo> r = AddressableDevice::get_device_fields();
    r.push_back({"ra",      "Регистр адреса видеопамяти (160000)", false});
    r.push_back({"csr",     "Регистр 167770", false});
    r.push_back({"control", "Регистр управления (младший байт 167772)", false});
    r.push_back({"palette", "Регистры палитры 0-15", false});
    r.push_back({"vram",    "Слова видеопамяти, vram(с,по), с 17-м разрядом", false});
    r.push_back({"scan",    "Развёртка: строка поля, такт строки, полукадр Q17, полей с пуска", false});
    return r;
}

bool KCGD::get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out)
{
    out.numeric = true;
    if (field == "ra")      { out.values.push_back(m_ra); return true; }
    if (field == "csr")     { out.values.push_back(get_value_word(REG_PIC_BASE)); return true; }
    if (field == "control") { out.values.push_back(m_control); return true; }
    if (field == "palette") { for (unsigned i = 0; i < 16; i++) out.values.push_back(m_palette[i]); return true; }
    if (field == "scan") {
        out.values.push_back(m_fpos / m_line_clocks);
        out.values.push_back(m_hpos);
        out.values.push_back(m_q17);
        out.values.push_back(m_fields);
        return true;
    }
    if (field == "vram") {
        out.width = 32;
        if (to < from) to = from;
        for (unsigned i = from; i <= to && i < VRAM_WORDS; i++) out.values.push_back(m_vram[i]);
        return true;
    }
    out.numeric = false;
    return AddressableDevice::get_field(field, from, to, out);
}

void KCGD::save_state(StateWriter &w)
{
    AddressableDevice::save_state(w);
    std::vector<uint8_t> lo(VRAM_WORDS * 2), hi(VRAM_WORDS / 8, 0);
    for (unsigned i = 0; i < VRAM_WORDS; i++) {
        lo[i * 2] = m_vram[i] & 0xFF;
        lo[i * 2 + 1] = (m_vram[i] >> 8) & 0xFF;
        if (m_vram[i] & HIRES_BIT) hi[i >> 3] |= (uint8_t)(1 << (i & 7));
    }
    w.hex("vram", lo.data(), lo.size(), 16);
    w.hex("vram17", hi.data(), hi.size());
    w.u("ra", m_ra);
    w.u("out", m_out);
    w.array("palette", m_palette, 16);
    w.u("csr", m_csr);
    w.b("reqa", m_reqa);
    w.b("reqb", m_reqb);
    w.b("pending_a", m_pending_a);
    w.b("pending_b", m_pending_b);
    w.b("line_a", m_line_a);
    w.b("line_b", m_line_b);
    w.n("hpos", m_hpos);
    w.n("fpos", m_fpos);
    w.n("q17", m_q17);
    w.n("fields", m_fields);
    w.u("offered", m_irq.offered());
}

emulator::Result KCGD::load_state(const StateReader &r)
{
    emulator::Result res = AddressableDevice::load_state(r);
    if (!res) return res;
    std::vector<uint8_t> lo(VRAM_WORDS * 2, 0), hi(VRAM_WORDS / 8, 0);
    if (r.hex("vram", lo.data(), lo.size(), 16)) {
        r.hex("vram17", hi.data(), hi.size());
        for (unsigned i = 0; i < VRAM_WORDS; i++)
            m_vram[i] = lo[i * 2] | (lo[i * 2 + 1] << 8) | (((hi[i >> 3] >> (i & 7)) & 1) ? HIRES_BIT : 0);
    }
    r.u("ra", m_ra);
    r.u("out", m_out);
    m_control = m_out & 0xFF;
    r.array("palette", m_palette, 16);
    r.u("csr", m_csr);
    r.b("reqa", m_reqa);
    r.b("reqb", m_reqb);
    r.b("pending_a", m_pending_a);
    r.b("pending_b", m_pending_b);
    r.b("line_a", m_line_a);
    r.b("line_b", m_line_b);
    r.u("hpos", m_hpos);
    r.u("fpos", m_fpos);
    r.u("q17", m_q17);
    r.u("fields", m_fields);
    m_hpos %= m_line_clocks;
    m_q17 &= 1;
    scan_seek(false);
    unsigned offered = 0;
    r.u("offered", offered);
    m_irq.set_offered(offered);
    return emulator::Result::ok();
}

ComputerDevice * create_kcgd(InterfaceManager *im, EmulatorConfigDevice *cd)
{
    return new KCGD(im, cd);
}

//================================ Mouse =====================================//

// Limit queued steps per axis so a sudden host movement cannot keep the
// emulated mouse moving long after the host stops.
#define KCGD_MOUSE_MAX_PENDING  64

KCGDMouse::KCGDMouse(InterfaceManager *im, EmulatorConfigDevice *cd):
      ComputerDevice(im, cd)
    , m_dx(0)
    , m_dy(0)
    , m_buttons(0)
    , m_on(true)
    , m_used(false)
{
    m_clocked = true;
    device_class = "mouse";
}

emulator::Result KCGDMouse::load_config(SystemData *sd)
{
    emulator::Result res = ComputerDevice::load_config(sd);
    if (!res) return res;
    // One step is the time between pulses from the ball. The guest needs
    // time to poll the three visible counter bits at least once every four steps.
    const unsigned us = read_confg_value(cd, "step_us", false, (unsigned int)4000);
    m_period = (unsigned)((uint64_t)m_system_clock * us / 1000000);
    if (m_period == 0) m_period = 1;
    // The mouse starts enabled by default. The toolbar button can disconnect it.
    m_on = read_confg_value(cd, "plugged", false, true);
    m_icon = str_trim(cd->get_parameter("icon", false).value);
    return emulator::Result::ok();
}

DeviceOptions KCGDMouse::get_device_options()
{
    return { mouse_switch_option(0, m_icon, m_on) };
}

// On the emulation thread, toggling the mouse discards queued steps and
// releases the buttons. The counters keep their values.
void KCGDMouse::set_device_option(unsigned option_id, unsigned value_id)
{
    if (option_id != 0) return;
    m_on = (value_id != 0);
    m_dx = 0;
    m_dy = 0;
    m_buttons = 0;
}

void KCGDMouse::reset(bool cold)
{
    ComputerDevice::reset(cold);
    if (cold) { m_x = m_y = 0; m_ticks = 0; }
    // Clicks can capture the pointer again once the guest reads the mouse.
    m_used = false;
}

void KCGDMouse::add_pending(std::atomic<int> &axis, int delta)
{
    int current = axis.load();
    int value;
    do {
        value = current + delta;
        if (value > KCGD_MOUSE_MAX_PENDING) value = KCGD_MOUSE_MAX_PENDING;
        if (value < -KCGD_MOUSE_MAX_PENDING) value = -KCGD_MOUSE_MAX_PENDING;
    } while (!axis.compare_exchange_weak(current, value));
}

void KCGDMouse::move(int dx, int dy, int buttons)
{
    if (!m_on) return;
    if (buttons >= 0) m_buttons = static_cast<unsigned>(buttons) & 3;
    if (dx != 0) add_pending(m_dx, dx);
    if (dy != 0) add_pending(m_dy, dy);
}

// The emulation thread advances each axis by at most one step per period.
void KCGDMouse::clock(unsigned int counter)
{
    m_ticks += counter;
    if (m_ticks < m_period) return;
    m_ticks -= m_period;
    if (m_ticks >= m_period) m_ticks = 0;   // Discard missed periods while idle.
    const int dx = m_dx.load(), dy = m_dy.load();
    if (dx > 0) { m_x = (m_x + 1) & 15; add_pending(m_dx, -1); }
    if (dx < 0) { m_x = (m_x - 1) & 15; add_pending(m_dx, 1); }
    if (dy > 0) { m_y = (m_y + 1) & 15; add_pending(m_dy, -1); }
    if (dy < 0) { m_y = (m_y - 1) & 15; add_pending(m_dy, 1); }
}

unsigned KCGDMouse::value(unsigned axis) const
{
    const unsigned buttons = m_buttons.load();
    if (axis == 0) return (m_x & 7) | ((buttons & 1) ? 010 : 0);
    return (m_y & 7) | ((buttons & 2) ? 010 : 0);
}

unsigned KCGDMouse::read(unsigned axis)
{
    m_used = true;
    return value(axis);
}

std::vector<DeviceFieldInfo> KCGDMouse::get_device_fields()
{
    std::vector<DeviceFieldInfo> r = ComputerDevice::get_device_fields();
    r.push_back({"x",       "Счётчик X (4 разряда, видны 3)", false});
    r.push_back({"y",       "Счётчик Y (4 разряда, видны 3)", false});
    r.push_back({"buttons", "Кнопки: разряд 0 - левая, 1 - правая", false});
    r.push_back({"pending", "Шаги, ещё не отданные счётчикам, по обеим осям", false});
    r.push_back({"plugged", "1 - мышь включена кнопкой на панели", false});
    r.push_back({"used",    "1 - КЦГД читал 167774 после сброса (щелчок захватит указатель)", false});
    return r;
}

bool KCGDMouse::get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out)
{
    out.numeric = true;
    if (field == "x")       { out.values.push_back(m_x); return true; }
    if (field == "y")       { out.values.push_back(m_y); return true; }
    if (field == "buttons") { out.values.push_back(m_buttons.load()); return true; }
    if (field == "pending") {
        const int x = m_dx.load(), y = m_dy.load();
        out.values.push_back(static_cast<unsigned>((x < 0 ? -x : x) + (y < 0 ? -y : y)));
        return true;
    }
    if (field == "plugged") { out.values.push_back(m_on ? 1 : 0); return true; }
    if (field == "used")    { out.values.push_back(m_used ? 1 : 0); return true; }
    out.numeric = false;
    return ComputerDevice::get_field(field, from, to, out);
}

// Pending steps and button states are host input. Omit them from snapshots.
void KCGDMouse::save_state(StateWriter &w)
{
    ComputerDevice::save_state(w);
    w.u("x", m_x);
    w.u("y", m_y);
    w.n("ticks", m_ticks);
}

emulator::Result KCGDMouse::load_state(const StateReader &r)
{
    emulator::Result res = ComputerDevice::load_state(r);
    if (!res) return res;
    r.u("x", m_x);
    r.u("y", m_y);
    r.u("ticks", m_ticks);
    m_dx = 0;
    m_dy = 0;
    m_buttons = 0;
    return emulator::Result::ok();
}

ComputerDevice * create_kcgd_mouse(InterfaceManager *im, EmulatorConfigDevice *cd)
{
    return new KCGDMouse(im, cd);
}

//=========================== Display =======================================//

#define KCGD_WIDTH      800
#define KCGD_HEIGHT     480
#define KCGD_LINE_WORDS 100
#define KCGD_TABLE_0    (015574 >> 1)
#define KCGD_TABLE_1    (005574 >> 1)
#define KCGD_FONT_SIZE  (256 * 10)

KCGDDisplay::KCGDDisplay(InterfaceManager *im, EmulatorConfigDevice *cd):
      GenericDisplay(im, cd)
{
    m_clocked = true;
    sx = KCGD_WIDTH;
    sy = KCGD_HEIGHT / 2;
}

emulator::Result KCGDDisplay::load_config(SystemData *sd)
{
    emulator::Result res = GenericDisplay::load_config(sd);
    if (!res) return res;

    m_kcgd = dynamic_cast<KCGD*>(im->dm->get_device_by_name(cd->get_parameter("kcgd").value, false));
    if (m_kcgd == nullptr)
        return emulator::Result::error(emulator::ErrorCode::ConfigError,
            "{KCGDDisplay|" + std::string(QT_TRANSLATE_NOOP("KCGDDisplay", "KCGD device is expected")) + "} " + name);

    // The text field uses 256 glyphs of 8 x 10 pixels starting at font_offset in ROM.
    const std::string font = cd->get_parameter("font", false).value;
    if (!font.empty()) {
        m_font_rom = dynamic_cast<Memory*>(im->dm->get_device_by_name(font, false));
        if (m_font_rom == nullptr)
            return emulator::Result::error(emulator::ErrorCode::ConfigError,
                "{KCGDDisplay|" + std::string(QT_TRANSLATE_NOOP("KCGDDisplay", "Character generator device is expected")) + "} " + font);
        m_font_offset = read_confg_value(cd, "font_offset", false, (unsigned int)012236);
        m_font_column = read_confg_value(cd, "font_column", false, (unsigned int)2);
        // The firmware's КОИ-7 Н0 table maps codes 040-0177 to glyph indices.
        m_font_map_offset = read_confg_value(cd, "font_map", false, (unsigned int)017236);
        // The КОИ-7 Н1 table maps Cyrillic codes 0100-0177 to glyph indices.
        m_font_map_h1_offset = read_confg_value(cd, "font_map_h1", false, (unsigned int)017576);
    }

    // The letters R, G and B specify the channel order on U55, U56 and U57.
    const std::string rgb = str_tolower(read_confg_value(cd, "rgb", false, std::string("rgb")));
    if (rgb.size() != 3)
        return emulator::Result::error(emulator::ErrorCode::ConfigError,
            "{KCGDDisplay|" + std::string(QT_TRANSLATE_NOOP("KCGDDisplay", "Incorrect parameters for")) + "} rgb");
    for (unsigned i = 0; i < 3; i++) {
        const char c = rgb[i];
        m_channel[i] = (c == 'r') ? 0 : (c == 'g') ? 1 : 2;
    }

    return emulator::Result::ok();
}

void KCGDDisplay::reset(bool cold)
{
    GenericDisplay::reset(cold);
    // KCGD precedes the display and has already reset. Resume at the beam position.
    m_field = m_kcgd->fields();
    m_half = m_kcgd->half_frame();
    m_drawn = m_kcgd->lines_passed();
}

// Read the font and code tables on each request for text. A ROM declared
// after the display has yet to load its image when the display runs
// load_config(). The machine's ROM selector can also change the firmware
// after reset. get_direct() reads the ROM without issuing CPU bus cycles.
void KCGDDisplay::load_font() const
{
    m_font.assign(KCGD_FONT_SIZE, 0);
    for (unsigned c = 0; c < 96; c++) m_font_map[c] = (uint8_t)(c + 040);
    if (m_font_rom != nullptr) {
        for (unsigned i = 0; i < KCGD_FONT_SIZE; i++)
            m_font[i] = m_font_rom->get_direct(m_font_offset + i) & 0xFF;
        for (unsigned c = 0; c < 96; c++)
            m_font_map[c] = m_font_rom->get_direct(m_font_map_offset + c) & 0xFF;
        for (unsigned c = 0; c < 64; c++)
            m_font_map_h1[c] = m_font_rom->get_direct(m_font_map_h1_offset + c) & 0xFF;
    }
}

// Each channel's two-bit DAC produces levels 0, 85, 170 and 255.
void KCGDDisplay::set_renderer(VideoRenderer &vr)
{
    GenericDisplay::set_renderer(vr);
    uint8_t table[64][3];
    for (unsigned v = 0; v < 64; v++)
        for (unsigned ch = 0; ch < 3; ch++)
            table[v][m_channel[ch]] = (uint8_t)(85 * ((v >> (ch * 2)) & 3));
    vr.FillRGB(table, m_colors, 64);
    m_surface_lines = (unsigned)vr.height();
}

// Without interlace each pair of raster lines shares one line table entry.
// Use a 240-row surface because window height follows surface height. Doubling
// the rows made the ДВК-4 window nearly twice as tall as those of other machines
// at the same scale. Only interlace needs 480 distinct rows. As on the БК, the
// render thread handles the mode change here.
void KCGDDisplay::get_screen_constraints(unsigned int * sx, unsigned int * sy)
{
    const unsigned lines = (m_kcgd != nullptr && m_kcgd->interlace()) ? KCGD_HEIGHT : KCGD_HEIGHT / 2;
    if (lines != this->sy) {
        lock_surface();
        this->sy = lines;
        screen_valid = false;
        unlock_surface();
    }
    *sx = this->sx;
    *sy = this->sy;
}

void KCGDDisplay::clock(MAYBE_UNUSED unsigned int counter)
{
    if (m_kcgd->lines_passed() != m_drawn || m_kcgd->fields() != m_field) follow_scan();
}

// Draw the lines the beam has reached. If one clock() call crosses the field
// boundary with lines still pending, finish them with the same video data.
// Only a long CPU step can span the nearly 26 line periods from the start of
// the last visible line to the field reload.
void KCGDDisplay::follow_scan()
{
    if (m_kcgd->fields() != m_field) {
        if (m_drawn < KCGD::LINES) {
            while (m_drawn < KCGD::LINES) render_line(m_drawn++, m_half);
            was_updated = true;
            frame_complete();
        }
        m_field = m_kcgd->fields();
        m_half = m_kcgd->half_frame();
        m_drawn = 0;
    }
    const unsigned to = m_kcgd->lines_passed();
    if (to <= m_drawn) return;
    // Turning off interlace during field 1 switches KCGD to field 0 immediately.
    m_half = m_kcgd->half_frame();
    while (m_drawn < to) render_line(m_drawn++, m_half);
    // The frame is complete as soon as the beam draws the last visible line.
    if (m_drawn == KCGD::LINES) {
        was_updated = true;
        frame_complete();
    }
}

// Draw visible line v. With interlace, half (Q17) selects the even or odd
// rows of a 480-row surface. Without interlace the even raster lines in
// the table fill a 240-row surface. Skip the line if the render thread
// has yet to resize the surface after a mode change. render_all() will
// paint the new surface in full.
void KCGDDisplay::render_line(unsigned v, unsigned half)
{
    compat_lock_guard guard(m_surface_mutex);
    if (!has_valid_renderer() || render_pixels == nullptr) return;
    if ((int)(KCGD_WIDTH * 4) > line_bytes) return;
    const bool interlace = m_kcgd->interlace();
    if (m_surface_lines != (interlace ? KCGD_HEIGHT : KCGD_HEIGHT / 2)) return;
    const unsigned y = interlace ? 2 * v + (half & 1) : v;
    // Sample the six DAC bits of each palette entry as the beam reaches
    // the line. The read-only palette() accessor leaves the CPU's register
    // selection in 167772 intact.
    uint32_t pal[16];
    for (unsigned i = 0; i < 16; i++) pal[i] = m_colors[m_kcgd->palette(i)];
    draw_row(reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(render_pixels) + y * line_bytes),
             interlace ? y : 2 * v, pal);
    // Keep render_all() from repainting the beam's work with a single
    // palette (see BKDisplay::render_line()).
    screen_valid = true;
}

// The display reads the КЦГД's own video RAM via vram(). Each indexed read
// returns all 17 bits, including the pixel format bit, and saves a mapper
// lookup for each of the 100 words per line. A CPU read returns only 16 data
// bits and reading through 160002 would also update the REQA latch.
//
// The line table runs backwards. Look up the starting video RAM word address
// for raster line y on the selected page.
unsigned KCGDDisplay::line_address(unsigned y) const
{
    const unsigned table = m_kcgd->page() ? KCGD_TABLE_1 : KCGD_TABLE_0;
    const unsigned row = m_kcgd->interlace() ? y : (y & ~1u);
    return m_kcgd->vram(table + (KCGD_HEIGHT - 1) - row) & 0xFFFF;
}

// render_line() follows the beam. Paint the whole surface here only if the
// beam has yet to draw on it (first frame, resize or snapshot restore), so
// the picture appears even when the CPU is stopped. As on the БК, ignore
// forced repaints once the beam has drawn. Applying the current palette to
// the whole frame would erase colour bands. validate() holds the surface lock.
void KCGDDisplay::render_all(MAYBE_UNUSED bool force_render)
{
    if (!screen_valid && m_kcgd != nullptr && render_pixels != nullptr) {
        uint32_t pal[16];
        for (unsigned i = 0; i < 16; i++) pal[i] = m_colors[m_kcgd->palette(i)];
        // Use the actual surface height. After a mode change sy can already
        // describe the new mode while the window still has the old surface.
        const unsigned lines = (m_surface_lines < KCGD_HEIGHT) ? m_surface_lines : KCGD_HEIGHT;
        const unsigned step = (lines == KCGD_HEIGHT) ? 1 : 2;
        for (unsigned y = 0; y < lines; y++)
            draw_row(reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(render_pixels) + y * line_bytes),
                     y * step, pal);
    }
    screen_valid = true;
    was_updated = true;
}

// Draw raster line row (0-479) into p. Each of the 100 words gives eight
// output pixels, either eight 2-bit pixels or four doubled 4-bit pixels.
void KCGDDisplay::draw_row(uint32_t * p, unsigned row, const uint32_t * pal) const
{
    unsigned a = line_address(row);
    for (unsigned i = 0; i < KCGD_LINE_WORDS; i++) {
        const uint32_t w = m_kcgd->vram(a++);
        if (w & HIRES_BIT) {
            for (int s = 12; s >= 0; s -= 4) {
                const uint32_t c = pal[(w >> s) & 15];
                *p++ = c;
                *p++ = c;
            }
        } else {
            for (int s = 14; s >= 0; s -= 2) *p++ = pal[5 * ((w >> s) & 3)];
        }
    }
}

// Return the palette index at x on the raster line starting at word a.
unsigned KCGDDisplay::pixel(unsigned a, unsigned x) const
{
    const uint32_t w = m_kcgd->vram(a + x / 8);
    if (w & HIRES_BIT) return (w >> (12 - 4 * ((x % 8) / 2))) & 15;
    return 5 * ((w >> (14 - 2 * (x % 8))) & 3);
}

// Scripts can compare the screen as text in place of a screenshot. Each row
// has 80 cells of 10 x 10 pixels (four cells per five words). Match the 8 x 10
// glyph starting at font_column against the firmware font. Use the line table
// for all ten scan lines in a character row (every other raster line) so that
// scrolling via the table preserves the text. A blank glyph gives a space
// and an unknown glyph a dot.
std::string KCGDDisplay::screen_text() const
{
    load_font();
    std::string text;
    for (unsigned row = 0; row < 24; row++) {
        unsigned lines[10];
        for (unsigned k = 0; k < 10; k++) lines[k] = line_address((row * 10 + k) * 2);
        std::string s;
        for (unsigned col = 0; col < 80; col++) {
            uint8_t glyph[10];
            bool empty = true;
            for (unsigned k = 0; k < 10; k++) {
                uint8_t b = 0;
                for (unsigned i = 0; i < 8; i++)
                    if (pixel(lines[k], col * 10 + m_font_column + i) != 0) b |= (uint8_t)(0x80 >> i);
                glyph[k] = b;
                if (b) empty = false;
            }
            char c = ' ';
            if (!empty) {
                c = '.';
                // Try Latin (Н0) first. As in the КСМ text field, report
                // Cyrillic (Н1) as the Latin character with the same КОИ-7 code.
                for (unsigned ch = 041; ch < 0177 && c == '.'; ch++)
                    if (memcmp(&m_font[m_font_map[ch - 040] * 10], glyph, 10) == 0) c = (char)ch;
                for (unsigned ch = 0100; ch < 0177 && c == '.'; ch++)
                    if (memcmp(&m_font[m_font_map_h1[ch - 0100] * 10], glyph, 10) == 0) c = (char)ch;
            }
            s += c;
        }
        while (!s.empty() && s.back() == ' ') s.pop_back();
        text += "\n" + s;
    }
    return text;
}

std::vector<DeviceFieldInfo> KCGDDisplay::get_device_fields()
{
    std::vector<DeviceFieldInfo> r = GenericDisplay::get_device_fields();
    r.push_back({"frame", "Полей развёртки с пуска", false});
    r.push_back({"text",  "Текст экрана, 24 строки по 80 знаков (по шрифту прошивки)", false});
    return r;
}

bool KCGDDisplay::get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out)
{
    if (field == "frame") {
        out.numeric = true;
        out.values.push_back(m_kcgd->fields());
        return true;
    }
    if (field == "text") {
        out.numeric = false;
        out.text = screen_text();
        return true;
    }
    return GenericDisplay::get_field(field, from, to, out);
}

// Resume at the restored KCGD scan position. The render thread handles
// the full repaint.
void KCGDDisplay::state_restored()
{
    GenericDisplay::state_restored();
    m_field = m_kcgd->fields();
    m_half = m_kcgd->half_frame();
    m_drawn = m_kcgd->lines_passed();
}

ComputerDevice * create_kcgd_display(InterfaceManager *im, EmulatorConfigDevice *cd)
{
    return new KCGDDisplay(im, cd);
}
