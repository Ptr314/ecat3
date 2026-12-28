// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: ДВК DW hard disk controller (КЗД 3.057.316)

#include "dvk_dw.h"
#include "emulator/utils.h"

#define SI_IE           0000100

#define CALLBACK_CHAIN  1
#define CALLBACK_IAKO   2

DVKDW::DVKDW(InterfaceManager *im, EmulatorConfigDevice *cd):
      DWController(im, cd, 040)
    , i_virq(this, im, 1, "virq", MODE_W)
    , i_vector(this, im, 16, "vector", MODE_W)
    , i_virq_in(this, im, 1, "virq_in", MODE_R, CALLBACK_CHAIN)
    , i_vector_in(this, im, 16, "vector_in", MODE_R)
    , m_irq(i_virq, i_vector)
    , i_iako(this, im, 16, "iako", MODE_R, CALLBACK_IAKO)
{
}

// Three head bits, up to 16 sectors per track
bool DVKDW::geometry_ok() const
{
    return m_heads >= 1 && m_heads <= 8 && m_sectors >= 1 && m_sectors <= 16;
}

// Sector n occupies block n - 1 within
// its image track. Sector zero is last.
bool DVKDW::image_sector(unsigned int id, unsigned int &index) const
{
    if (id >= m_sectors) return false;
    index = (id + m_sectors - 1) % m_sectors;
    return true;
}

emulator::Result DVKDW::load_config(SystemData *sd)
{
    emulator::Result res = DWController::load_config(sd);
    if (!res) return res;
    m_vector = read_confg_value(cd, "vector", false, (unsigned int)0300);
    return load_image();
}

void DVKDW::reset(bool cold)
{
    m_irq.clear();
    DWController::reset(cold);
}

//--------------------------- Bus -------------------------------------------//

unsigned int DVKDW::reg_of(unsigned int address) const
{
    const unsigned int reg = (address >> 1) & 017;
    return (reg <= DW_STATUS) ? reg : (unsigned int)DW_NONE;
}

// Level request while enabled and either ЗОА or ЗОБ is set
void DVKDW::update_irq()
{
    const bool request = m_ie && (m_status & (ST_DONE | ST_DRQ1)) != 0;
    m_irq.offer(VirqLine::chain(request ? m_vector : 0, i_virq_in, i_vector_in));
}

void DVKDW::request_changed(MAYBE_UNUSED unsigned int request, MAYBE_UNUSED bool up)
{
    update_irq();
}

void DVKDW::bus_init()
{
    m_ie = false;
    update_irq();
}

// Only reset and enable are writable (Alex_K). Enabling with ЗОА
// or ЗОБ set interrupts immediately. Writing 10 triggers reset
// next (DWController), clearing enable even if written together.
void DVKDW::status_written(unsigned int value)
{
    m_ie = (value & SI_IE) != 0;
    update_irq();
}

void DVKDW::interface_callback(unsigned int callback_id, unsigned int new_value, unsigned int old_value)
{
    if (callback_id == CALLBACK_IAKO) {
        // Acknowledgement leaves the request asserted. The CPU
        // forgets the line on acceptance, so offer it again.
        // A handler accessing registers to clear ЗОА and ЗОБ withdraws
        // it. Otherwise the interrupt repeats as on hardware.
        if ((new_value & 0xFFFF) == m_vector && m_vector != 0) m_irq.clear();
        update_irq();
        return;
    }
    if (callback_id == CALLBACK_CHAIN) {
        update_irq();
        return;
    }
    DWController::interface_callback(callback_id, new_value, old_value);
}

//--------------------------- Fields and snapshot ---------------------------//

std::vector<DeviceFieldInfo> DVKDW::get_device_fields()
{
    std::vector<DeviceFieldInfo> r = DWController::get_device_fields();
    r.push_back({"si", "Регистр SI (174020) - то же, что status", false});
    r.push_back({"ie", "1, когда прерывания разрешены (разряд 100 SI; программа его не читает)", false});
    return r;
}

bool DVKDW::get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out)
{
    if (field == "ie") {
        out.numeric = true;
        out.width = 1;
        out.values.push_back(m_ie ? 1 : 0);
        return true;
    }
    return DWController::get_field(field == "si" ? std::string("status") : field, from, to, out);
}

void DVKDW::save_state(StateWriter &w)
{
    DWController::save_state(w);
    // Save si as РСНУ including enable at its old readable position.
    w.u("si", read_reg(DW_STATUS, true) | (m_ie ? SI_IE : 0));
    w.u("offered", m_irq.offered());
}

emulator::Result DVKDW::load_state(const StateReader &r)
{
    const emulator::Result res = DWController::load_state(r);
    if (!res) return res;

    unsigned int si = 0;
    r.u("si", si);
    m_ie = (si & SI_IE) != 0;
    // Derive the request from enable and РСНУ. Ignore old drqa/drqb latches.
    unsigned int offered = 0;
    r.u("offered", offered);
    m_irq.set_offered(offered);

    // Before sharing firmware with e85-knmd, snapshots kept РСНУ only in si,
    // two buffer counters, format as a write flag and different event IDs.
    unsigned int status = 0;
    if (!r.u("status", status)) {
        m_status = si & (ST_DONE | ST_DRQ1 | ST_BUSY);
        unsigned int count_read = 0, count_write = 0;
        bool format = false;
        r.u("count_read", count_read);
        r.u("count_write", count_write);
        r.b("format", format);
        if (m_op == OP_WRITE && format) m_op = OP_FORMAT;
        // Resume whichever of the two old ring pointers was advancing.
        const unsigned int count = (m_op == OP_READ || (m_op == OP_NONE && count_read != 0))
                                   ? count_read : count_write;
        set_buffer_position((count > 256) ? 0 : count);
        switch (pending_event()) {
        case 1: adopt_word_event(); break;
        // Reset and restore 020 finish alike.
        case 2: set_pending_event(EV_INIT); break;
        // Disk read or write underway, no buffer transfer pending
        case 3: set_pending_event(EV_READ); m_op = OP_NONE; break;
        case 4: set_pending_event(format ? EV_FORMAT : EV_WRITE); m_op = OP_NONE; break;
        default: break;
        }
    }
    return emulator::Result::ok();
}

ComputerDevice * create_dvk_dw(InterfaceManager *im, EmulatorConfigDevice *cd)
{
    return new DVKDW(im, cd);
}
