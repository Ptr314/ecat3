// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: УК-НЦ sound - the speaker line and the tone grid of register 177716

#include "uknc_sound.h"
#include "uknc_timer.h"

#define IN_LINE     0x01        // register bit 7
#define IN_GRID     0x3E        // bits 8-12

// Timer taps for bits 8-12. A full 12-bit count at 16 us
// per step gives 61, 244, 488, 977 Hz and 7.8 kHz.
// Reloading 177712 shifts the whole grid. The manual
// numbers the taps 3, 6, 7, 8 and 10 counting from one.
static const unsigned int GRID_TAPS[5] = {9, 7, 6, 5, 2};

// Counter-step filter cutoff. Preserve audible harmonics (a
// 10 kHz cutoff dulled the fifth harmonic of a 2 kHz note
// by 8 dB) while suppressing aliases from the 55 kHz square
// wave used for rests. The second-order response gives
// about -22 dB there, with additional interval averaging.
// The output lpf parameter controls timbre separately.
#define GRID_CUTOFF 15000

UKNCSound::UKNCSound(InterfaceManager *im, EmulatorConfigDevice *cd):
      GenericSound(im, cd)
    , i_input(this, im, 6, "input", MODE_R, 1)
    , m_timer(nullptr)
    , m_seen_steps(0)
    , m_prev_phase(0.0)
    , m_grid_rate(0.0)
    , m_grid_last(0.0)
{
    m_self_volatile = false;
}

emulator::Result UKNCSound::load_config(SystemData *sd)
{
    emulator::Result res = GenericSound::load_config(sd);
    if (!res) return res;

    //Select the timer driving the counter. Older
    //snapshots embed configurations predating this
    //parameter, so fall back to the machine's timer.
    const std::string timer_name = cd->get_parameter("timer", false).value;
    if (!timer_name.empty())
        m_timer = dynamic_cast<UKNCTimer*>(im->dm->get_device_by_name(timer_name, false));
    else
        for (unsigned int i = 0; i < im->dm->device_count && m_timer == nullptr; i++)
            m_timer = dynamic_cast<UKNCTimer*>(im->dm->get_device(i)->get());

    if (m_timer == nullptr)
        return emulator::Result::error(emulator::ErrorCode::ConfigError,
            "{UKNCSound|" + std::string(QT_TRANSLATE_NOOP("UKNCSound", "The tone grid needs a timer device")) + "} "
            + name + ": " + timer_name);

    return emulator::Result::ok();
}

void UKNCSound::update_volatile()
{
    const unsigned int in = i_input.value;
    m_self_volatile = (in & IN_LINE) != 0 && (in & IN_GRID) != 0;
}

void UKNCSound::interface_callback(MAYBE_UNUSED unsigned int callback_id, unsigned int new_value, unsigned int old_value)
{
    if (((new_value ^ old_value) & (IN_LINE | IN_GRID)) == 0) return;
    update_volatile();
    sound_changed();
}

void UKNCSound::reset(bool cold)
{
    GenericSound::reset(cold);
    update_volatile();
    sound_changed();
}

void UKNCSound::state_restored()
{
    GenericSound::state_restored();
    //Whether the level moves on its own is worked out from the register, and
    //a restored line does not announce itself: Interface::restore() assigns
    //without firing interface_callback(). Left as the reset found it - the
    //register at zero, so nothing moving - the mixer would keep the level it
    //computed once and only look again when something else dirtied it, which
    //during a tone is once a millisecond. The tone came back as a coarse,
    //aliased version of itself until the program next wrote 177716
    update_volatile();
}

unsigned int UKNCSound::grid() const
{
    return (m_timer != nullptr)? m_timer->counter() : 0;
}

bool UKNCSound::level_at(unsigned int counter) const
{
    const unsigned int in = i_input.value;

    // Bit 7 clear mutes everything.
    if ((in & IN_LINE) == 0) return false;

    const unsigned int grid = (in & IN_GRID) >> 1;
    if (grid == 0) return true;

    // Sound only while all selected taps are low. This implements
    // the described conjunction with active-low inputs (NOR as
    // in UKNCBTL). Inverting the output preserves the sound.
    for (unsigned int i = 0; i < 5; i++)
        if ((grid & (1u << i)) && ((counter >> GRID_TAPS[i]) & 1))
            return false;
    return true;
}

bool UKNCSound::level() const
{
    return level_at(grid());
}

void UKNCSound::clock(unsigned int counter)
{
    GenericSound::clock(counter);
    // Remember the counter position after
    // GenericSound::clock() calls calc_sound_value() above.
    if (m_timer != nullptr)
    {
        m_seen_steps = m_timer->steps();
        m_prev_phase = m_timer->counter_phase_cycles();
    }
}

int16_t UKNCSound::calc_sound_value()
{
    // Average the elapsed interval. A peripheral instruction
    // spans roughly ten to twenty clocks, while the counter
    // can step every 12 clocks. Sampling only at instruction
    // boundaries would stretch one step over the entire instruction
    // and discard adjacent ones. A rest (reload 8, an inaudible
    // 55 kHz square wave on hardware) then produced broadband
    // audible noise under every note and during silence.
    //
    // Weight the initial partial step, complete steps
    // and final partial step by duration. Use the timer's
    // actual phase instead of splitting clocks evenly.
    //
    // Low-pass filter at counter steps before decimation.
    // These are the only uniformly spaced samples here
    // (12 clocks at the fastest setting). Instruction intervals
    // vary and the sound device samples about twenty times
    // less often. Filtering with interval averaging gives
    // roughly 30 dB suppression of the 55 kHz rest signal
    // before it can alias into the audible band. Fundamentals
    // at hundreds of hertz are essentially unaffected.
    //
    // Only filter a running grid. With the grid off the level
    // changes on register writes alone and GenericSound samples
    // only after a change (m_self_volatile). Filtering that
    // single value would freeze a transient until the next
    // write. DESCENT toggles bit 7 in timer interrupts
    // and produced irregular steps instead of a square wave.
    // Return the raw level and prime the filter with it
    // so re-enabling the grid starts at the current level.
    if (!m_self_volatile)
    {
        const bool on = level();
        m_grid_last = on ? 1.0 : -1.0;
        m_grid_filter.settle((float)m_grid_last);
        return (int16_t)(on ? m_amplitude : -m_amplitude);
    }
    if (m_timer != nullptr)
    {
        const uint64_t d = m_timer->steps() - m_seen_steps;
        const double step = m_timer->counter_step_cycles();
        if (d > 0 && d < UKNC_TIMER_STEP_LOG && step > 0.0)
        {
            //Bits 1-2 of 177710 change the counting period
            //and therefore the filter's sample rate.
            const double rate = (double)m_system_clock / step;
            if (rate != m_grid_rate)
            {
                m_grid_rate = rate;
                m_grid_filter.setup((float)rate, (float)GRID_CUTOFF);
            }

            //Hold the previous interval's final level until the first step.
            double w = step - m_prev_phase;
            if (w < 0.0) w = 0.0;
            double sum = m_grid_last * w;
            double total = w;

            const double tail = m_timer->counter_phase_cycles();
            for (unsigned int i = 1; i <= (unsigned int)d; i++)
            {
                const unsigned int v = m_timer->step_value((unsigned int)d - i);
                m_grid_last = m_grid_filter.process(level_at(v) ? 1.0f : -1.0f);
                //Count only the portion of the last step within the interval.
                const double dur = (i < (unsigned int)d) ? step : tail;
                sum += m_grid_last * dur;
                total += dur;
            }

            if (total > 0.0)
            {
                //Clamp Butterworth ringing above unity at note
                //onset to avoid int16 wraparound clicks.
                double v = sum / total;
                if (v > 1.0) v = 1.0;
                else if (v < -1.0) v = -1.0;
                return (int16_t)((double)m_amplitude * v);
            }
        }
    }
    //No counter advance since last call. Keep the current level.
    return (int16_t)(level() ? m_amplitude : -m_amplitude);
}

std::vector<DeviceFieldInfo> UKNCSound::get_device_fields()
{
    std::vector<DeviceFieldInfo> r = GenericSound::get_device_fields();
    r.push_back({"control", "Разряды 7-12 регистра 177716, сдвинутые к нулю", false});
    r.push_back({"level",   "Уровень на выходе прямо сейчас, 0 или 1",       false});
    r.push_back({"grid",    "Счётчик таймера, из которого берётся сетка",    false});
    return r;
}

bool UKNCSound::get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out)
{
    out.numeric = true;
    if (field == "control") { out.values.push_back(i_input.value & 077); return true; }
    if (field == "level")   { out.values.push_back(level()? 1 : 0);     return true; }
    if (field == "grid")    { out.width = 16; out.values.push_back(grid()); return true; }
    out.numeric = false;
    return GenericSound::get_field(field, from, to, out);
}

ComputerDevice * create_uknc_sound(InterfaceManager *im, EmulatorConfigDevice *cd)
{
    return new UKNCSound(im, cd);
}
