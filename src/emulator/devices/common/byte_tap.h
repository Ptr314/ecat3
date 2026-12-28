// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: The bytes a port sends out, kept for scripts and the ports window

#pragma once

#include <atomic>
#include <string>
#include <vector>

#include "emulator/core.h"

// Mixin for observing bytes sent to a serial
// line (DL11) or printer. The device calls put
// for each outgoing byte. Two consumers see it.
//
//   Scripts and MCP read output and text from a ring holding
//   the last OUTPUT_SIZE bytes, accessed on the emulation
//   thread. The I/O Ports window enables a separate tap
//   (set_tap/take_tap). A GUI timer drains its mutex-protected
//   buffer without per-byte callbacks or invoke().
//   Bound the buffer in case the window stops draining it.
//
// Neither history belongs in a machine snapshot.
class ByteTap
{
public:
    virtual ~ByteTap() = default;

    // GUI thread operations to enable the port tap and drain pending bytes
    void set_tap(bool on);
    void take_tap(std::vector<uint8_t> &out);

protected:
    // Byte sent by the device
    void put(uint8_t b);

    // Return true for the output and text fields.
    bool get_output_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out) const;
    // Field descriptions for get_device_fields()
    static void add_output_fields(std::vector<DeviceFieldInfo> &r);

private:
    static const unsigned int OUTPUT_SIZE = 1024;
    uint8_t m_output[OUTPUT_SIZE] = {};
    unsigned int m_put = 0;             // total bytes through the ring

    static const size_t TAP_LIMIT = 1 << 20;
    std::atomic<bool> m_tap_on{false};
    compat_mutex m_tap_mutex;
    std::vector<uint8_t> m_tap;
};
