// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: Intel 8259 (КР580ВН59) programmable interrupt controller

#include <cstring>

#include "i8259.h"

#define CALLBACK_IR     1
#define CALLBACK_INTA   2

I8259::I8259(InterfaceManager *im, EmulatorConfigDevice *cd):
      AddressableDevice(im, cd)
    , i_address(this, im, 1, "address", MODE_R)
    , i_data(this, im, 8, "data", MODE_R)
    , i_ir(this, im, 8, "ir", MODE_R, CALLBACK_IR)
    , i_int(this, im, 1, "int", MODE_W)
    , i_inta(this, im, 1, "inta", MODE_R, CALLBACK_INTA)
    , i_vector(this, im, 8, "vector", MODE_W)
    , i_call(this, im, 16, "call", MODE_W)
{
    can_read = can_write = true;
    addresable_size = 2;
    init();
}

void I8259::reset(const bool cold)
{
    AddressableDevice::reset(cold);
    init();
    i_int.change(0);
}

void I8259::init()
{
    memset(&ICW, 0, sizeof(ICW));
    memset(&OCW, 0, sizeof(OCW));
    IMR = 0xFF;         // All interrupts masked
    IRR = 0;
    ISR = 0;
    icw_step = 0;
    initialized = false;
    read_isr = false;
    poll = false;
    poll_result = 0;
    poll_reads = 0;
}

int I8259::get_highest_priority(uint8_t reg)
{
    for (int i = 0; i < 8; i++) {
        if (reg & (1 << i)) return i;
    }
    return -1;
}

int I8259::pending_level()
{
    const int highest = get_highest_priority(IRR & ~IMR);
    const int in_service = get_highest_priority(ISR);
    return highest >= 0 && (in_service < 0 || highest < in_service) ? highest : -1;
}

// Poll and INTA accept the same request; only INTA drives a CPU vector.
int I8259::accept_request(int level)
{
    if (level >= 0) {
        IRR &= ~(1 << level);
        ISR |= 1 << level;
    }
    evaluate_interrupt();
    return level;
}

void I8259::evaluate_interrupt()
{
    if (!poll) i_int.change(pending_level() >= 0 ? 1 : 0);
}

unsigned int I8259::poll_value()
{
    const int level = pending_level();
    return level < 0 ? 0 : (0x80 | level);
}

unsigned int I8259::get_direct(unsigned int address)
{
    if (address & 1) return IMR;
    return poll ? poll_result : (read_isr ? ISR : IRR);
}

unsigned int I8259::get_value(unsigned int address)
{
    if (!(address & 1) && poll) {
        poll = false;
        ++poll_reads;
        const uint8_t result = poll_result;
        poll_result = 0;
        accept_request(result ? result & 7 : -1);
        return result;
    }
    return get_direct(address);
}

void I8259::set_value(const unsigned address, const unsigned value, bool force)
{
    if ((address & 1) == 0) {
        // A0=0
        if (value & 0x10) {
            // ICW1
            ICW[0] = value;
            icw_step = 1;
            initialized = false;
            IMR = 0;
            ISR = 0;
            IRR = 0;
            read_isr = false;
            poll = false;
            poll_result = 0;
            i_int.change(0);
        } else if (value & 0x08) {
            // OCW3
            OCW[2] = value;
            if (value & 0x04) {
                // Freeze the priority decision, including an empty result.
                // New edges still latch in IRR for the following poll.
                poll_result = uint8_t(poll_value());
                poll = true;
            }
            if (value & 0x02) {
                read_isr = (value & 0x01) != 0;
            }
        } else {
            // OCW2
            OCW[1] = value;
            unsigned int cmd = (value >> 5) & 0x07;
            unsigned int level = value & 0x07;
            switch (cmd) {
                case 1: // Non-specific EOI
                {
                    int highest = get_highest_priority(ISR);
                    if (highest >= 0) ISR &= ~(1 << highest);
                    break;
                }
                case 3: // Specific EOI
                    ISR &= ~(1 << level);
                    break;
                default:
                    break;
            }
            evaluate_interrupt();
        }
    } else {
        // A0=1
        if (!initialized) {
            // ICW sequence
            ICW[icw_step] = value;
            icw_step++;
            bool need_icw4 = (ICW[0] & 0x01) != 0;
            if (icw_step == 2 && !need_icw4) {
                initialized = true;
            } else if (icw_step == 3 && need_icw4) {
                initialized = true;
            } else if (icw_step > 3) {
                initialized = true;
            }
        } else {
            // OCW1: set IMR
            OCW[0] = value;
            IMR = value;
            evaluate_interrupt();
        }
    }
}

void I8259::interface_callback(MAYBE_UNUSED unsigned callback_id, const unsigned new_value, const unsigned old_value)
{
    if (callback_id == CALLBACK_IR) {
        // Detect rising edges on IR lines
        uint8_t rising = (new_value & ~old_value) & 0xFF;
        IRR |= rising;
        evaluate_interrupt();
    } else if (callback_id == CALLBACK_INTA) {
        // Interrupt acknowledge: rising edge
        if ((new_value & 1) && !(old_value & 1)) {
            const int highest = accept_request(pending_level());
            //Nobody asking any more (the request went away before the
            //acknowledge): the 8259 answers with its lowest level
            acknowledge(highest >= 0 ? highest : 7);
        }
    }
}

//What the controller puts on the bus for a level. An 8086 takes a vector
//number; an 8080 a CALL whose address is the page of ICW2 plus the level at
//an interval of 4 or 8 (ICW1 bit 2), the low bits coming from ICW1
void I8259::acknowledge(int level)
{
    const uint8_t vector = (ICW[1] & 0xF8) | level;
    i_data.change(vector);
    //data is an input of the bus side and drives nothing; the processor takes
    //the vector from this line instead
    i_vector.change(vector);

    unsigned int low;
    if (ICW[0] & 0x04)
        low = (ICW[0] & 0xE0) | (level << 2);
    else
        low = (ICW[0] & 0xC0) | (level << 3);
    i_call.change((ICW[1] << 8) | low);
}

void I8259::save_state(StateWriter &w)
{
    AddressableDevice::save_state(w);
    w.array("icw", ICW, 4);
    w.array("ocw", OCW, 3);
    w.u("imr", IMR, 8);
    w.u("irr", IRR, 8);
    w.u("isr", ISR, 8);
    w.n("icw_step", icw_step);
    w.b("initialized", initialized);
    w.b("read_isr", read_isr);
    w.b("poll", poll);
    w.u("poll_result", poll_result, 8);
    w.n("poll_reads", poll_reads);
}

emulator::Result I8259::load_state(const StateReader &r)
{
    emulator::Result res = AddressableDevice::load_state(r);
    if (!res) return res;
    r.array("icw", ICW, 4);
    r.array("ocw", OCW, 3);
    r.u("imr", IMR);
    r.u("irr", IRR);
    r.u("isr", ISR);
    r.u("icw_step", icw_step);
    r.b("initialized", initialized);
    if (icw_step > sizeof ICW || (!initialized && icw_step >= sizeof ICW))
        return emulator::Result::error(emulator::ErrorCode::ConfigError, "Invalid PIC initialization step");
    r.b("read_isr", read_isr);
    r.b("poll", poll);
    if (!r.u("poll_result", poll_result)) poll_result = poll ? uint8_t(poll_value()) : 0;
    if (poll_result && (!poll || (poll_result & 0370) != 0200))
        return emulator::Result::error(emulator::ErrorCode::ConfigError, "Invalid PIC poll state");
    r.u("poll_reads", poll_reads);
    return emulator::Result::ok();
}

std::vector<DeviceFieldInfo> I8259::get_device_fields()
{
    std::vector<DeviceFieldInfo> r = AddressableDevice::get_device_fields();
    r.push_back({"poll", "OCW3 Poll armed", false});
    r.push_back({"poll_reads", "Poll command reads", false});
    r.push_back({"int", "Interrupt output", false});
    r.push_back({"imr",         "Interrupt Mask Register",      false});
    r.push_back({"irr",         "Interrupt Request Register",   false});
    r.push_back({"isr",         "In-Service Register",          false});
    r.push_back({"initialized", "1 after the ICW sequence",     false});
    return r;
}

bool I8259::get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out)
{
    out.numeric = true;
    if (field == "poll") { out.values.push_back(poll); return true; }
    if (field == "poll_reads") { out.values.push_back(poll_reads); return true; }
    if (field == "int") { out.values.push_back(i_int.value); return true; }
    if (field == "imr")         { out.values.push_back(IMR);                return true; }
    if (field == "irr")         { out.values.push_back(IRR);                return true; }
    if (field == "isr")         { out.values.push_back(ISR);                return true; }
    if (field == "initialized") { out.values.push_back(initialized?1:0);    return true; }

    out.numeric = false;
    return AddressableDevice::get_field(field, from, to, out);
}

ComputerDevice * create_i8259(InterfaceManager *im, EmulatorConfigDevice *cd)
{
    return new I8259(im, cd);
}
