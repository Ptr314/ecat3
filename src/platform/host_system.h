// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: Host user directory, keyboard lock state and thread scheduling

#pragma once

#include <string>

// Use the application directory on Windows and when HOME is unset.
std::string host_user_directory(const std::string &root);
bool host_caps_lock();

// Best effort. The OS can deny realtime scheduling.
void host_raise_thread_priority();

// Keep the fine timer request paired for the lifetime of the render thread.
class HostTimerResolution
{
public:
    HostTimerResolution();
    ~HostTimerResolution();
    HostTimerResolution(const HostTimerResolution &) = delete;
    HostTimerResolution &operator=(const HostTimerResolution &) = delete;

private:
    bool m_active = false;
};
