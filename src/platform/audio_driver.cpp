// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: Host audio device selection and playback constraints

#include "audio_driver.h"

#include <iostream>

#ifdef USE_SDL_AUDIO
    #include "audio_driver_sdl.h"
#else
    #include "audio_driver_miniaudio.h"
#endif

#ifdef __EMSCRIPTEN__
    #include <emscripten/threading.h>
#endif

unsigned int AudioDriver::period_samples(unsigned int rate, int period_ms)
{
    if (period_ms < 2 || period_ms > 200) {
        // XP waveOut and the browser's busy main thread need longer periods.
#if defined(__EMSCRIPTEN__) || (defined(_WIN32) && defined(__GNUC__) && __GNUC__ < 5)
        period_ms = 40;
#else
        period_ms = 10;
#endif
    }
    const unsigned int frames = rate * period_ms / 1000;
#if defined(__EMSCRIPTEN__) || defined(USE_SDL_AUDIO)
    // ScriptProcessorNode and some SDL backends require a power of two.
    unsigned int size = 64;
    while (size < frames) size <<= 1;
    return size;
#else
    return frames < 32 ? 32 : frames;
#endif
}

bool AudioDriver::can_reopen()
{
#ifdef __EMSCRIPTEN__
    // Web Audio is available on the page's main thread only. Check before
    // closing the working device when a script requests a new sample rate.
    return emscripten_is_main_runtime_thread();
#else
    return true;
#endif
}

std::unique_ptr<AudioDriver> AudioDriver::create(unsigned int rate, int channels, int period_ms,
                                                 AudioCallback callback, void* userdata)
{
#ifdef USE_SDL_AUDIO
    std::unique_ptr<AudioDriver> driver(new SDLAudioDriver);
#else
    std::unique_ptr<AudioDriver> driver(new MiniaudioDriver);
#endif
    if (!driver->open(rate, channels, period_samples(rate, period_ms), callback, userdata)) {
        std::cerr << "Audio driver: failed to open device" << std::endl;
        return nullptr;
    }
    return driver;
}
