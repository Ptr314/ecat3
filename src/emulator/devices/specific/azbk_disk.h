// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: AZBK controller of the БК (MAXIOL): the AZ disk controller, header

#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "emulator/core.h"
#include "emulator/devices/common/virq_line.h"
#include "azbk_sdcard.h"

class AZBK;
class HddUnit;

// The STM32 on the AZBK board implements the AZ disk controller. The model
// follows MAXIOL's AZ controller API (azwiki.maxiol.com), checked against
// firmware 00019 (AZBK_00019.hex, see the analysis in docs/dev/machines.md).
// Register addresses, command codes and vectors are octal.
//
// 177220  CSR. A word write supplies the command in bits 0-5 and the
//         interrupt enable (IE) in bit 6. Reads return DONE (ready) in
//         bit 7, BIG in bit 14 and ERR in bit 15. Command 007 sets BIG for
//         images of 65536 blocks or more and returns 177777 in DR.
// 177222  DR, the data register.
// 177224  BOOT1 and 177226 BOOT2 supply the initial boot instructions.
//
// The controller accepts only word writes. While it is busy ("thinking,
// please do not disturb"), only CSR responds. Accessing DR or either
// boot register causes a bus timeout (trap 4).
// Every CSR word write updates IE, even when the controller ignores the
// command. Command 030 only sets IE to the supplied value. Command 000
// can end network service but cannot interrupt a card transfer.
// When a long command completes with IE set, it requests vector 0174.
//
// DR has independent read and write state machines, as in the firmware.
// Reads deliver a buffer stream or a short reply (007, 017, 020, 027).
// Reading past a stream sets ERR and ends the stream. Command 027 repeats
// its last word. When idle, DR returns the firmware error word,
// for example 0x8600 for an invalid drive, 0x8C00 for an empty drive,
// 0x8D00 for a block past the image or 0x8B00 for no open directory.
// Commands 003, 004, 013 and 014 leave ERR clear when they complete
// and report their results in this word. A missing card or an attempt
// to issue 013 without an open directory sets ERR immediately.
//
// Writes feed a buffer stream (016, 023, 033, 054) until command 000
// or another command resets the stream. Excess words set ERR. Outside
// a write stream, DR holds the argument for the next command.
//
// Virtual drives AZ0..AZ31 use hdd-unit devices with 512-byte blocks.
// SETUP writes the 255-word EEPROM. The RTC starts at rtc_start and
// advances in emulated time. The emulator runs offline. Command 043
// supplies the board's MAC address (overridable in AZ.INI). The TCP/IP
// addresses and clock read as zero.
//
// The azbk-sdcard socket (azbk_sdcard.h) provides the microSD card.
// Commands 003/013 list a directory and 004/014 mount or unmount an
// image on AZn. Command 044 saves a screenshot to a file and 047 loads
// a file into AZ RAM. Commands 050-055 share one open file for reading
// or writing. Commands 056/057 report capacity and free space. All of
// these commands fail without a card. The real board needs the card's
// AZ.INI to start. File transfers and EEPROM access share a 256-word
// buffer (022, 023).
//
// Command 037 restarts the AZBK board, the БК (a low pulse on dclo)
// and the controller itself. As at power-on, the STM32 tests AZ RAM,
// creates TEMP and SCREENS on the card and reads [DISKS] from AZ.INI.
// It mounts the listed card images and drops unlisted card mounts.
// An unchanged card path keeps the current image and its pending writes.
// Unlisted drives keep images supplied by the configuration or the GUI.
//
// The STM32 addresses physical AZ RAM independently of the БК CPU windows.
// At startup and for 044 and 047, direct access through AZBK::memory()
// avoids a device call per byte. AZBK::load_config() checks is_plain()
// to rule out access hooks. Startup and 047 call touch_page() for each
// page they write so the display can detect changes.
//
// Configuration
//   board        The azbk device.
//   units        Names of hdd-unit devices in AZ0, AZ1, ... order,
//                separated by '|'.
//   stm_version  STM32 firmware version in the high byte of the first
//                reply word for 027.
//   block_us     Time to read or write a card block in microseconds
//                (MAXIOL gives 500-800).
//   command_us   Duration of other long commands in microseconds.
//   restart_ms   Time in milliseconds that 037 holds the БК in reset.
//   rtc_start    RTC at power-on, "YYYY-MM-DD HH:MM:SS".
//   eeprom       Read-only file with 510 bytes of initial EEPROM data.
//                Without it the EEPROM starts unwritten.
//   card         Optional azbk-sdcard socket. No socket means no card.
//   ~virq_in, ~vector_in
//                The БК keyboard's interrupt request and vector. It is
//                closer to the CPU in the chain and takes priority over AZ.
//   ~iako        Interrupt acknowledge.
class AZBKDisk: public AddressableDevice, public AzSdListener
{
public:
    static const unsigned int UNITS = 32;
    static const unsigned int EEPROM_WORDS = 255;
    static const unsigned int NAME_BYTES = 386;         // Mount table name field since firmware v17
    static const unsigned int ENTRY_WORDS = (10 + NAME_BYTES) / 2;
    static const unsigned int DIRREC_WORDS = 12;        // FatFs FILINFO without long names

private:
    AZBK * m_board = nullptr;
    MemoryMapper * m_mapper = nullptr;
    HddUnit * m_units[UNITS]{};

    Interface i_virq;
    Interface i_vector;
    Interface i_virq_in;
    Interface i_vector_in;
    VirqLine m_irq;
    Interface i_iako;
    Interface i_dclo;

    unsigned int m_stm_version = 0;
    unsigned int m_block_us = 650;
    unsigned int m_command_us = 20;
    unsigned int m_restart_ms = 100;
    uint64_t m_rtc_start = 0;           // RTC at power-on in seconds since the Unix epoch

    // Controller state
    bool m_done = true;
    bool m_err = false;                 // CSR bit 15, cleared on the next accepted command
    bool m_big = false;                 // CSR bit 14 (BIG)
    bool m_ie = false;
    bool m_network = false;             // 010 with IE set enters network service until reset
    bool m_irq_pending = false;
    unsigned int m_arg = 0;             // Last DR write outside an input stream
    unsigned int m_command = 0;         // Last command accepted while ready
    unsigned int m_unit = 0;            // Full argument of 001, including values >= 32
    uint32_t m_block = 0;
    bool m_block_low = false;           // 002 supplied the low word, so 012 can set the high word
    uint16_t m_errword = 0;             // Error word returned by DR when idle
    uint16_t m_status = 0;              // Startup status. Command 014 ORs in parse errors.

    // Deferred command completion
    unsigned int m_busy_cmd = 0;
    bool m_busy = false;
    uint64_t m_busy_us = 0;             // Microseconds remaining
    uint64_t m_us_acc = 0;              // Remainder of (clocks * 1000000) / m_system_clock
    uint64_t m_restart_left = 0;        // Clocks left in the reset pulse from 037

    uint64_t m_clocks = 0;              // Clocks since power-on for the RTC
    int64_t m_rtc_shift = 0;            // RTC offset in seconds set via 033/034

    // Transfer buffers
    uint16_t m_iobuf[256]{};
    // EEPROM and file buffer. Command 021 puts the status in word 0 and
    // the 255 EEPROM words after it. Command 023 starts writing at word 0.
    uint16_t m_cmos[256]{};
    uint16_t m_eeprom[EEPROM_WORDS]{};
    bool m_eeprom_valid = false;
    uint16_t m_timestamp[14]{};
    uint16_t m_simple_in[7]{};
    uint16_t m_ipdata[12]{};
    uint16_t m_dirrec[DIRREC_WORDS]{};  // Directory record from 013
    // File length in bytes for 050-055 and 047. Command 050 records the size
    // on open, 053 clears it and 054 sets the write length. Command 051
    // returns the two words, low word first.
    uint16_t m_length[2]{};
    uint16_t m_sizecard[2]{};           // Total and free space in MiB from 056
    uint8_t m_mac[6]{};                 // MAC for 043, optionally set by AZ.INI
    // Command 015 uses the buffer selected by the most recent 005, 011,
    // 013, 016, 023, 033 or 054. Only 005, 011 and 013 set the word count.
    enum { BUF_IOBUF, BUF_TABLE, BUF_DIRREC, BUF_CMOS, BUF_SIMPLE, BUF_LENGTH };
    unsigned int m_buf = BUF_IOBUF;
    unsigned int m_buf_len = 0;

    // Without a microSD socket, m_no_card reports no card present.
    AZBKSdCard * m_sd = nullptr;
    AzSdCard m_no_card;
    AzSdCard & card() { return m_sd != nullptr ? m_sd->card() : m_no_card; }
    std::vector<AzSdCard::Entry> m_dir; // Directory listing opened by 003
    bool m_dir_open = false;            // 003 succeeded since controller reset or card change
    bool m_dir_valid = false;           // The listing is usable by 013
    std::string m_dir_path;
    unsigned int m_dir_pos = 0;
    std::string m_mount[UNITS];         // Mount string from 004 or AZ.INI
    std::string m_mount_file[UNITS];    // Image file name at mount time
    std::string m_mount_path[UNITS];    // Normalised path on the card
    unsigned int m_mount_writes[UNITS]{};   // Drive write count at mount time
    // The firmware shares one file between 050 (read) and 053 (write).
    struct CardFile {
        bool open = false;
        bool write = false;
        std::string path;
        uint32_t size = 0;              // File size in bytes when opened for reading
        uint32_t pos = 0;               // Bytes read or written
    };
    CardFile m_file;

    // DR reads return the error word when idle, a buffer stream, a short
    // reply or a reply that repeats its last word (027).
    enum { OUT_IDLE, OUT_STREAM, OUT_SEQ, OUT_STICKY };
    unsigned int m_out_mode = OUT_IDLE;
    std::vector<uint16_t> m_out;
    unsigned int m_out_pos = 0;
    uint16_t m_last_out = 0;
    // DR writes feed the selected buffer until the stream is reset.
    uint16_t * m_in = nullptr;
    unsigned int m_in_size = 0;
    unsigned int m_in_pos = 0;          // Words written, including excess words past m_in_size
    unsigned int m_in_target = 0;       // Destination buffer (IN_*)
    enum { IN_NONE, IN_IOBUF, IN_CMOS, IN_SIMPLE, IN_LENGTH };
    // Boot register positions in words
    unsigned int m_boot1 = 0;
    unsigned int m_boot2 = 0;

    // Counters and command history for scripts
    unsigned int m_commands = 0;
    unsigned int m_refused = 0;
    std::vector<uint16_t> m_trace;

    bool refused();
    void command(unsigned int value);
    void start_long(unsigned int cmd, uint64_t us);
    void finish_long();
    void finish();
    void clear_regs();
    void stream_out(const uint16_t * data, unsigned int count, unsigned int mode);
    void stream_in(unsigned int target, uint16_t * data, unsigned int count);
    void stream_buffer();
    void zero_rest_of_input();
    uint16_t dr_read();
    uint16_t dr_peek() const;
    uint16_t boot_read(bool second, bool peek);
    bool mounted();
    uint32_t length() const { return (uint32_t)m_length[0] | ((uint32_t)m_length[1] << 16); }
    void set_length(uint32_t v) { m_length[0] = (uint16_t)v; m_length[1] = (uint16_t)(v >> 16); }
    unsigned int csr() const;
    void update_irq();
    void reset_controller();
    void stm_start();
    void fill_words(uint32_t word, uint32_t count, uint16_t value);
    void build_table(std::vector<uint16_t> &out) const;
    HddUnit * unit() const;
    uint64_t now_seconds() const;
    void fill_timestamp(uint64_t seconds);
    void fat_now(uint16_t &date, uint16_t &time) const;

    std::string buffer_string(const uint16_t * buffer, unsigned int max_bytes) const;
    void put_cmos_string(const std::string &s);
    bool card_command(unsigned int cmd);
    uint32_t read_file(uint32_t pos, uint8_t * buffer, uint32_t count);
    void open_dir();
    void read_dir();
    void mount();
    void unmount();
    bool card_mounted(unsigned int n) const;
    bool mount_unit(unsigned int n, const std::string &given);
    void drop_unit(unsigned int n);
    void apply_az_ini();
    void open_read();
    void read_file_block();
    void open_write();
    void write_file_block();
    void read_into_memory();
    struct Region { uint32_t word; uint32_t words; };
    void screen_plan(std::vector<Region> &regions) const;
    void screenshot();

public:
    AZBKDisk(InterfaceManager *im, EmulatorConfigDevice *cd);
    emulator::Result load_config(SystemData *sd) override;
    void reset(bool cold) override;
    void clock(unsigned int counter) override;
    unsigned int clocks_to_event() const override;
    bool has_clock_events() const override { return true; }
    void interface_callback(unsigned int callback_id, unsigned int new_value, unsigned int old_value) override;

    unsigned int get_value(unsigned int address) override;
    unsigned int get_direct(unsigned int address) override;
    unsigned int get_value_word(unsigned int address) override;
    void set_value(unsigned int address, unsigned int value, bool force=false) override;
    void set_value_word(unsigned int address, unsigned int value, bool force=false) override;

    void card_changed(bool replaced) override;
    void state_restored() override;
    void save_state(StateWriter &w) override;
    emulator::Result load_state(const StateReader &r) override;

    std::vector<DeviceFieldInfo> get_device_fields() override;
    bool get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out) override;
};

ComputerDevice * create_azbk_disk(InterfaceManager *im, EmulatorConfigDevice *cd);
