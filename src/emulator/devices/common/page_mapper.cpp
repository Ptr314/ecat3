// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2025 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: RAM pages memory manager device

#include <algorithm>

#include "page_mapper.h"
#include "emulator/utils.h"


PageMapper::PageMapper(InterfaceManager *im, EmulatorConfigDevice *cd):
      AddressableDevice(im, cd)
    , i_page(this, im, 8, "page", MODE_R)
    , i_segment(this, im, 8, "segment", MODE_R)
{
}

static emulator::Result page_error(const char *message, const std::string &detail)
{
    return emulator::Result::error(emulator::ErrorCode::ConfigError,
        "{PageMapper|" + std::string(message) + "} " + detail);
}

emulator::Result PageMapper::load_config(SystemData *sd)
{
    emulator::Result res = ComputerDevice::load_config(sd);
    if (!res) return res;

    const auto count = cd->get_parameter("pages", false);
    PagesCount = count.name.empty() ? 0 : parse_numeric_value(count.value);
    if (!count.name.empty() && (PagesCount == 0 || PagesCount > pages.size()))
        return page_error(QT_TRANSLATE_NOOP("PageMapper", "Page count must be between 1 and 32"),
                          name + ":pages = " + count.value);

    pages.fill(nullptr);
    for (const auto &parameter : cd->parameters) {
        if (parameter.name != "@page") continue;
        const auto &range = parameter.left_range;
        if (range.size() < 3 || range.back() != ']')
            return page_error(QT_TRANSLATE_NOOP("PageMapper", "Expected a page index in brackets"),
                              name + ":" + parameter.key());

        const unsigned index = parse_numeric_value(range.substr(1, range.size() - 2));
        if (index >= pages.size())
            return page_error(QT_TRANSLATE_NOOP("PageMapper", "Page index must be between 0 and 31"),
                              name + ":" + parameter.key());

        auto *memory = dynamic_cast<Memory *>(im->dm->get_device_by_name(parameter.value, false));
        if (!memory)
            return page_error(QT_TRANSLATE_NOOP("PageMapper", "Expected a memory device"),
                              name + ":" + parameter.key() + " = " + parameter.value);

        pages[index] = memory;
        PagesCount = std::max(PagesCount, index + 1);
    }

    // Decode every bit of the highest index. Unpopulated slots stay open.
    PageMask = 0;
    while (PageMask + 1 < PagesCount)
        PageMask = (PageMask << 1) | 1;

    const auto frame = cd->get_parameter("frame", false);
    m_single_frame = frame.name.empty();
    Frame = m_single_frame ? 0 : parse_numeric_value(frame.value);
    if (!m_single_frame && (Frame == 0 || (Frame & (Frame - 1)) != 0))
        return page_error(QT_TRANSLATE_NOOP("PageMapper", "Window size must be a positive power of two"),
                          name + ":frame = " + frame.value);

    return emulator::Result::ok();
}

emulator::Result PageMapper::wiring_complete()
{
    // A target declared after the mapper acquires its size in load_config().
    unsigned page_size = 0;
    for (auto *memory : pages) {
        if (!memory) continue;
        const unsigned size = memory->get_size();
        if (!size)
            return page_error(QT_TRANSLATE_NOOP("PageMapper", "Empty memory device"), name + ": " + memory->name);
        if (!m_single_frame) {
            // A single segment mask serves all banks on the 8-bit selector.
            if (size < Frame || (size & (size - 1)) != 0 || size / Frame > 256)
                return page_error(QT_TRANSLATE_NOOP("PageMapper", "Page must hold a power of two windows (1 to 256)"),
                                  name + ": " + memory->name + ", frame = " + std::to_string(Frame));
            if (page_size && size != page_size)
                return page_error(QT_TRANSLATE_NOOP("PageMapper", "Segmented pages must have the same size"),
                                  name + ": " + memory->name);
        }
        page_size = size;
    }
    if (!page_size)
        return page_error(QT_TRANSLATE_NOOP("PageMapper", "No memory pages configured"), name);

    if (m_single_frame) Frame = page_size;
    SegmentMask = page_size / Frame - 1;
    address_mask = Frame - 1;
    return emulator::Result::ok();
}

unsigned int PageMapper::get_value(const unsigned address)
{
    auto device = pages[i_page.value & PageMask];
    if (device) {
        if (m_single_frame) return device->get_value(address);
        const unsigned address_on_device = (i_segment.value & SegmentMask)*Frame + (address & address_mask);
        return device->get_value(address_on_device);
    }
    return _FFFF;
}

void PageMapper::set_value(const unsigned address, const unsigned value, bool force)
{
    auto device = pages[i_page.value & PageMask];
    if (device) {
        if (m_single_frame)
            device->set_value(address, value);
        else {
            const unsigned address_on_device = (i_segment.value & SegmentMask)*Frame + (address & address_mask);
            device->set_value(address_on_device, value);
        }
    }
}

void PageMapper::save_state(StateWriter &w)
{
    AddressableDevice::save_state(w);
    //The window size. The page in view comes back with the page line, the
    //rest is the map itself
    w.u("frame", Frame, 16);
}

emulator::Result PageMapper::load_state(const StateReader &r)
{
    emulator::Result res = AddressableDevice::load_state(r);
    if (!res) return res;
    r.u("frame", Frame);
    return emulator::Result::ok();
}

std::vector<DeviceFieldInfo> PageMapper::get_device_fields()
{
    std::vector<DeviceFieldInfo> r = AddressableDevice::get_device_fields();
    r.push_back({"page",    "Index of the page the window currently shows",     false});
    r.push_back({"device",  "Name of the memory device behind the window",      false});
    r.push_back({"segment", "Segment of that device, for a windowed page",      false});
    r.push_back({"pages",   "Number of pages that can be selected",             false});
    r.push_back({"frame",   "Window size in bytes, 0 when a whole page is mapped", false});
    r.push_back({"map",     "Every page index and the device it selects",       false});
    return r;
}

bool PageMapper::get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out)
{
    const unsigned int page = i_page.value & PageMask;

    if (field == "page")
    {
        out.numeric = true;
        out.values.push_back(page);
        return true;
    }

    //The one that answers "which bank is in the window right now", which is the
    //question a paging problem always comes down to
    if (field == "device")
    {
        out.numeric = false;
        out.text = (pages[page] != nullptr) ? pages[page]->name : std::string("-");
        return true;
    }

    if (field == "segment")
    {
        out.numeric = true;
        out.values.push_back(m_single_frame ? 0 : (i_segment.value & SegmentMask));
        return true;
    }

    if (field == "pages")
    {
        out.numeric = true;
        out.values.push_back(PagesCount);
        return true;
    }

    if (field == "frame")
    {
        out.numeric = true;
        out.width = 16;
        out.values.push_back(m_single_frame ? 0 : Frame);
        return true;
    }

    if (field == "map")
    {
        out.numeric = false;
        for (unsigned int i = 0; i < PagesCount; i++)
        {
            if (!out.text.empty()) out.text += "\n";
            out.text += "        " + std::to_string(i) + " -> "
                      + ((pages[i] != nullptr) ? pages[i]->name : std::string("-"))
                      + ((i == page) ? "  <- current" : "");
        }
        return true;
    }

    return AddressableDevice::get_field(field, from, to, out);
}

ComputerDevice * create_page_mapper(InterfaceManager *im, EmulatorConfigDevice *cd)
{
    return new PageMapper(im, cd);
}
