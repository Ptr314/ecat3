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
    static const unsigned char ones[16] = {0, 1, 1, 2, 1, 2, 2, 3, 1, 2, 2, 3, 2, 3, 3, 4};
    return ones[bits & 15] + ones[(bits >> 4) & 15];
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

unsigned Speaker::high_inputs() const
{
    return mixer_count(i_mixer.value & i_mixer.connected_bits());
}

void Speaker::update_levels()
{
    const unsigned width = InputWidth + MixerWidth;
    // Keep the integer division before integration, including its rounding.
    for (unsigned n = 0; n <= width; ++n)
        levels[n] = width ? (n * m_amplitude * 2 / width) - m_amplitude : m_amplitude;
}

void Speaker::set_volume(unsigned int volume)
{
    GenericSound::set_volume(volume);
    update_levels();
}

int16_t Speaker::calc_sound_value()
{
    // On the Микроша PC1 gates the timer. An unconnected enable reads as 1.
    const bool enabled = (i_enable.value & enable_mask) == enable_mask;
    return levels[high_inputs() + (InputWidth && enabled ? (input & 1) : 0)];
}

void Speaker::reset(bool cold)
{
    GenericSound::reset(cold);
    area = 0;
    InputWidth = i_input.connected_bits() ? 1 : 0;
    if (mode == SPK_MODE_LEVEL) input = i_input.with_ties(input) & 1;
    MixerWidth = mixer_count(i_mixer.connected_bits());
    enable_mask = i_enable.connected_bits() & 0xFF;
    update_levels();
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

    // The area belongs to the machine even when no samples are requested.
    const unsigned high = high_inputs();
    area += uint64_t(high) * counter;
    if (!InputWidth && accumulate_partial(counter, levels[high])) return;

    // Split at every sample boundary, including a fractional last tick.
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
