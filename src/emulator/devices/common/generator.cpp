// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2025 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: Wave generator, source

#include "generator.h"
#include "emulator/utils.h"

Generator::Generator(InterfaceManager *im, EmulatorConfigDevice *cd):
      ComputerDevice(im, cd)
    , pulse_stored(0)
    , in_pulse(false)
    , enabled(true)
    , i_out(this, im, 1, "out", MODE_W)
    , i_enable(this, im, 1, "enable", MODE_R, 1)
    , i_trigger(this, im, 1, "trigger", MODE_R, 2)
    , triggered(false)
    , m_pulses(0)
{
    m_clocked = true;   //system_clock() is overridden here
}

emulator::Result Generator::load_config(SystemData *sd)
{
    emulator::Result res = ComputerDevice::load_config(sd);
    if (!res) return res;

    std::string lens = cd->get_parameter("length", false).value;
    if (lens.empty())
        pulse_counts = 1;
    else
        pulse_counts = parse_numeric_value(lens);

    std::string pol = str_tolower(cd->get_parameter("polarity", false).value);
    if (pol.empty() || pol == "positive" || pol == "pos" || pol == "p" || pol == "1")
        positive = true;
    else
        if (pol == "negative" || pol == "neg" || pol == "n" || pol == "0")
            positive = false;
        else
            return emulator::Result::error(emulator::ErrorCode::ConfigError, "{ComputerDevice|" + std::string(QT_TRANSLATE_NOOP("ComputerDevice", "Incorrect polarity for")) + "} " + this->name);

    return emulator::Result::ok();
}

emulator::Result Generator::wiring_complete()
{
    triggered = i_trigger.connected_bits() != 0;
    enabled = (i_enable.value & 1) != 0;
    total_counts = 0;
    if (!triggered) {
        const unsigned freq = read_confg_value(cd, "frequency", false, 0u);
        if (!freq || freq > m_system_clock)
            return emulator::Result::error(emulator::ErrorCode::ConfigError, "Invalid generator frequency");
        total_counts = m_system_clock / freq;
    }
    if (!pulse_counts)
        return emulator::Result::error(emulator::ErrorCode::ConfigError, "Invalid generator length");
    i_out.change(positive ? 0 : 1);
    return emulator::Result::ok();
}

void Generator::interface_callback(unsigned int callback_id, unsigned int new_value, unsigned int old_value)
{
    if (callback_id == 1)
    {
        enabled = (new_value & 1) > 0;
        return;
    }

    //Фронт входа запуска: выдать импульс, если разрешено
    if (((new_value & 1) != 0) && ((old_value & 1) == 0) && enabled)
    {
        in_pulse = true;
        pulse_stored = 0;
        m_pulses++;
        i_out.change(positive?1:0);
    }
}

void Generator::system_clock(unsigned int counter)
{
    // A single CPU step can contain multiple pulses. Visit both edges
    // in order and carry the remainder into the next call.
    while (counter) {
        unsigned step = counter;
        if (!triggered) step = std::min(step, total_counts - clock_stored);
        if (in_pulse) step = std::min(step, pulse_counts - pulse_stored);
        counter -= step;
        if (in_pulse && (pulse_stored += step) == pulse_counts) {
            in_pulse = false;
            i_out.change(positive ? 0 : 1);
        }
        if (!triggered && (clock_stored += step) == total_counts) {
            clock_stored = 0;
            if (enabled) {
                in_pulse = true;
                pulse_stored = 0;
                ++m_pulses;
                i_out.change(positive ? 1 : 0);
            }
        }
    }
}

void Generator::save_state(StateWriter &w)
{
    ComputerDevice::save_state(w);
    w.n("pulse_stored", pulse_stored);
    w.b("in_pulse", in_pulse);
    w.b("enabled", enabled);
    w.n64("pulses", m_pulses);
}

emulator::Result Generator::load_state(const StateReader &r)
{
    emulator::Result res = ComputerDevice::load_state(r);
    if (!res) return res;
    r.u("pulse_stored", pulse_stored);
    r.b("in_pulse", in_pulse);
    r.b("enabled", enabled);
    r.n64("pulses", m_pulses);
    if (!triggered) clock_stored %= total_counts;
    if (in_pulse && pulse_stored >= pulse_counts)
        return emulator::Result::error(emulator::ErrorCode::ConfigError, "Invalid generator phase");
    return emulator::Result::ok();
}

std::vector<DeviceFieldInfo> Generator::get_device_fields()
{
    std::vector<DeviceFieldInfo> r = ComputerDevice::get_device_fields();
    r.push_back({"enabled", "1 if the generator is running",    false});
    r.push_back({"out",     "Current level of the output",      false});
    r.push_back({"period",  "Period, in system clock counts",   false});
    r.push_back({"pulses",  "Pulses emitted since start",       false});
    return r;
}

bool Generator::get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out)
{
    out.numeric = true;
    if (field == "enabled") { out.values.push_back(enabled?1:0);    return true; }
    if (field == "out")     { out.values.push_back(i_out.value);    return true; }
    out.width = 32;
    if (field == "period")  { out.values.push_back(total_counts);   return true; }
    if (field == "pulses")  { out.values.push_back((unsigned int)m_pulses); return true; }
    out.width = 0;

    out.numeric = false;
    return ComputerDevice::get_field(field, from, to, out);
}

ComputerDevice * create_generator(InterfaceManager *im, EmulatorConfigDevice *cd)
{
    return new Generator(im, cd);
}

