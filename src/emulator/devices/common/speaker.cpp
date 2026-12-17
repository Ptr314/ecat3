// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2025 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: One bit sound device class

#include "speaker.h"
#include "clock_feed.h"
#include "emulator/utils.h"

#define SPK_MODE_LEVEL  0
#define SPK_MODE_FLIP   1

// Mixer inputs need not occupy consecutive bits.
static unsigned mixer_count(unsigned bits)
{
    unsigned n = 0;
    for (bits &= 0xff; bits; bits &= bits - 1) ++n;
    return n;
}

Speaker::Speaker(InterfaceManager *im, EmulatorConfigDevice *cd):
      GenericSound(im, cd)
    , mode(SPK_MODE_LEVEL)
    , input(0)
    , i_input(this, im, 1, "input", MODE_R, 1)
    , i_mixer(this, im, 8, "mixer", MODE_R)
    , i_enable(this, im, 8, "enable", MODE_R)
{
}

int16_t Speaker::calc_sound_value()
{
    if (InputWidth + MixerWidth == 0) return m_amplitude;

    //The enable lines gate the input the way an AND gate in front of the
    //speaker does: on the Микроша it is the NAND of PC1 and the timer output,
    //and an inverted wave sounds the same. A bit not connected reads as 1
    const unsigned int in = ((i_enable.value & enable_mask) == enable_mask) ? input : 0;

    //Called once per instruction, while the inputs change only when the program
    //touches the port. The mixer interface has no callback of its own, so the
    //result is kept against the values it was computed from rather than being
    //invalidated from elsewhere. Same number, bit for bit
    if (cache_valid && in == cached_input && i_mixer.value == cached_mixer && m_amplitude == cached_amplitude)
        return cached_value;

    const int32_t V = (InputWidth ? in : 0) + mixer_count(i_mixer.value & i_mixer.connected_bits());

    cached_input = in;
    cached_mixer = i_mixer.value;
    cached_amplitude = m_amplitude;
    cached_value = (V * m_amplitude * 2 / (InputWidth + MixerWidth)) - m_amplitude;
    cache_valid = true;
    return cached_value;
}

void Speaker::reset(bool cold)
{
    GenericSound::reset(cold);
    area = 0;
    InputWidth = i_input.connected_bits() ? 1 : 0;
    if (mode == SPK_MODE_LEVEL) input = i_input.with_ties(input) & 1;
    MixerWidth = mixer_count(i_mixer.connected_bits());
    enable_mask = i_enable.connected_bits() & 0xFF;
    //The widths are part of the formula, so the kept result no longer applies
    cache_valid = false;
}

emulator::Result Speaker::load_config(SystemData *sd)
{
    emulator::Result res = GenericSound::load_config(sd);
    if (!res) return res;

    const auto source = cd->get_parameter("clock_feed", false).value;
    if (!source.empty()) {
        auto feed = dynamic_cast<ClockFeed*>(im->dm->get_device_by_name(source, false));
        if (!feed || !feed->subscribe(this))
            return emulator::Result::error(emulator::ErrorCode::ConfigError, "Invalid speaker clock_feed " + source);
        timed = true;
        m_clocked = false;
    }

    std::string s = str_tolower(cd->get_parameter("mode", false).value);
    if (s.empty() || s == "level")
        mode = SPK_MODE_LEVEL;
    else
    if (s == "flip")
        mode = SPK_MODE_FLIP;
    else
        return emulator::Result::error(emulator::ErrorCode::ConfigError, "{Speaker|" + std::string(QT_TRANSLATE_NOOP("Speaker", "Unknown speaker type")) + "} " + s);

    return emulator::Result::ok();
}

void Speaker::clock(unsigned counter)
{
    if (!timed) return GenericSound::clock(counter);
    area += uint64_t(mixer_count(i_mixer.value & i_mixer.connected_bits())) * counter;
    while (counter) {
        const unsigned n = sample_span(counter);
        GenericSound::clock(n);
        counter -= n;
    }
}

void Speaker::interface_callback(unsigned int callback_id, unsigned int new_value, unsigned int old_value)
{
    unsigned int new_input = input;

    if (mode == SPK_MODE_FLIP) {
        if (i_input.neg_edge())
            new_input = input ^ 1;
    } else
        new_input = i_input.value  & 0x01;

    input = new_input;
}

void Speaker::save_state(StateWriter &w)
{
    GenericSound::save_state(w);
    w.u("input", input);
    if (timed) w.n64("area", area);
    if (timed) save_mono_filter(w);
}

emulator::Result Speaker::load_state(const StateReader &r)
{
    emulator::Result res = GenericSound::load_state(r);
    if (!res) return res;
    r.u("input", input);
    if (timed) r.n64("area", area);
    //The cached sample was computed from the inputs of the run that took the
    //snapshot
    cache_valid = false;
    if (timed) return load_mono_filter(r);
    return emulator::Result::ok();
}

std::vector<DeviceFieldInfo> Speaker::get_device_fields()
{
    std::vector<DeviceFieldInfo> r = GenericSound::get_device_fields();
    if (timed) r.push_back({"area", "Sum of high mixer inputs times CLC, low then high word", false});
    r.push_back({"input",  "Level of the input as it reaches the speaker, after the enable lines", false});
    r.push_back({"enable", "1 while the enable lines let the input through",                     false});
    return r;
}

bool Speaker::get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out)
{
    if (timed && field == "area") {
        out.numeric = true;
        out.width = 32;
        out.values.push_back(uint32_t(area));
        out.values.push_back(uint32_t(area >> 32));
        return true;
    }
    //What the program drives and what the speaker gets differ by the enable
    //gate, and a silent machine is told apart from a muted one only here
    if (field == "input" || field == "enable")
    {
        const bool enabled = (i_enable.value & enable_mask) == enable_mask;
        out.numeric = true;
        if (field == "enable") out.values.push_back(enabled ? 1 : 0);
        else                   out.values.push_back(enabled ? input : 0);
        return true;
    }

    return GenericSound::get_field(field, from, to, out);
}

ComputerDevice * create_speaker(InterfaceManager *im, EmulatorConfigDevice *cd){
    return new Speaker(im, cd);
}
