// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: External encoder process, input pipe and cancellation

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "emulator/thread_compat.h"

// One child at a time. The owner starts it, writes frames and waits for
// exit (closing stdin). Only terminate() may run concurrently, even while
// the owner is blocked writing to the pipe or waiting for the exit code.
class EncoderProcess
{
public:
    EncoderProcess() = default;
    ~EncoderProcess();
    EncoderProcess(const EncoderProcess &) = delete;
    EncoderProcess &operator=(const EncoderProcess &) = delete;

    bool start(const std::vector<std::string> &args, const std::string &log,
               bool with_input, std::string &error);
    bool write_input(const uint8_t *data, size_t size);
    int wait_exit();
    void terminate();

private:
    // Protect publication and release of the handle/pid, never a blocking wait.
    compat_mutex m_mutex;
#ifdef _WIN32
    void * m_process = nullptr;
    void * m_input = nullptr;
#else
    int m_pid = -1;
    int m_input = -1;
#endif
};
