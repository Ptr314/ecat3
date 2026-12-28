// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: AZBK controller of the БК (MAXIOL): the microSD card of the AZ controller, header

#pragma once

#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "emulator/core.h"

// A host directory models the AZ controller's microSD
// card for listings, mounting, file I/O and screenshots.
//
// Follow STM32 FatFs short names. Accept paths such as "0:/DISKS/A.IMG"
// with optional "0:" and slash or backslash separators.
// Fold Latin letters to uppercase and accept digits and FAT
// short-name punctuation in each 8.3 component. Keep paths inside
// the card root by rejecting "." and ".." and hiding symbolic
// links and host names outside 8.3. Match case-insensitively.
// MAXIOL recommends letters, digits and underscore only.
// This model also accepts remaining valid FAT punctuation.
//
// Write to the host only when enabled (write = 1 on azbk-sdcard).
// Otherwise store files in a memory overlay visible to listings,
// reads and snapshots. Limit each file to 32 MiB and the whole overlay
// to 64 MiB. Only the controller creates directories, including
// 0:/TEMP and 0:/SCREENS at each startup as in STM32 firmware.
// These too stay in the overlay when host writes are disabled.
//
// MAXIOL network drives N:, R:, P: and S: report not ready. No network is modelled.
class AzSdCard
{
public:
    // FatFs codes (MAXIOL wiki «API контроллеров AZ», command 051)
    enum {
        FR_OK = 0, FR_DISK_ERR = 1, FR_NOT_READY = 3, FR_NO_FILE = 4, FR_NO_PATH = 5,
        FR_INVALID_NAME = 6, FR_DENIED = 7, FR_EXIST = 8, FR_INVALID_DRIVE = 11
    };
    static const uint32_t MAX_FILE = 32u << 20;
    static const uint64_t MAX_OVERLAY = 64ull << 20;

    struct Entry {
        std::string name;               // uppercase 8.3
        bool dir = false;
        uint32_t size = 0;
        uint16_t date = 0;              // FAT
        uint16_t time = 0;
    };

    // root is the card directory, empty for no card
    void configure(const std::string &root, bool write, unsigned int size_mb);
    bool present() const { return !m_root.empty(); }
    bool writes_host() const { return m_write; }
    void set_write(bool on) { m_write = on; }
    // Flush overlay files to the directory.
    // Return the count left after failed writes.
    unsigned int flush();

    // Translate a guest path to a card path like "DISKS/A.IMG" (empty for root) or return a FatFs error.
    static int parse(const std::string &guest, std::string &path);

    int list(const std::string &dir, std::vector<Entry> &out) const;
    int file_size(const std::string &path, uint32_t &size) const;
    bool read(const std::string &path, uint32_t offset, uint8_t * buffer, uint32_t count) const;
    // Create or truncate as with f_open and FA_CREATE_ALWAYS.
    int create(const std::string &path, uint16_t date, uint16_t time);
    bool append(const std::string &path, const uint8_t * data, uint32_t count);
    // Mount a host file (host) or an overlay file (data).
    bool mount_source(const std::string &path, std::string &host, const std::vector<uint8_t> * &data) const;
    // Like f_mkdir, create on host if writable, otherwise in the overlay
    // for listings, lookup and snapshots. Return FR_EXIST if present.
    int make_dir(const std::string &path);
    // Keep the whole modified mounted image in the overlay even after enabling
    // host writes. It was opened without them. flush copies it to disk.
    bool store(const std::string &path, const std::vector<uint8_t> &data, uint16_t date, uint16_t time);
    // Capacity and available space in MB (command 056)
    void sizes(unsigned int &total_mb, unsigned int &free_mb) const;
    unsigned int overlay_files() const { return (unsigned int)m_overlay.size(); }

    void save_state(StateWriter &w) const;
    void load_state(const StateReader &r);

private:
    std::string m_root;                 // with trailing separator
    bool m_write = false;
    unsigned int m_size_mb = 4096;

    struct File {
        std::vector<uint8_t> data;
        uint16_t date = 0;
        uint16_t time = 0;
    };
    std::map<std::string, File> m_overlay;
    uint64_t m_overlay_bytes = 0;
    std::set<std::string> m_dirs;       // overlay directories

    // Cache the last host lookup. Commands 052 and 055 transfer
    // blocks and need not rescan directories every 512 bytes.
    mutable std::string m_cache_path;
    mutable std::string m_cache_host;

    bool host_dir(const std::string &dir, std::string &host) const;
    bool overlay_dir(const std::string &dir) const { return m_dirs.count(dir) != 0; }
    bool materialize(const std::string &dir);
    bool host_entry(const std::string &host_dir, const std::string &name, std::string &host_name, bool &is_dir, uint64_t &size, int64_t &modified) const;
    bool host_file(const std::string &path, std::string &host) const;
    int host_target(const std::string &path, std::string &host) const;
    uint64_t host_used(const std::string &host_dir, unsigned int depth, unsigned int &budget) const;
};

// Notify the controller of insertion or removal
// (replaced) or a change of write destination.
class AzSdListener
{
public:
    virtual ~AzSdListener() {}
    virtual void card_changed(bool replaced) = 0;
};

// MicroSD slot (azbk-sdcard, class sdcard). Its window button
// selects a directory, toggles writes and ejects the card.
// Remember settings per machine as for disk images and record
// user actions in scripts. With protect 1 guest writes stay
// in card memory. With protect 0 they reach directory files.
//
// Parameters
// folder  absolute or relative to extension, machine file, script or
//         working directory. Omit for an empty slot.
// write   1 for directory writes, default 0 for in-memory writes
// size    capacity in MB for command 056 (4096)
// title   window button caption
class AZBKSdCard : public ComputerDevice
{
private:
    AzSdCard m_card;
    std::string m_folder;               // full directory path, empty for no card
    unsigned int m_size_mb = 4096;
    AzSdListener * m_listener = nullptr;
    void insert(const std::string &folder);

public:
    AZBKSdCard(InterfaceManager *im, EmulatorConfigDevice *cd);
    emulator::Result load_config(SystemData *sd) override;

    AzSdCard & card() { return m_card; }
    void set_listener(AzSdListener * listener) { m_listener = listener; }

    ConfigFields get_config_fields() override;
    void save_state(StateWriter &w) override;
    emulator::Result load_state(const StateReader &r) override;

    std::vector<DeviceFieldInfo> get_device_fields() override;
    bool get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out) override;
    std::vector<DeviceCommandInfo> get_device_commands() override;
    emulator::Result send_command(const std::string &command, const std::string &parameters) override;
};

ComputerDevice * create_azbk_sdcard(InterfaceManager *im, EmulatorConfigDevice *cd);
