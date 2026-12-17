// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: Generic sound device class

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iostream>

#include "sound.h"
#include "dsk_tools/core.h"
//UTF8_ofstream: see the same pair of includes in core.cpp
#include "libs/dsk_tools/src/utils.h"
#include "emulator/utils.h"
#include "emulator/audio/audio_driver.h"

#ifdef USE_SDL_AUDIO
    #include "emulator/audio/audio_driver_sdl.h"
#else
    #include "emulator/audio/audio_driver_miniaudio.h"
#endif

#if defined(__EMSCRIPTEN__)
    #include <emscripten/threading.h>
#endif

std::atomic<int> GenericSound::s_speed_q(4);

void SoundSource::sound_changed()
{
    if (m_mixer != nullptr) m_mixer->source_changed();
}

void SoundSource::sound_mode_changed()
{
    if (m_mixer != nullptr) m_mixer->source_mode_changed();
}

GenericSound::GenericSound(InterfaceManager *im, EmulatorConfigDevice *cd):
      ComputerDevice(im, cd)
    , m_initialized(false)
    , m_clock_freq(0)
    , m_counter(0)
    , m_samples_per_buffer(2048)
    , m_sample_rate(22050)
    , m_audio_driver(NULL)
    , m_volume(100)
    , m_muted(false)
    , m_use_lpf(false)
    , m_lpf_coutoff(0)
    , m_accumulator(0)
    , m_acc_counter(0)
    , m_last_input(0)
{
    m_clocked = true;   //clock() is overridden here
    //The volume and mute of the window find the audio outputs by this class,
    //whatever the config calls them
    device_class = "sound";
    m_amplitude = m_volume * 32000 / 100;
    m_buffer.resize(m_samples_per_buffer);
    //The CPU is not looked up here: a constructor must not reach for another
    //device (it may not exist yet). ComputerDevice::load_config() fills in
    //m_system_clock, and init_sound() below runs after that call
}

emulator::Result GenericSound::load_config(SystemData *sd)
{
    emulator::Result res = ComputerDevice::load_config(sd);
    if (!res) return res;

    // The rate the audio device is opened at. 22050 Hz cuts everything above
    // 11 kHz, which a one-bit beeper does not miss and the Агат ЯЗС does: its
    // drum 7 hisses at 6-13 kHz. Settings > Sound > Sample rate of the window
    // ([Sound] rate of the ini) puts one rate over every machine
    const unsigned int rate = read_confg_value(cd, "sample_rate", false, (unsigned int)22050);
    if (rate < 8000 || rate > 192000)
        return emulator::Result::error(emulator::ErrorCode::ConfigError,
            "{GenericSound|" + std::string(QT_TRANSLATE_NOOP("GenericSound", "Incorrect sample rate")) + "} " + name);
    m_config_rate = rate;
    const int forced = sd->read_setup ? atoi(sd->read_setup("Sound", "rate", "0").c_str()) : 0;
    m_forced_rate = (forced >= 8000 && forced <= 192000) ? (unsigned int)forced : 0;
    m_sample_rate = m_forced_rate ? m_forced_rate : m_config_rate;

    // The period of the audio device, [Sound] period in ms of the ini: the
    // latency is about four of them (the device holds three, the buffer here
    // one). It was 2048 samples at 22050 Hz, 93 ms, and the sound came a third
    // of a second after the picture. The waveOut of the XP build and the
    // ScriptProcessorNode of a web page, which runs on the busy main thread,
    // need longer ones
#if defined(__EMSCRIPTEN__)
    const char * period_default = "40";
#elif defined(_WIN32) && defined(__GNUC__) && (__GNUC__ < 5)
    const char * period_default = "40";
#else
    const char * period_default = "10";
#endif
    m_period_ms = atoi(sd->read_setup ? sd->read_setup("Sound", "period", period_default).c_str() : period_default);
    if (m_period_ms < 2 || m_period_ms > 200) m_period_ms = atoi(period_default);
    m_samples_per_buffer = period_samples(m_sample_rate);

    // The Sound latency menu of the window: ms the buffer is kept at, 0 finds
    // it out by itself
    m_latency_ms = (unsigned int)std::max(0, atoi(sd->read_setup ? sd->read_setup("Sound", "latency", "0").c_str() : "0"));

    // The filter is the listener's: Settings > Sound > Filter, [Sound] filter
    // of the ini. It was the configuration's, 5 kHz unless a machine said
    // otherwise, and the sound came out dull
    const int cutoff = sd->read_setup ? atoi(sd->read_setup("Sound", "filter", "0").c_str()) : 0;
    m_lpf_coutoff = std::max(0, cutoff);
    m_use_lpf = (m_lpf_coutoff > 0);
    m_limiter = read_confg_value(cd, "limiter", false, false);

    // Other sound devices whose output is mixed into this one: mix = ay|dac
    std::string mix = cd->get_parameter("mix", false).value;
    if (!mix.empty()) {
        std::vector<std::string> names = split_string(mix, '|', true);
        for (size_t i = 0; i < names.size(); i++) {
            std::string dev_name = str_trim(names[i]);
            SoundSource * src = dynamic_cast<SoundSource*>(im->dm->get_device_by_name(dev_name, false));
            if (src == nullptr)
                return emulator::Result::error(emulator::ErrorCode::ConfigError,
                    "{GenericSound|" + std::string(QT_TRANSLATE_NOOP("GenericSound", "Not a sound source")) + "} " + dev_name);
            m_sources.push_back(src);
            m_source_names.push_back(dev_name);
            src->m_mixer = this;
        }
    }
    m_idle_share = read_confg_value(cd, "idle_share", false, true);
    m_idle_sample.assign(m_sources.size(), 0);
    m_idle_sample_left.assign(m_sources.size(), 0);
    m_heard.assign(m_sources.size(), m_idle_share ? 1 : 0);

    // A source's configuration is read by its constructor, so it can answer
    // here whatever order the devices are loaded in
    m_channels = 1;
    for (size_t i = 0; i < m_sources.size(); i++)
        if (m_sources[i]->sound_stereo()) m_channels = 2;

    //Without an audio device the whole sound path stays dormant: clock() drops
    //out right after the idle-share check, so a silent run costs less than a
    //loud one
    m_audio_wanted = sd->audio_enabled;
    if (sd->audio_enabled) init_sound(m_system_clock);

    return emulator::Result::ok();
}

// The most the buffer is kept at, automatic or set, ms
static const unsigned int LATENCY_MAX_MS = 150;

unsigned int GenericSound::period_samples(unsigned int rate) const
{
    unsigned int period = (unsigned int)((uint64_t)rate * m_period_ms / 1000);
#if defined(__EMSCRIPTEN__) || defined(USE_SDL_AUDIO)
    // A power of two: a ScriptProcessorNode takes nothing else, nor do some
    // SDL backends
    unsigned int p2 = 64;
    while (p2 < period) p2 <<= 1;
    period = p2;
#endif
    return std::max(period, 32u);
}

void GenericSound::close_sound()
{
    if (!m_initialized) return;
    m_initialized = false;
    if (m_audio_driver) {
        // Returns when the callback of the device has finished
        m_audio_driver->stop();
        m_audio_driver->close();
        delete m_audio_driver;
        m_audio_driver = NULL;
    }
}

void GenericSound::set_sample_rate(unsigned int forced)
{
    m_forced_rate = (forced >= 8000 && forced <= 192000) ? forced : 0;
    const unsigned int rate = m_forced_rate ? m_forced_rate : m_config_rate;
    // Without sound (--no-sound) nothing is played; a WAV or a video takes the
    // rate it began with to its end
    if (!m_audio_wanted || m_capture || m_video_capture) return;
#if defined(__EMSCRIPTEN__)
    // Web Audio exists only on the page's main thread (Emulator::set_sound_rate
    // calls from there); a script runs on the emulation thread
    if (!emscripten_is_main_runtime_thread()) return;
#endif
    if (m_initialized && rate == m_sample_rate) return;
    const unsigned int old = m_sample_rate;
    close_sound();
    open_at(rate);
    // A device that will not take the rate stays at the old one; with none at
    // all the samples are still made at the rate the pipeline says
    if (!m_initialized && rate != old) open_at(old);
    if (!m_initialized) setup_pipeline();
}

void GenericSound::open_at(unsigned int rate)
{
    m_sample_rate = rate;
    m_samples_per_buffer = period_samples(rate);
    init_sound((unsigned int)m_clock_freq);
}

void GenericSound::set_filter(unsigned int hz)
{
    m_lpf_coutoff = (int)std::min(hz, 1000000u);
    m_use_lpf = m_lpf_coutoff > 0;
    if (m_pipeline) setup_filter();
}

void GenericSound::discard_partial_sample()
{
    m_counter = 0;
    m_acc_counter = m_accumulator = m_accumulator_left = m_accumulator_mono = 0;
}

void GenericSound::init_sound(unsigned int clock_freq)
{
    if (m_initialized) {
        return;
    }

    m_clock_freq = clock_freq;
    discard_partial_sample();

#ifdef USE_SDL_AUDIO
    m_audio_driver = new SDLAudioDriver();
#else
    m_audio_driver = new MiniaudioDriver();
#endif

    if (!m_audio_driver->open(m_sample_rate, m_channels, m_samples_per_buffer, audio_callback, this)) {
        std::cerr << "Audio driver: failed to open device" << std::endl;
        delete m_audio_driver;
        m_audio_driver = NULL;
        return;
    }

    m_sample_rate = m_audio_driver->getObtainedSampleRate();
    m_samples_per_buffer = m_audio_driver->getObtainedBufferSamples();

    // The reserve is against a late slice of the emulation, which runs in 1 ms
    // slices whatever the period: one period, but no more than 15 ms. A late
    // device only lets the buffer grow. It was one period on the web page too,
    // 46 ms of the 1024 samples a ScriptProcessorNode takes. Room for five
    // periods and 50 ms over the target before a burst is cut
    const size_t target = std::min(m_samples_per_buffer, m_sample_rate * 15 / 1000);
    const size_t max_target = m_sample_rate * LATENCY_MAX_MS / 1000;
    m_burst_room = m_samples_per_buffer * 5 + m_sample_rate / 20;
    m_buffer.resize((max_target + m_burst_room) * m_channels);
    m_buffer_pos = 0;
    m_rate_match.setup(m_sample_rate, (double)target, (double)max_target);
    m_rate_match.set_fixed(m_sample_rate * (double)m_latency_ms / 1000);

    setup_pipeline();

    m_audio_driver->start();
    m_initialized = true;
}

void GenericSound::setup_pipeline()
{
    if (m_clock_freq == 0) m_clock_freq = m_system_clock;
    m_counts_per_sample = (m_clock_freq << 8) / m_sample_rate; // * 256 (8.8 fixed point) to make it more precise

    m_dc_blocker.setup(m_sample_rate, 20);
    m_dc_blocker_left.setup(m_sample_rate, 20);
    m_dc_blocker_mono.setup(m_sample_rate, 20);
    refresh_sources();
    setup_filter();
    m_pipeline = true;
}

void GenericSound::setup_filter()
{
    // A cutoff at or above half the sample rate is no filter at all, and
    // ButterworthLowPassFilter::setup() leaves its coefficients unset for it:
    // the output was garbage and the machine went silent (lpf = 16000 at the
    // 22050 Hz of the window)
    m_lpf_on = m_use_lpf && m_lpf_coutoff < (int)(m_sample_rate / 2);
    if (m_lpf_on) {
        // A history left from a filter switched off long ago, or from another
        // rate, would click. Its input comes after the DC blocker, about 0
        m_filter.reset();
        m_filter_left.reset();
        m_filter_mono.reset();
        m_filter.setup(m_sample_rate, m_lpf_coutoff);
        m_filter_left.setup(m_sample_rate, m_lpf_coutoff);
        m_filter_mono.setup(m_sample_rate, m_lpf_coutoff);
    }
}

// 16-bit PCM, mono or stereo as the output is, the rate the samples were
// produced at
emulator::Result GenericSound::write_capture()
{
    const std::string file = resolve_output_path(sd, m_capture_file);
    dsk_tools::UTF8_ofstream f(file, std::ios::binary);
    if (!f.is_open())
        return emulator::Result::error(emulator::ErrorCode::FileError,
            "{GenericSound|" + std::string(QT_TRANSLATE_NOOP("GenericSound", "Error writing")) + "} " + file);
    auto u32 = [&](uint32_t v) { char b[4] = {(char)v, (char)(v >> 8), (char)(v >> 16), (char)(v >> 24)}; f.write(b, 4); };
    auto u16 = [&](uint16_t v) { char b[2] = {(char)v, (char)(v >> 8)}; f.write(b, 2); };
    const uint32_t data = (uint32_t)(m_capture_data.size() * 2);
    f.write("RIFF", 4); u32(36 + data); f.write("WAVE", 4);
    const uint16_t ch = (uint16_t)m_channels;
    f.write("fmt ", 4); u32(16); u16(1); u16(ch); u32(m_sample_rate); u32(m_sample_rate * 2 * ch); u16(2 * ch); u16(16);
    f.write("data", 4); u32(data);
    for (int16_t s : m_capture_data) u16((uint16_t)s);
    f.close();
    m_capture_data.clear();
    return emulator::Result::ok();
}

unsigned int GenericSound::produced_rate() const
{
    if (m_counts_per_sample == 0) return m_sample_rate;
    return (unsigned int)((((uint64_t)m_clock_freq << 8) + m_counts_per_sample / 2) / m_counts_per_sample);
}

void GenericSound::begin_video_capture()
{
    if (!m_pipeline) {
        if (!m_initialized) m_sample_rate = capture_rate();
        setup_pipeline();
    }
    compat_lock_guard lock(m_buffer_mutex);
    m_video_data.clear();
    m_video_data.reserve((size_t)m_sample_rate * 2);
    m_video_capture = true;
}

void GenericSound::end_video_capture()
{
    compat_lock_guard lock(m_buffer_mutex);
    m_video_capture = false;
}

void GenericSound::take_video_samples(std::vector<int16_t> &out)
{
    compat_lock_guard lock(m_buffer_mutex);
    out.insert(out.end(), m_video_data.begin(), m_video_data.end());
    m_video_data.clear();
}

GenericSound::~GenericSound()
{
    close_sound();
}

void GenericSound::set_volume(unsigned int volume)
{
    m_volume = volume;
    m_amplitude = m_volume * 32000 / 100;
    m_level_dirty = true;
}

void GenericSound::set_muted(bool muted)
{
    m_muted = muted;
}

void GenericSound::set_latency(unsigned int ms)
{
    compat_lock_guard lock(m_buffer_mutex);
    m_latency_ms = ms;
    m_rate_match.set_fixed(m_sample_rate * (double)ms / 1000);
}

void GenericSound::refresh_sources()
{
    m_active.clear();
    m_sources_volatile = false;
    for (size_t i = 0; i < m_sources.size(); i++)
        if (in_mix(i)) {
            m_active.push_back(m_sources[i]);
            if (m_sources[i]->sound_volatile()) m_sources_volatile = true;
        }
    m_shares = 1 + (int64_t)m_active.size();
    m_level_dirty = true;
}

// A millisecond of the device's own clock
static int64_t listen_period(uint64_t clock)
{
    return (clock >= 1000) ? (int64_t)(clock / 1000) : 1;
}

void GenericSound::reset(bool cold)
{
    ComputerDevice::reset(cold);
    // The sources may be reset after this device, so their idle samples are
    // taken at the first check rather than here
    for (size_t i = 0; i < m_heard.size(); i++) m_heard[i] = m_idle_share ? 1 : 0;
    m_idle_taken = false;
    m_listening = !m_idle_share && !m_sources.empty();
    m_listen_left = listen_period(m_system_clock);
    refresh_sources();
}

// The same amplitude every time, whatever the volume: a sample is compared
// with the idle one, not played
#define LISTEN_AMPLITUDE 32000

void GenericSound::listen_to_sources()
{
    m_listen_left += listen_period(m_system_clock);
    if (!m_idle_taken) {
        for (size_t i = 0; i < m_sources.size(); i++) {
            m_idle_sample[i] = m_sources[i]->sound_sample(LISTEN_AMPLITUDE);
            m_idle_sample_left[i] = m_sources[i]->sound_sample_left(LISTEN_AMPLITUDE);
        }
        m_idle_taken = true;
        return;
    }
    // A stereo source may sound on one side only (channel C of an AZBK AY)
    bool unheard = false;
    for (size_t i = 0; i < m_sources.size(); i++) {
        if (m_heard[i]) continue;
        if (m_sources[i]->sound_sample(LISTEN_AMPLITUDE) != m_idle_sample[i]
            || m_sources[i]->sound_sample_left(LISTEN_AMPLITUDE) != m_idle_sample_left[i]) m_heard[i] = 1;
        else unheard = true;
    }
    m_listening = unheard;
    refresh_sources();
}

// Linear up to the knee, then bent smoothly towards full scale, so a loud
// passage is compressed instead of being cut flat, which wheezes. The slope is
// 1 on both sides of the knee
static float soft_limit(float v)
{
    const float full = 32767.0f;
    const float knee = 0.7f * full;
    const float room = full - knee;
    if (v > knee) return knee + room * std::tanh((v - knee) / room);
    if (v < -knee) return -knee - room * std::tanh((-v - knee) / room);
    return v;
}

void GenericSound::clock(unsigned int counter)
{
    if (m_listening) {
        m_listen_left -= counter;
        if (m_listen_left <= 0) listen_to_sources();
    }

    if (!m_initialized && !m_capture && !m_video_capture) return;

    // The sources are averaged with the device's own output so that the sum
    // stays within the amplitude; a source that is switched off takes no share.
    // The sum is divided by the shares once a sample, not here: this runs on
    // every instruction of the processor the device is clocked with
    // Summed again only when a part of it may have changed: that is most of
    // the cost of sound, paid on every instruction for the same silence
    // A video of a stereo mix takes a mono sum of its own (an AY with its
    // channels over both sides would lose one of them in the right channel)
    const bool mono = m_video_capture && m_channels == 2;
    if (m_level_dirty || m_self_volatile || m_sources_volatile || (mono && !m_mono_valid)) {
        m_level_dirty = false;
        m_level = calc_sound_value();
        m_level_left = m_level;
        for (size_t i = 0; i < m_active.size(); i++)
            m_level += m_active[i]->sound_sample(m_amplitude);
        if (m_channels == 2)
            for (size_t i = 0; i < m_active.size(); i++)
                m_level_left += m_active[i]->sound_sample_left(m_amplitude);
        m_mono_valid = mono;
        if (mono) {
            m_level_mono = calc_sound_value();
            for (size_t i = 0; i < m_active.size(); i++)
                m_level_mono += m_active[i]->sound_sample_mono(m_amplitude);
        }
    }
    // Out of a video the sum goes stale: the next one sums it anew
    if (!mono) m_mono_valid = false;
    const int64_t level = m_level;

    // The level is weighted by the clock ticks it was held for. An instruction
    // takes from a dozen ticks to a hundred, and counting every one of them
    // once distorts a level that a program holds for a measured time: the
    // bytes of a DAC, the pulse widths of a one-bit output
    m_accumulator += level * counter;
    if (m_channels == 2) m_accumulator_left += m_level_left * counter;
    if (mono) m_accumulator_mono += m_level_mono * counter;
    m_acc_counter += counter;

    m_counter += counter << 8;
    if (m_counter < m_counts_per_sample) return;

#if USE_QT_THREADING
    QMutexLocker lock(&m_buffer_mutex);
#else
    std::lock_guard<std::mutex> lock(m_buffer_mutex);
#endif

    // A long slice (a bus master holding the CPU) may cover several samples:
    // the first one takes the average, the rest repeat it
    while (m_counter >= m_counts_per_sample) {
        m_counter -= m_counts_per_sample;

        // Using average value between counts
        float v = (m_acc_counter > 0) ? static_cast<float>(m_accumulator) / (float)(m_acc_counter * m_shares) : m_last_input;
        m_last_input = v;

        // Removing DC offset so silence sits at 0 regardless of the device's idle level
        float out = m_dc_blocker.process(v);

        // Applying LPF if expected
        if (m_lpf_on) out = m_filter.process(out);
        if (m_limiter) out = soft_limit(out);

        if (out > 32767.0f) out = 32767.0f;
        else if (out < -32768.0f) out = -32768.0f;

        // The left channel the same way; a frame is left, right
        float out_left = 0;
        if (m_channels == 2) {
            float vl = (m_acc_counter > 0) ? static_cast<float>(m_accumulator_left) / (float)(m_acc_counter * m_shares) : m_last_input_left;
            m_last_input_left = vl;
            out_left = m_dc_blocker_left.process(vl);
            if (m_lpf_on) out_left = m_filter_left.process(out_left);
            if (m_limiter) out_left = soft_limit(out_left);
            if (out_left > 32767.0f) out_left = 32767.0f;
            else if (out_left < -32768.0f) out_left = -32768.0f;
        }
        // A video takes the sound whether the window is muted or not: the
        // sound of the speakers is not the sound of the machine
        if (m_video_capture) {
            float out_mono = out;
            if (m_channels == 2) {
                float vm = (m_acc_counter > 0) ? static_cast<float>(m_accumulator_mono) / (float)(m_acc_counter * m_shares) : m_last_input_mono;
                m_last_input_mono = vm;
                out_mono = m_dc_blocker_mono.process(vm);
                if (m_lpf_on) out_mono = m_filter_mono.process(out_mono);
                if (m_limiter) out_mono = soft_limit(out_mono);
                if (out_mono > 32767.0f) out_mono = 32767.0f;
                else if (out_mono < -32768.0f) out_mono = -32768.0f;
            }
            m_video_data.push_back(static_cast<int16_t>(out_mono));
        }
        m_accumulator = m_accumulator_left = m_accumulator_mono = m_acc_counter = 0;

        if (m_muted) out = out_left = 0;

        if (m_capture) {
            if (m_channels == 2) m_capture_data.push_back(static_cast<int16_t>(out_left));
            m_capture_data.push_back(static_cast<int16_t>(out));
        }
        if (!m_initialized) continue;

        // Not 1x: the samples of emulated time are averaged (faster) or
        // repeated (slower) into as many as the device takes a wall second
        const int q = s_speed_q;
        //As fast as possible: no pitch to keep, the device gets silence
        if (q == 0) continue;
        if (q == 4) {
            //Nothing of another speed left for the next one
            m_speed_phase = m_speed_n = 0;
            m_speed_sum = m_speed_sum_left = 0;
            push_frame(static_cast<int16_t>(out), static_cast<int16_t>(out_left));
            continue;
        }
        m_speed_sum += out;
        m_speed_sum_left += out_left;
        m_speed_n++;
        m_speed_phase += 4;
        if (m_speed_phase < q) continue;
        const int16_t avg = static_cast<int16_t>(m_speed_sum / m_speed_n);
        const int16_t avg_left = static_cast<int16_t>(m_speed_sum_left / m_speed_n);
        while (m_speed_phase >= q) {
            m_speed_phase -= q;
            push_frame(avg, avg_left);
        }
        m_speed_sum = m_speed_sum_left = 0;
        m_speed_n = 0;
    }
    //The mix used to be rebuilt here, for every sample: who is in it changes
    //only when a source is written for the first time, plugged, unplugged or
    //reset, and each of those says so through sound_mode_changed()
}

// The interpolation overshoots a little near full scale
static int16_t pcm16(float v)
{
    if (v >= 32767.0f) return 32767;
    if (v <= -32768.0f) return -32768;
    return static_cast<int16_t>(std::lrint(v));
}

// A frame into the buffer of the audio device, under m_buffer_mutex, at the
// rate of the device's clock. Past the WAV and the video on purpose: they take
// the sound in emulated time, and the device's clock is no part of it
void GenericSound::push_frame(int16_t out, int16_t out_left)
{
    m_rate_match.push(out, out_left, [this](float v, float v_left) {
        store_frame(pcm16(v), pcm16(v_left));
    });
}

void GenericSound::store_frame(int16_t out, int16_t out_left)
{
    // A burst far over the target: everything but the target is old, and is
    // thrown away at once rather than heard late
    const size_t target = static_cast<size_t>(m_rate_match.target());
    if (m_buffer_pos >= (target + m_burst_room) * m_channels) {
        const size_t keep = target * m_channels;
        std::copy(
            m_buffer.begin() + (m_buffer_pos - keep),
            m_buffer.begin() + m_buffer_pos,
            m_buffer.begin()
        );
        m_buffer_pos = keep;
        m_overflows++;
    }
    if (m_channels == 2) m_buffer[m_buffer_pos++] = out_left;
    m_buffer[m_buffer_pos++] = out;
}

void GenericSound::audio_callback(void* userdata, uint8_t* stream, int len)
{
    GenericSound* sound = static_cast<GenericSound*>(userdata);
    sound->handle_audio_callback(stream, len);
}

void GenericSound::handle_audio_callback(uint8_t* stream, int len)
{
    if (!m_initialized) return;

#if USE_QT_THREADING
    QMutexLocker lock(&m_buffer_mutex);
#else
    std::lock_guard<std::mutex> lock(m_buffer_mutex);
#endif

    const size_t samples_requested = len / sizeof(int16_t);
    const size_t frames_requested = samples_requested / m_channels;
    int16_t *dst = reinterpret_cast<int16_t*>(stream);

    if (s_speed_q != 4) m_rate_match.hold_off();

    if (m_buffer_pos >= samples_requested
        && !m_rate_match.filling((double)(m_buffer_pos / m_channels), (double)frames_requested)) {
        std::copy_n(m_buffer.data(), samples_requested, dst);
        std::copy(
            m_buffer.begin() + samples_requested,
            m_buffer.begin() + m_buffer_pos,
            m_buffer.begin()
        );
        m_buffer_pos -= samples_requested;
        for (unsigned int c = 0; c < m_channels; c++)
            m_last_played[c] = dst[samples_requested - m_channels + c];
        // The level the buffer is left at is the latency
        const double level = (double)(m_buffer_pos / m_channels);
        m_rate_match.measure(level, (double)frames_requested);
        const size_t surplus = static_cast<size_t>(m_rate_match.surplus(level, (double)frames_requested)) * m_channels;
        if (surplus > 0) {
            std::copy(m_buffer.begin() + surplus, m_buffer.begin() + m_buffer_pos, m_buffer.begin());
            m_buffer_pos -= surplus;
            m_overflows++;
        }
    } else {
        // Short of a period: none of it is taken, and the device gets the last
        // frame fading to silence. What has arrived waits for the next period
        // and becomes the reserve, or the device would run dry again on the
        // next one. A stopped machine is a run of these
        m_underruns++;
        if (s_speed_q == 4) m_rate_match.underrun((double)frames_requested);
        for (size_t i = 0; i < samples_requested; i += m_channels)
            for (unsigned int c = 0; c < m_channels; c++) {
                m_last_played[c] -= m_last_played[c] / 32;
                dst[i + c] = m_last_played[c];
            }
    }
}

//------------------- Introspection and control ----------------------------//

// The clock-fed speaker splits spans at sample boundaries. The next
// sample needs the filter delays too, even if recording starts only
// after restore. Store float bits as numbers, never the host audio queue.
void GenericSound::save_mono_filter(StateWriter &w) const
{
    if (!m_pipeline || m_channels != 1) return;
    float samples[7] = {m_last_input};
    w.n("sample_hz", m_sample_rate);
    w.n("filter_hz", m_lpf_on ? m_lpf_coutoff : 0);
    w.b("primed", m_dc_blocker.history(samples + 1));
    if (m_lpf_on) m_filter.history(samples + 3);
    uint32_t bits[7];
    static_assert(sizeof bits == sizeof samples, "32-bit float required");
    std::memcpy(bits, samples, sizeof bits);
    w.array("filter", bits, 7);
}

emulator::Result GenericSound::load_mono_filter(const StateReader &r)
{
    const auto bad = emulator::Result::error(emulator::ErrorCode::ConfigError, "Invalid speaker sample state");
    unsigned rate = 0, filter = 0;
    const bool history = r.u("sample_hz", rate);
    if (history && (rate < 8000 || rate > 192000)) return bad;
    const uint64_t span = (uint64_t(m_system_clock) << 8) / (history ? rate : 8000);
    if (m_counter >= span || m_acc_counter < 0 || uint64_t(m_acc_counter) > (span + 255) / 256 ||
        m_accumulator < -32768 * m_acc_counter || m_accumulator > 32767 * m_acc_counter)
        return bad;
    if (!history) return emulator::Result::ok();
    bool ready = false;
    uint32_t bits[7];
    std::fill_n(bits, 7, UINT32_MAX);
    if (!r.u("filter_hz", filter) || filter >= rate / 2 ||
        !r.b("primed", ready) || !r.array("filter", bits, 7)) return bad;
    float samples[7];
    std::memcpy(samples, bits, sizeof bits);
    for (float v : samples)
        if (!std::isfinite(v) || std::fabs(v) > 1e7f) return bad;
    if (!m_pipeline) {
        m_sample_rate = capture_rate();
        setup_pipeline();
    }
    if (rate != m_sample_rate) {
        // A different host sample grid cannot continue the partial sample.
        discard_partial_sample();
    } else {
        m_last_input = samples[0];
        m_dc_blocker.restore(samples + 1, ready);
        if (m_lpf_on && filter == unsigned(m_lpf_coutoff)) m_filter.restore(samples + 3);
    }
    return emulator::Result::ok();
}

void GenericSound::save_state(StateWriter &w)
{
    ComputerDevice::save_state(w);
    // The driver's ring buffer belongs to the host. The clock-fed speaker
    // also saves its filter delays to reproduce the first resumed sample.
    w.n("counter", m_counter);
    w.n64("accumulator", static_cast<uint64_t>(m_accumulator));
    w.n64("acc_counter", static_cast<uint64_t>(m_acc_counter));
    if (m_channels == 2) w.n64("accumulator_left", static_cast<uint64_t>(m_accumulator_left));
    w.n("volume", m_volume);
    w.b("muted", m_muted);
    //Which sources have been heard, and are therefore in the mix. Left out, a
    //board that has been playing for an hour would be taken for idle again
    w.b("idle_taken", m_idle_taken);
    w.b("listening", m_listening);
    w.n64("listen_left", static_cast<uint64_t>(m_listen_left));
    if (!m_heard.empty())
    {
        std::vector<bool> heard(m_heard.size());
        for (size_t i = 0; i < m_heard.size(); i++) heard[i] = m_heard[i] != 0;
        std::vector<uint32_t> samples(m_idle_sample.size());
        for (size_t i = 0; i < m_idle_sample.size(); i++)
            samples[i] = static_cast<uint32_t>(m_idle_sample[i]);
        //vector<bool> has no contiguous storage of its own
        std::vector<char> flat(heard.size());
        for (size_t i = 0; i < heard.size(); i++) flat[i] = heard[i] ? 1 : 0;
        w.array("heard", reinterpret_cast<const uint8_t *>(flat.data()), flat.size());
        if (!samples.empty()) w.array("idle_sample", samples.data(), samples.size());
        //Only with a stereo source: for a mono one both sides are the same
        if (m_channels == 2 && !m_idle_sample_left.empty()) {
            for (size_t i = 0; i < m_idle_sample_left.size(); i++)
                samples[i] = static_cast<uint32_t>(m_idle_sample_left[i]);
            w.array("idle_sample_left", samples.data(), samples.size());
        }
    }
}

emulator::Result GenericSound::load_state(const StateReader &r)
{
    emulator::Result res = ComputerDevice::load_state(r);
    if (!res) return res;
    r.u("counter", m_counter);
    uint64_t v = 0;
    if (r.n64("accumulator", v)) m_accumulator = static_cast<int64_t>(v);
    if (r.n64("acc_counter", v)) m_acc_counter = static_cast<int64_t>(v);
    m_accumulator_left = m_accumulator;
    if (r.n64("accumulator_left", v)) m_accumulator_left = static_cast<int64_t>(v);
    if (r.u("volume", m_volume)) set_volume(m_volume);
    r.b("muted", m_muted);
    r.b("idle_taken", m_idle_taken);
    r.b("listening", m_listening);
    if (r.n64("listen_left", v)) m_listen_left = static_cast<int64_t>(v);
    if (!m_heard.empty())
    {
        std::vector<char> flat(m_heard.size(), 0);
        for (size_t i = 0; i < m_heard.size(); i++) flat[i] = m_heard[i];
        r.array("heard", reinterpret_cast<uint8_t *>(flat.data()), flat.size());
        for (size_t i = 0; i < m_heard.size(); i++) m_heard[i] = flat[i];
    }
    if (!m_idle_sample.empty())
    {
        std::vector<uint32_t> samples(m_idle_sample.size());
        for (size_t i = 0; i < m_idle_sample.size(); i++)
            samples[i] = static_cast<uint32_t>(m_idle_sample[i]);
        r.array("idle_sample", samples.data(), samples.size());
        for (size_t i = 0; i < m_idle_sample.size(); i++)
            m_idle_sample[i] = static_cast<int32_t>(samples[i]);
        //A mono mix, or a state from before the left side was kept
        r.array("idle_sample_left", samples.data(), samples.size());
        for (size_t i = 0; i < m_idle_sample_left.size() && i < samples.size(); i++)
            m_idle_sample_left[i] = static_cast<int32_t>(samples[i]);
    }
    return emulator::Result::ok();
}

void GenericSound::state_restored()
{
    //Who is in the mix depends on every source having been restored first
    refresh_sources();
    m_level_dirty = true;
}

std::vector<DeviceFieldInfo> GenericSound::get_device_fields()
{
    std::vector<DeviceFieldInfo> r = ComputerDevice::get_device_fields();
    r.push_back({"volume",  "Current volume, 0-100",    false});
    r.push_back({"muted",   "1 if the sound is muted",  false});
    r.push_back({"active",  "1 if an audio device is open. 0 means the machine "
                            "is silent: --no-sound, or no audio device at all",  false});
    r.push_back({"mixed",   "Sources of mix taking a share of it now, '-' for none", false});
    r.push_back({"moving",    "1 when the level changes without a write",     false});
    r.push_back({"buffered",  "Samples (frames in stereo) waiting for the audio device", false});
    r.push_back({"channels",  "2 if a source of the mix is stereo, else 1",       false});
    r.push_back({"underruns", "Times the device was handed a padded buffer",   false});
    r.push_back({"overflows", "Times the emulation outran the device",         false});
    r.push_back({"rate",      "How much faster than made the sound plays to fit the audio device, ppm", false});
    r.push_back({"target",    "Samples (frames in stereo) the buffer is kept at", false});
    r.push_back({"sample_rate", "Hz the samples are made at", false});
    r.push_back({"filter",    "Cutoff of the low-pass filter in effect, Hz; 0 - none", false});
    return r;
}

std::vector<DeviceCommandInfo> GenericSound::get_device_commands()
{
    std::vector<DeviceCommandInfo> r = ComputerDevice::get_device_commands();
    r.push_back({"volume",  "0-100",    "Sets the volume"});
    r.push_back({"mute",    "[0|1]",    "Mutes or unmutes the sound"});
    r.push_back({"latency", "[ms]",     "Keeps that much sound in the buffer; without a value finds it out by itself"});
    r.push_back({"sample_rate", "[Hz]", "Reopens the audio device at that rate; without a value at the machine's own"});
    r.push_back({"filter",  "[Hz]",     "Sets the cutoff of the low-pass filter; without a value or 0 switches it off"});
    r.push_back({"record",  "[\"file.wav\"]", "Starts writing the output to a WAV file; without a name stops and writes it"});
    return r;
}

bool GenericSound::get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out)
{
    out.numeric = true;
    if (field == "volume")  { out.values.push_back(m_volume);       return true; }
    if (field == "muted")   { out.values.push_back(m_muted?1:0);    return true; }
    if (field == "active")  { out.values.push_back(m_initialized?1:0); return true; }
    if (field == "channels") { out.values.push_back(m_channels); return true; }
    // In decimal whatever the radix of the machine: Hz
    if (field == "sample_rate" || field == "filter") {
        out.numeric = false;
        out.text = std::to_string(field == "sample_rate" ? m_sample_rate : (m_lpf_on ? (unsigned int)m_lpf_coutoff : 0u));
        return true;
    }
    //Whether the device says its own level moves between writes. A device that
    //cannot tell stays at 1; the УК-НЦ works it out from its register, and if
    //a restored state left it at 0 while a tone is on, the mixer would hold a
    //stale level and the tone would come out coarse
    if (field == "moving")  { out.values.push_back(m_self_volatile?1:0); return true; }
    if (field == "buffered" || field == "underruns" || field == "overflows" || field == "rate" || field == "target") {
        //Read under the same lock the audio callback takes: these are written
        //from the host's audio thread
#if USE_QT_THREADING
        QMutexLocker lock(&m_buffer_mutex);
#else
        std::lock_guard<std::mutex> lock(m_buffer_mutex);
#endif
        if (field == "rate") {
            //Signed, so as text like the other device fields of that kind
            out.numeric = false;
            out.text = std::to_string((long)std::lround(m_rate_match.rate() * 1e6));
            return true;
        }
        out.width = 32;
        if (field == "buffered")       out.values.push_back((unsigned int)(m_buffer_pos / m_channels));
        else if (field == "underruns") out.values.push_back((unsigned int)m_underruns);
        else if (field == "target")    out.values.push_back((unsigned int)m_rate_match.target());
        else                           out.values.push_back((unsigned int)m_overflows);
        return true;
    }
    if (field == "mixed") {
        out.numeric = false;
        std::string s;
        for (size_t i = 0; i < m_sources.size(); i++)
            if (in_mix(i)) s += (s.empty() ? "" : " ") + m_source_names[i];
        out.text = s.empty() ? "-" : s;
        return true;
    }

    out.numeric = false;
    return ComputerDevice::get_field(field, from, to, out);
}

emulator::Result GenericSound::send_command(const std::string &command, const std::string &parameters)
{
    std::vector<std::string> p = split_params(parameters);

    if (command == "volume") {
        if (p.empty() || p[0].empty())
            return emulator::Result::error(emulator::ErrorCode::BadParameters,
                "{GenericSound|" + std::string(QT_TRANSLATE_NOOP("GenericSound", "Command 'volume' expects a value")) + "}");
        set_volume(parse_numeric_value(p[0]));
        return emulator::Result::ok();
    }

    // record("file.wav") starts writing the output to a file, record() stops
    // and writes it. With an audio device the file has its rate; without one
    // (--no-sound) the samples are made for the file alone, at 44100 Hz or the
    // rate the window forces
    if (command == "record") {
        if (!p.empty() && !p[0].empty()) {
            if (!m_pipeline) {
                if (!m_initialized) m_sample_rate = capture_rate();
                setup_pipeline();
            }
            m_capture_file = p[0];
            m_capture_data.clear();
            // Выборки добавляются под замком буфера, который берет и звуковой
            // поток: минута вперед, чтобы рост вектора не приходился на него
            m_capture_data.reserve((size_t)m_sample_rate * 60);
            m_capture = true;
            return emulator::Result::ok();
        }
        if (!m_capture) return emulator::Result::ok();
        m_capture = false;
        return write_capture();
    }

    if (command == "mute") {
        set_muted(p.empty() || p[0].empty() || parse_numeric_value(p[0]) != 0);
        return emulator::Result::ok();
    }

    if (command == "latency") {
        set_latency((p.empty() || p[0].empty()) ? 0 : parse_numeric_value(p[0]));
        return emulator::Result::ok();
    }

    if (command == "sample_rate") {
        set_sample_rate((p.empty() || p[0].empty()) ? 0 : parse_numeric_value(p[0]));
        return emulator::Result::ok();
    }

    if (command == "filter") {
        set_filter((p.empty() || p[0].empty()) ? 0 : parse_numeric_value(p[0]));
        return emulator::Result::ok();
    }

    return ComputerDevice::send_command(command, parameters);
}
