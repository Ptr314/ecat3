// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: Hard disk image file shared by the hard disk controllers

#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "emulator/thread_compat.h"

class StateWriter;
class StateReader;

// Shared hard disk image for controllers that write
// directly to a file. Open for writing if possible,
// otherwise read-only. Support sector I/O by offset,
// write protection, in-memory writes and snapshot
// save and restore including modified sectors.
//
// Lock each transfer since the GUI may replace the
// medium while the emulation thread reads a sector.
// A browser user can select a local file outside
// the process filesystem. Read it in chunks without
// loading the entire file. Keep writes in memory.
class HddSource
{
public:
    virtual ~HddSource() {}
    virtual uint64_t size() const = 0;
    virtual bool read(uint64_t offset, uint8_t * buffer, size_t length) = 0;
};

class HddImage
{
public:
    // Resolve a name to an external source, empty for
    // ordinary files. Installed by the web frontend only.
    typedef std::unique_ptr<HddSource> (*SourceFactory)(const std::string &file_name);
    static SourceFactory source_factory;

    static const unsigned int SECTOR_SIZE = 512;

    ~HddImage();

    // On failure leave the slot empty and set error. With read_only
    // skip opening for write. Volatile images (set_volatile) need
    // only read access. Opening a shipped file for writing could
    // block readers in other processes during parallel tests.
    bool open(const std::string &file_name, std::string &error, bool read_only = false);
    // Read from a source such as an AZBK microSD file
    // created in memory by the guest. Keep writes in memory.
    bool open_source(std::unique_ptr<HddSource> source, const std::string &name);
    void close();

    bool file_backed() const { return m_file != nullptr; }
    bool attached() const { return m_file != nullptr || m_source; }
    const std::string & file_name() const { return m_file_name; }
    // Size rounded up to a sector, possibly increased by extend()
    uint64_t size() const { return m_size; }
    // Exact length and mount identity for timed operations on strict images.
    uint64_t file_bytes() const { return m_file_size; }
    unsigned generation() const { return m_generation; }

    // The drive can exceed a file trimmed to its last used
    // sector. Return fill bytes beyond EOF. Writing there
    // extends the file with the same fill in the gap.
    void extend(uint64_t size, uint8_t fill);
    bool is_protected() const { return m_read_only || m_write_protect; }

    void set_write_protect(bool on) { m_write_protect = on; }
    bool write_protect() const { return m_write_protect; }
    // Keep writes in memory. Disabling this mode discards them.
    void set_volatile(bool on);
    bool is_volatile() const { return m_volatile; }

    bool read(uint64_t offset, uint8_t * buffer);
    bool write(uint64_t offset, const uint8_t * buffer);

    // Activity lamp stays lit during I/O and for half
    // a second afterwards. The emulation thread records
    // accesses and one thread (window or page) polls.
    bool is_led_on();

    // Full image including modified sectors
    bool contents(std::vector<uint8_t> &image);

    // Save the image including writes under key in the
    // snapshot archive. On restore open the archived copy
    // and direct subsequent writes to memory (set_volatile).
    void save_state(StateWriter &w, const char * key, const std::string &device_name,
                    bool preserve_length = false);

private:
    std::FILE * m_file = nullptr;
    std::unique_ptr<HddSource> m_source;
    std::string m_file_name;
    unsigned m_generation = 0;
    uint64_t m_size = 0;
    uint64_t m_file_size = 0;           // actual file byte count
    uint8_t m_fill = 0;
    bool m_read_only = true;
    bool m_write_protect = false;
    bool m_volatile = false;
    std::map<uint64_t, std::array<uint8_t, SECTOR_SIZE>> m_overlay;
    compat_mutex m_mutex;
    std::atomic<unsigned> m_accesses{0};
    unsigned m_led_seen = 0;
    bool m_led_active = false;
    std::chrono::steady_clock::time_point m_led_start;

    void close_locked();
    bool contents_locked(std::vector<uint8_t> &image);
    bool read_file(uint64_t offset, uint8_t * buffer, size_t length);
};

// Expose controller images to the web page for display
// and saving independently of controller type.
class HddImageOwner
{
public:
    virtual ~HddImageOwner() {}
    virtual HddImage & hdd_image() = 0;
    // Image file filter as in the files parameter
    virtual const std::string & hdd_files() const = 0;
};
