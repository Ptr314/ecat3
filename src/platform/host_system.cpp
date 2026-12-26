// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: Host user directory, keyboard lock state and thread scheduling

#include "host_system.h"

#ifdef _WIN32
    #include <windows.h>
    #include <mmsystem.h>
#else
    #include <cstdlib>
    #include <pthread.h>
    #include <sched.h>
#endif

std::string host_user_directory(const std::string &root)
{
#ifdef _WIN32
    return root;
#else
    const char *home = std::getenv("HOME");
    return home ? std::string(home) : root;
#endif
}

bool host_caps_lock()
{
#ifdef _WIN32
    return GetKeyState(VK_CAPITAL) == 1;
#else
    return false;
#endif
}

void host_raise_thread_priority()
{
#ifdef _WIN32
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
#else
    struct sched_param param = {};
    param.sched_priority = sched_get_priority_max(SCHED_FIFO);
    pthread_setschedparam(pthread_self(), SCHED_FIFO, &param);
#endif
}

HostTimerResolution::HostTimerResolution()
{
#ifdef _WIN32
    // A 20 ms wait could last 31 ms with the default 15.6 ms tick,
    // limiting the display to 31 fps. The emulation thread spins anyway.
    m_active = timeBeginPeriod(1) == TIMERR_NOERROR;
#endif
}

HostTimerResolution::~HostTimerResolution()
{
#ifdef _WIN32
    if (m_active) timeEndPeriod(1);
#endif
}
