// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: Электроника МС 0585 hard disk controller (board 3.858.232, ТО5)

#include "e85_knmd.h"
#include "emulator/utils.h"

E85Knmd::E85Knmd(InterfaceManager *im, EmulatorConfigDevice *cd):
      DWController(im, cd, 0200)
    , i_irqa(this, im, 1, "irqa", MODE_W)
    , i_irqb(this, im, 1, "irqb", MODE_W)
{
    // A trimmed image can be smaller than the drive. A blank disk
    // needs at least one sector and a configured cylinder count.
    m_grows_image = true;
}

// РАП has three bits for 1-8 heads. РАССЗ bounds the sector count.
bool E85Knmd::geometry_ok() const
{
    return m_heads >= 1 && m_heads <= 8 && m_sectors >= 1 && m_sectors <= 32;
}

// Identify by image size using Xhomer DEC Pro geometry (16 or 17
// sectors, software ignores the 17th), two other vendors' RD52
// entries from DW's DEVCHR (RT-11 V5.4A-V5.7) and the 8 x 511
// 32 MB ПРОС target. Other sizes can grow to configured geometry.
bool E85Knmd::known_geometry(uint64_t size, unsigned int &heads, unsigned int &cylinders, unsigned int &sectors) const
{
    static const struct { unsigned int heads, cylinders; } drives[] = {
        {4, 153},   // RD50, 5 MB
        {4, 306},   // RD51 and МС5401, 10 MB
        {4, 615},   // RD31, 21 MB
        {5, 697},   // RD52, DW type 52C
        {8, 511},   // 32 MB for ПРОС
        {8, 512},   // RD52, 36 MB (DW type 52Q)
        {7, 645},   // RD52, DW type 52A
        {6, 820},   // RD32, 43 MB
        {8, 1024},  // RD53, 71 MB
    };
    for (unsigned int s = 16; s <= 17; s++)
        for (unsigned int i = 0; i < sizeof(drives) / sizeof(drives[0]); i++)
            if (size == (uint64_t)drives[i].heads * drives[i].cylinders * s * HddImage::SECTOR_SIZE) {
                heads = drives[i].heads;
                cylinders = drives[i].cylinders;
                sectors = s;
                return true;
            }
    return false;
}

emulator::Result E85Knmd::load_config(SystemData *sd)
{
    emulator::Result res = DWController::load_config(sd);
    if (!res) return res;
    return load_image();
}

//--------------------------- Bus -------------------------------------------//

// Address bits 1-3 select the register, bit 4 selects РСНУ (§4.6.1).
unsigned int E85Knmd::reg_of(unsigned int address) const
{
    return (address & 020) ? (unsigned int)DW_STATUS : ((address & 016) >> 1);
}

// ЗОА and ЗОБ drive slot lines A and B as levels.
void E85Knmd::request_changed(unsigned int request, bool up)
{
    Interface &line = (request == REQ_A) ? i_irqa : i_irqb;
    const unsigned int v = up ? 1 : 0;
    if (line.value != v) line.change(v);
}

// Initialize both requests low. Before initialization the lines start
// nonzero, so a later assertion would otherwise produce no edge.
void E85Knmd::bus_init()
{
    if (i_irqa.value != 0) i_irqa.change(0);
    if (i_irqb.value != 0) i_irqb.change(0);
}

ComputerDevice * create_e85_knmd(InterfaceManager *im, EmulatorConfigDevice *cd)
{
    return new E85Knmd(im, cd);
}
