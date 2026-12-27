// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: AZBK controller of the БК (MAXIOL): the AZ disk controller

#include <algorithm>
#include <map>
#include <climits>
#include <cstdio>
#include <cstring>

#include "azbk_disk.h"
#include "azbk.h"
#include "azbk_vga.h"
#include "emulator/devices/common/hdd_unit.h"
#include "emulator/utils.h"
#include "dsk_tools/core.h"

#define CALLBACK_CHAIN  1
#define CALLBACK_IAKO   2

static const unsigned int R_CSR   = 0177220;
static const unsigned int R_DR    = 0177222;
static const unsigned int R_BOOT1 = 0177224;
static const unsigned int R_BOOT2 = 0177226;
static const unsigned int VECTOR  = 0174;

static const unsigned int CSR_IE   = 0100;
static const unsigned int CSR_DONE = 0200;
static const unsigned int CSR_BIG  = 040000;
static const unsigned int CSR_ERR  = 0100000;

// Firmware error words returned by DR outside a read stream.
static const uint16_t E_UNIT      = 0x8600;     // No such drive or malformed "Dnn"
static const uint16_t E_EMPTY     = 0x8C00;     // Empty drive
static const uint16_t E_BLOCK     = 0x8D00;     // Block beyond the end of the image
static const uint16_t E_NODIR     = 0x8B00;     // 013 requires an open directory
static const uint16_t E_NO016     = 0x8100;     // 003 without a write stream (usually 016)
static const uint16_t E_DIR       = 0x8200;     // 003/013 combine this with the FatFs code using OR
static const uint16_t E_NOT_D     = 0x8500;     // 004/014 expected an initial 'D'
static const uint16_t E_NO_EQ     = 0x8700;     // 004 found no '='
static const uint16_t E_LONG      = 0x8800;     // 004 path of 384 bytes or more
static const uint16_t E_OPEN      = 0x8900;     // 004 drive already in use
static const uint16_t E_STAT      = 0x8A00;     // 004 file not found
static const uint16_t E_FOPEN     = 0x8B00;     // 004 combines this with the FatFs open error using OR
static const uint16_t E_RANGE     = 0xB600;     // 004/014 drive number >= 32
static const uint16_t E_NOT_OPEN  = 0xBC00;     // 014 drive already empty

// Days from the Unix epoch to a Gregorian calendar date.
static int64_t days_from_civil(int y, int m, int d)
{
    y -= (m <= 2) ? 1 : 0;
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const int64_t yoe = y - era * 400;
    const int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

static void civil_from_days(int64_t z, int &y, int &m, int &d)
{
    z += 719468;
    const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const int64_t doe = z - era * 146097;
    const int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const int64_t mp = (5 * doy + 2) / 153;
    d = (int)(doy - (153 * mp + 2) / 5 + 1);
    m = (int)(mp < 10 ? mp + 3 : mp - 9);
    y = (int)(yoe + era * 400) + (m <= 2 ? 1 : 0);
}

// The firmware uppercases ASCII letters in mount strings and replaces
// backslashes with forward slashes.
static char path_char(char c)
{
    if (c >= 'a' && c <= 'z') return (char)(c - 'a' + 'A');
    return (c == '\\') ? '/' : c;
}

// Firmware 00019 uses this MAC address unless AZ.INI supplies one.
static const uint8_t DEFAULT_MAC[6] = { 0x00, 0x0E, 0x35, 0x22, 0x0B, 0x01 };

AZBKDisk::AZBKDisk(InterfaceManager *im, EmulatorConfigDevice *cd):
    AddressableDevice(im, cd),
    i_virq(this, im, 1, "virq", MODE_W),
    i_vector(this, im, 16, "vector", MODE_W),
    i_virq_in(this, im, 1, "virq_in", MODE_R, CALLBACK_CHAIN),
    i_vector_in(this, im, 16, "vector_in", MODE_R, CALLBACK_CHAIN),
    m_irq(i_virq, i_vector),
    i_iako(this, im, 16, "iako", MODE_R, CALLBACK_IAKO),
    i_dclo(this, im, 1, "dclo", MODE_W)
{
    addresable_size = 0200000;
    can_read = true;
    can_write = true;
    m_clocked = true;
    i_virq.change(1);
    i_virq_in.value = 1;
    i_dclo.change(1);
    memcpy(m_mac, DEFAULT_MAC, sizeof(m_mac));
}

emulator::Result AZBKDisk::load_config(SystemData *sd)
{
    emulator::Result res = AddressableDevice::load_config(sd);
    if (!res) return res;
    const std::string bad = "{ComputerDevice|" + std::string(QT_TRANSLATE_NOOP("ComputerDevice", "Incorrect parameters for")) + "} " + name;

    m_board = dynamic_cast<AZBK*>(im->dm->get_device_by_name(cd->get_parameter("board").value));
    if (m_board == nullptr) return emulator::Result::error(emulator::ErrorCode::ConfigError, bad);

    const std::vector<std::string> units = split_string(cd->get_parameter("units", false).value, '|', true);
    if (units.size() > UNITS) return emulator::Result::error(emulator::ErrorCode::ConfigError, bad);
    for (unsigned int i = 0; i < units.size(); i++) {
        const std::string n = str_trim(units[i]);
        if (n.empty()) continue;
        m_units[i] = dynamic_cast<HddUnit*>(im->dm->get_device_by_name(n));
        if (m_units[i] == nullptr) return emulator::Result::error(emulator::ErrorCode::ConfigError, bad + " (" + n + ")");
    }

    m_stm_version = read_confg_value(cd, "stm_version", true, 0u) & 0377;
    m_block_us = read_confg_value(cd, "block_us", false, 650u);
    m_command_us = read_confg_value(cd, "command_us", false, 20u);
    m_restart_ms = read_confg_value(cd, "restart_ms", false, 100u);

    int y = 2026, mo = 1, d = 1, h = 0, mi = 0, s = 0;
    const std::string start = str_trim(cd->get_parameter("rtc_start", false).value);
    if (!start.empty() && std::sscanf(start.c_str(), "%d-%d-%d %d:%d:%d", &y, &mo, &d, &h, &mi, &s) < 3)
        return emulator::Result::error(emulator::ErrorCode::ConfigError, bad + " (rtc_start)");
    m_rtc_start = (uint64_t)(days_from_civil(y, mo, d) * 86400 + h * 3600 + mi * 60 + s);

    const std::string eeprom = str_trim(cd->get_parameter("eeprom", false).value);
    if (!eeprom.empty()) {
        const std::string file = find_file_location(sd, eeprom);
        const std::string data = file.empty() ? std::string() : dsk_tools::utf8_read_file(file);
        if (data.size() < EEPROM_WORDS * 2)
            return emulator::Result::error(emulator::ErrorCode::ConfigError, bad + " (eeprom)");
        for (unsigned int i = 0; i < EEPROM_WORDS; i++)
            m_eeprom[i] = (uint16_t)((uint8_t)data[i * 2] | ((uint8_t)data[i * 2 + 1] << 8));
        m_eeprom_valid = true;
    }

    // The microSD socket notifies the controller of card changes.
    const std::string sd_name = str_trim(cd->get_parameter("card", false).value);
    if (!sd_name.empty()) {
        m_sd = dynamic_cast<AZBKSdCard*>(im->dm->get_device_by_name(sd_name, false));
        if (m_sd == nullptr) return emulator::Result::error(emulator::ErrorCode::ConfigError, bad + " (card)");
        m_sd->set_listener(this);
    }

    m_mapper = dynamic_cast<MemoryMapper*>(im->dm->get_device_by_name("mapper", false));
    return emulator::Result::ok();
}

// Reset the command and register state machines as on an STM32 restart.
void AZBKDisk::reset_controller()
{
    m_done = true;
    m_err = false;
    m_big = false;
    m_ie = false;
    m_network = false;
    m_busy = false;
    m_busy_us = 0;
    m_us_acc = 0;
    m_unit = 0;
    m_block = 0;
    m_block_low = false;
    m_errword = 0;
    m_last_out = 0;
    m_buf = BUF_IOBUF;
    m_buf_len = 0;
    clear_regs();
    m_irq_pending = false;
    m_dir_open = false;
    m_dir_valid = false;
    m_dir.clear();
    m_file = CardFile();
    set_length(0);
    update_irq();
}

// The STM32 addresses physical AZ RAM directly at startup and during
// commands 047 (file to RAM) and 044 (screen capture). The БК CPU windows
// do not apply to these transfers. AZBK::load_config() checks is_plain()
// for read/write access with no callbacks. The buffer avoids per-byte
// dispatch. Both startup and 047 call touch_page() once per written page
// so the display can detect changes to cached lines.
//
// All startup fills start and end on page boundaries.
void AZBKDisk::fill_words(uint32_t word, uint32_t count, uint16_t value)
{
    uint8_t * mem = m_board->memory();
    const uint64_t size = m_board->memory_size();
    if (mem == nullptr || ((uint64_t)word + count) * 2 > size) return;
    uint8_t * p = mem + (uint64_t)word * 2;
    for (uint32_t i = 0; i < count; i++) {
        p[i * 2] = (uint8_t)value;
        p[i * 2 + 1] = (uint8_t)(value >> 8);
    }
    const uint64_t first = (uint64_t)word * 2 / AZBK::PAGE_BYTES;
    const uint64_t last = ((uint64_t)word + count) * 2 / AZBK::PAGE_BYTES;
    for (uint64_t pg = first; pg < last; pg++) m_board->touch_page((unsigned int)pg);
}

// Firmware 00019 runs the STM32 startup sequence at power-on and on 037.
// The RAM test writes 64K words of 0x1111 to AZ pages 01000-01037 and 64K
// zeros to 01100-01137. It also clears the shadows of БК screen pages 5
// and 6 (AZ pages 004-007 and 034-037). All other AZ RAM stays intact.
// Then create 0:/TEMP and 0:/SCREENS on the card and mount the AZ.INI disks.
void AZBKDisk::stm_start()
{
    fill_words(0x100000, 0x10000, 0x1111);
    fill_words(0x120000, 0x10000, 0);
    fill_words(0x2000, 0x2000, 0);
    fill_words(0xE000, 0x2000, 0);
    memset(m_iobuf, 0, sizeof(m_iobuf));
    memset(m_cmos, 0, sizeof(m_cmos));
    memset(m_timestamp, 0, sizeof(m_timestamp));
    memset(m_simple_in, 0, sizeof(m_simple_in));
    memset(m_ipdata, 0, sizeof(m_ipdata));
    memset(m_dirrec, 0, sizeof(m_dirrec));
    memset(m_sizecard, 0, sizeof(m_sizecard));
    m_status = 0;
    if (card().present()) {
        card().make_dir("TEMP");
        card().make_dir("SCREENS");
    }
    apply_az_ini();
}

void AZBKDisk::reset(bool cold)
{
    AddressableDevice::reset(cold);
    if (cold) {
        m_clocks = 0;
        m_rtc_shift = 0;
        m_restart_left = 0;
        i_dclo.change(1);
        m_commands = m_refused = 0;
        m_trace.clear();
    }
    m_irq.clear();
    reset_controller();
    if (cold) stm_start();
}

//------------------------------------------------------------- Time ---

uint64_t AZBKDisk::now_seconds() const
{
    const uint64_t elapsed = (m_system_clock != 0) ? m_clocks / m_system_clock : 0;
    return (uint64_t)((int64_t)(m_rtc_start + elapsed) + m_rtc_shift);
}

// MAXIOL's wiki specifies the RT-11 date and time (both 50 and 60 Hz ticks),
// FAT date and time, then year, month, day, weekday, hour, minute and second.
void AZBKDisk::fill_timestamp(uint64_t seconds)
{
    const int64_t days = (int64_t)(seconds / 86400);
    const unsigned int sod = (unsigned int)(seconds % 86400);
    int y, mo, d;
    civil_from_days(days, y, mo, d);
    const unsigned int h = sod / 3600, mi = (sod / 60) % 60, s = sod % 60;
    const int age = y - 1972;
    const unsigned int rt11 = (age >= 0 && age < 128)
        ? (unsigned int)((age & 037) | (d << 5) | (mo << 10) | ((age >> 5) << 14)) : 0;
    const uint32_t t50 = sod * 50u, t60 = sod * 60u;
    m_timestamp[0] = (uint16_t)rt11;
    m_timestamp[1] = (uint16_t)(t50 >> 16);
    m_timestamp[2] = (uint16_t)t50;
    m_timestamp[3] = (uint16_t)(t60 >> 16);
    m_timestamp[4] = (uint16_t)t60;
    m_timestamp[5] = (uint16_t)(y >= 1980 ? (((y - 1980) << 9) | (mo << 5) | d) : 0);
    m_timestamp[6] = (uint16_t)((h << 11) | (mi << 5) | (s / 2));
    m_timestamp[7] = (uint16_t)y;
    m_timestamp[8] = (uint16_t)mo;
    m_timestamp[9] = (uint16_t)d;
    // SimpleIN and the STM32 clock number weekdays from Monday = 1.
    // The epoch, 1970-01-01, was a Thursday.
    m_timestamp[10] = (uint16_t)(((days % 7 + 7 + 3) % 7) + 1);
    m_timestamp[11] = (uint16_t)h;
    m_timestamp[12] = (uint16_t)mi;
    m_timestamp[13] = (uint16_t)s;
}

void AZBKDisk::clock(unsigned int counter)
{
    m_clocks += counter;
    if (m_restart_left > 0) {
        if (m_restart_left > counter) m_restart_left -= counter;
        else {
            // Release the БК from reset. The CPU gets its start address from 177716.
            m_restart_left = 0;
            i_dclo.change(1);
        }
    }
    if (!m_busy || m_system_clock == 0) return;
    m_us_acc += (uint64_t)counter * 1000000ull;
    const uint64_t us = m_us_acc / m_system_clock;
    m_us_acc -= us * m_system_clock;
    if (us >= m_busy_us) {
        m_busy_us = 0;
        finish_long();
    } else
        m_busy_us -= us;
}

unsigned int AZBKDisk::clocks_to_event() const
{
    uint64_t c = UINT_MAX;
    if (m_restart_left > 0) c = std::min<uint64_t>(c, m_restart_left);
    if (m_busy && m_system_clock != 0) {
        const uint64_t need = m_busy_us * m_system_clock;
        const uint64_t clocks = (need > m_us_acc) ? (need - m_us_acc + 999999) / 1000000 : 1;
        c = std::min<uint64_t>(c, std::max<uint64_t>(clocks, 1));
    }
    return (unsigned int)c;
}

//------------------------------------------------------- Interrupts ---

// The БК0011М schematic connects CPU IAKO to both the keyboard controller
// К1801ВП1-014 (IAKI) and ППР1 on the МПИ connector. Keyboard IAKO feeds
// ППР2. A board on ППР1 could answer the same acknowledge as the keyboard,
// so give the keyboard priority over the AZ request. The actual AZBK pin
// remains an open question (Б.11).
void AZBKDisk::update_irq()
{
    const unsigned int ahead = ((i_virq_in.value & 1) == 0) ? (i_vector_in.value & 0xFFFF) : 0;
    m_irq.offer(ahead != 0 ? ahead : (m_irq_pending ? VECTOR : 0));
}

void AZBKDisk::interface_callback(unsigned int callback_id, unsigned int new_value, unsigned int old_value)
{
    (void)old_value;
    if (callback_id == CALLBACK_IAKO) {
        if ((new_value & 0xFFFF) == VECTOR) m_irq_pending = false;
        update_irq();
    } else if (callback_id == CALLBACK_CHAIN) {
        update_irq();
    }
}

//---------------------------------------------------------- Commands ---

HddUnit * AZBKDisk::unit() const
{
    if (m_unit >= UNITS) return nullptr;
    HddUnit * u = m_units[m_unit];
    return (u != nullptr && u->attached()) ? u : nullptr;
}

// Require a mounted image on the selected drive. Otherwise set ERR and 0x8C00.
bool AZBKDisk::mounted()
{
    if (unit() != nullptr) return true;
    m_errword = E_EMPTY;
    m_err = true;
    return false;
}

unsigned int AZBKDisk::csr() const
{
    if (!m_done) return 0;
    return CSR_DONE | (m_err ? CSR_ERR : 0) | (m_big ? CSR_BIG : 0);
}

// Reset both DR state machines and rewind the boot registers. The firmware
// does this on reset and for most long commands.
void AZBKDisk::clear_regs()
{
    m_out_mode = OUT_IDLE;
    m_out.clear();
    m_out_pos = 0;
    m_in = nullptr;
    m_in_target = IN_NONE;
    m_in_size = 0;
    m_in_pos = 0;
    m_boot1 = 0;
    m_boot2 = 0;
}

void AZBKDisk::stream_out(const uint16_t * data, unsigned int count, unsigned int mode)
{
    m_out.assign(data, data + count);
    m_out_pos = 0;
    m_out_mode = mode;
}

void AZBKDisk::stream_in(unsigned int target, uint16_t * data, unsigned int count)
{
    m_in = data;
    m_in_size = count;
    m_in_pos = 0;
    m_in_target = target;
}

// Commands 003 and 006 pad the rest of the input string or block with zeros.
void AZBKDisk::zero_rest_of_input()
{
    if (m_in == nullptr) return;
    for (unsigned int i = m_in_pos; i < m_in_size; i++) m_in[i] = 0;
    m_in_pos = std::max(m_in_pos, m_in_size);
}

// The firmware mount table for 011 has 32 entries of 198 words each.
// Each holds a two-word block count, FAT date and time (left zero here),
// flags (1 assigned, 4 open), attributes and a 386-byte name field.
void AZBKDisk::build_table(std::vector<uint16_t> &out) const
{
    out.assign(UNITS * ENTRY_WORDS, 0);
    for (unsigned int i = 0; i < UNITS; i++) {
        const HddUnit * u = m_units[i];
        if (u == nullptr || !u->attached()) continue;
        uint16_t * e = &out[i * ENTRY_WORDS];
        const uint64_t blocks = const_cast<HddUnit*>(u)->blocks();
        e[0] = (uint16_t)blocks;
        e[1] = (uint16_t)(blocks >> 16);
        e[4] = 5 | (040 << 8);
        const std::string &file = const_cast<HddUnit*>(u)->hdd_image().file_name();
        // Keep the original card mount string while the image name matches.
        // A snapshot restores a copy with the same base name.
        const std::string n = (!m_mount[i].empty()
                               && str_tolower(dsk_tools::get_filename(m_mount_file[i])) == str_tolower(dsk_tools::get_filename(file)))
                            ? m_mount[i] : "0:/" + dsk_tools::get_filename(file);
        uint8_t * name = reinterpret_cast<uint8_t*>(e + 5);
        for (size_t k = 0; k < n.size() && k + 1 < NAME_BYTES; k++) name[k] = (uint8_t)n[k];
    }
}

// Command 015 streams the last selected buffer. If the length exceeds
// its size (023 after 011), pad with zeros. Firmware would read past it.
void AZBKDisk::stream_buffer()
{
    std::vector<uint16_t> data(m_buf_len, 0);
    std::vector<uint16_t> table;
    const uint16_t * src = nullptr;
    unsigned int have = 0;
    switch (m_buf) {
    case BUF_IOBUF:  src = m_iobuf; have = 256; break;
    case BUF_TABLE:  build_table(table); src = table.data(); have = (unsigned int)table.size(); break;
    case BUF_DIRREC: src = m_dirrec; have = DIRREC_WORDS; break;
    case BUF_CMOS:   src = m_cmos; have = 256; break;
    case BUF_SIMPLE: src = m_simple_in; have = 7; break;
    case BUF_LENGTH: src = m_length; have = 2; break;
    default: break;
    }
    for (unsigned int i = 0; i < m_buf_len && i < have; i++) data[i] = src[i];
    stream_out(data.data(), m_buf_len, OUT_STREAM);
}

void AZBKDisk::start_long(unsigned int cmd, uint64_t us)
{
    m_busy_cmd = cmd;
    m_busy = true;
    m_busy_us = std::max<uint64_t>(us, 1);
    m_us_acc = 0;
    m_done = false;
}

// A long command requests an interrupt on completion if IE is set.
void AZBKDisk::finish()
{
    m_done = true;
    if (m_ie) {
        m_irq_pending = true;
        update_irq();
    }
}

void AZBKDisk::command(unsigned int value)
{
    const unsigned int cmd = value & 077;
    m_ie = (value & CSR_IE) != 0;

    // While busy, latch IE (030) but ignore other commands except a network
    // reset. That takes 10-20 us on the board and cannot stop card I/O.
    if (!m_done) {
        if (cmd == 030) return;
        if (cmd == 0 && m_network) {
            m_network = false;
            clear_regs();
            m_err = false;
            m_big = false;
            m_busy_cmd = 0;
            m_busy = true;
            m_busy_us = 15;
            m_us_acc = 0;
        }
        return;
    }

    m_commands++;
    if (m_trace.size() >= 64) m_trace.erase(m_trace.begin());
    m_trace.push_back((uint16_t)(value & 0177));
    m_command = cmd;
    m_err = false;
    m_big = false;

    HddUnit * u;
    uint16_t tmp[3];
    switch (cmd) {
    case 000:   // Reset preserves the directory, open file and buffers.
        clear_regs();
        break;
    case 001:   // Select immediately, even if the drive is empty.
        m_unit = m_arg;
        if (m_unit >= UNITS) {
            m_errword = E_UNIT;
            m_err = true;
        } else if (unit() == nullptr) {
            m_errword = E_EMPTY;
            m_err = true;
        }
        break;
    case 002:   // Set the low word of the block number and clear the high word.
                // Accept the block count itself and reject larger numbers.
        if (!mounted()) break;
        m_block = m_arg & 0177777;
        if (m_block > unit()->blocks()) {
            m_errword = E_BLOCK;
            m_err = true;
        } else
            m_block_low = true;
        break;
    case 012:   // Set the high word only after 002.
        if (!mounted()) break;
        if (!m_block_low) {
            m_err = true;
            break;
        }
        m_block |= (uint32_t)(m_arg & 0177777) << 16;
        if (m_block > unit()->blocks()) {
            m_errword = E_BLOCK;
            m_err = true;
        } else
            m_block_low = false;
        break;
    case 005:
    case 006:
        if (!mounted()) break;
        m_block_low = false;
        if (cmd == 005) {
            m_buf = BUF_IOBUF;
            m_buf_len = 256;
        }
        start_long(cmd, m_block_us);
        return;
    case 007:   // At 65536 blocks or more, return 177777 and set BIG.
    case 017: { // Return the block count in two words.
        u = unit();
        const uint64_t b = (u != nullptr) ? u->blocks() : 0;
        if (cmd == 007) {
            tmp[0] = (uint16_t)std::min<uint64_t>(b, 0177777);
            m_big = b >= 0x10000;
            stream_out(tmp, 1, OUT_SEQ);
        } else {
            tmp[0] = (uint16_t)b;
            tmp[1] = (uint16_t)(b >> 16);
            stream_out(tmp, 2, OUT_SEQ);
        }
        break;
    }
    case 010:   // With IE set, service the network until reset. No interrupt.
        clear_regs();
        if (m_ie) {
            m_network = true;
            m_done = false;
            m_busy = false;
        }
        return;
    case 011:   // Select the mount table for 015.
        m_buf = BUF_TABLE;
        m_buf_len = UNITS * ENTRY_WORDS;
        break;
    case 015:   // Send the selected buffer through DR.
        stream_buffer();
        break;
    case 016:   // Receive a block into the I/O buffer.
        stream_in(IN_IOBUF, m_iobuf, 256);
        m_buf = BUF_IOBUF;
        break;
    case 020:   // Extended diagnostics return two startup status words.
        tmp[0] = tmp[1] = 0;
        stream_out(tmp, 2, OUT_SEQ);
        break;
    case 022:   // DR sends the buffer (after 021, EEPROM status and 255 words).
        stream_out(m_cmos, 256, OUT_STREAM);
        break;
    case 023:   // Start at word 0 for 024, a file name or file data.
        stream_in(IN_CMOS, m_cmos, 256);
        m_buf = BUF_CMOS;
        break;
    case 027:   // STM32 version and board ID (4 for AZБК), highest drive, then zeros.
        tmp[0] = (uint16_t)((m_stm_version << 8) | 4);
        tmp[1] = 037;
        tmp[2] = 0;
        stream_out(tmp, 3, OUT_STICKY);
        break;
    case 030:
        break;
    case 032:
        stream_out(m_timestamp, 14, OUT_STREAM);
        break;
    case 033:
        stream_in(IN_SIMPLE, m_simple_in, 7);
        m_buf = BUF_SIMPLE;
        break;
    case 037:   // Restart the board, the БК and the controller itself.
        m_board->restart();
        reset_controller();
        stm_start();
        m_restart_left = (uint64_t)m_restart_ms * m_system_clock / 1000;
        if (m_restart_left == 0) m_restart_left = 1;
        i_dclo.change(0);
        return;
    case 041:
        stream_out(m_ipdata, 12, OUT_STREAM);
        break;
    case 021: case 024: case 025: case 026: case 031: case 034: case 035: case 036:
    case 040: case 042: case 043:
        clear_regs();
        start_long(cmd, m_command_us);
        return;
    case 003: case 004: case 013: case 014: case 044: case 047:
    case 050: case 051: case 052: case 053: case 054: case 055: case 056: case 057:
        if (card_command(cmd)) return;
        break;
    default:    // 045, 046
        note_unsupported("command " + oct_str(cmd, 3));
        m_err = true;
        break;
    }
}

// Complete a long command.
void AZBKDisk::finish_long()
{
    const unsigned int cmd = m_busy_cmd;
    m_busy = false;
    if (cmd == 0) {             // Reset after network service
        m_done = true;
        return;
    }
    HddUnit * u = unit();
    uint8_t block[512];
    switch (cmd) {
    case 005:
        // At the block count, firmware reads at EOF and leaves the buffer intact.
        if (u == nullptr || m_block >= u->blocks()) break;
        if (!u->read_block(m_block, block)) {
            // A card error halts the firmware with Fatal Error #6 or #7.
            m_err = true;
            break;
        }
        for (unsigned int i = 0; i < 256; i++) m_iobuf[i] = (uint16_t)(block[i * 2] | (block[i * 2 + 1] << 8));
        break;
    case 006:
        // Without a write stream (normally 016), firmware stops with
        // Fatal Error #8. Pad partial input with zeros. Writing at the
        // block count extends the file on the board. Images here stay fixed.
        if (m_in_target == IN_NONE) {
            m_err = true;
        } else {
            zero_rest_of_input();
            if (u != nullptr && m_block < u->blocks()) {
                for (unsigned int i = 0; i < 256; i++) {
                    block[i * 2] = (uint8_t)m_iobuf[i];
                    block[i * 2 + 1] = (uint8_t)(m_iobuf[i] >> 8);
                }
                if (u->is_protected() || !u->write_block(m_block, block)) m_err = true;
            }
        }
        clear_regs();
        break;
    case 021:   // Clear the buffer. Status 0 means EEPROM read, 1 means never written.
        memset(m_cmos, 0, sizeof(m_cmos));
        m_cmos[0] = m_eeprom_valid ? 0 : 1;
        if (m_eeprom_valid) memcpy(m_cmos + 1, m_eeprom, sizeof(m_eeprom));
        break;
    case 024:   // Copy the first 255 buffer words to EEPROM.
        memcpy(m_eeprom, m_cmos, sizeof(m_eeprom));
        m_eeprom_valid = true;
        break;
    case 025:   // Return the Hall of Fame connection error when offline.
    case 026:
        put_cmos_string("{\"RESULT\":\"ERROR\",\"DESCRIPTION\":\"CONNECTION_ERROR\"}");
        break;
    case 031:
        fill_timestamp(now_seconds());
        break;
    case 034: {
        const int y = 2000 + (m_simple_in[0] % 100);
        const uint64_t t = (uint64_t)(days_from_civil(y, m_simple_in[1], m_simple_in[2]) * 86400
                         + m_simple_in[4] * 3600 + m_simple_in[5] * 60 + m_simple_in[6]);
        const uint64_t elapsed = (m_system_clock != 0) ? m_clocks / m_system_clock : 0;
        m_rtc_shift = (int64_t)t - (int64_t)(m_rtc_start + elapsed);
        break;
    }
    case 040:   // No DHCP reply offline. Return zero TCP/IP addresses.
        memset(m_ipdata, 0, sizeof(m_ipdata));
        break;
    case 043:   // Put the MAC address in the first three address buffer words.
        m_ipdata[0] = (uint16_t)(m_mac[0] | (m_mac[1] << 8));
        m_ipdata[1] = (uint16_t)(m_mac[2] | (m_mac[3] << 8));
        m_ipdata[2] = (uint16_t)(m_mac[4] | (m_mac[5] << 8));
        break;
    case 042:   // Without NTP the board's TCP/IP clock starts at the 1970 epoch
                // on power-up. The emulator returns zeros.
        memset(m_timestamp, 0, sizeof(m_timestamp));
        break;
    case 003: open_dir();         break;
    case 013: read_dir();         break;
    case 004: mount();            break;
    case 014: unmount();          break;
    case 050: open_read();        break;
    case 052: read_file_block();  break;
    case 053: open_write();       break;
    case 055: write_file_block(); break;
    case 047: read_into_memory(); break;
    case 044: screenshot();       break;
    case 056: {
        unsigned int total = 0, free = 0;
        card().sizes(total, free);
        m_sizecard[0] = (uint16_t)total;
        m_sizecard[1] = (uint16_t)free;
        break;
    }
    default:
        break;
    }
    finish();
}

//----------------------------------------------------------- microSD card ---

// Read a NUL-terminated string from the word buffer, low byte first.
std::string AZBKDisk::buffer_string(const uint16_t * buffer, unsigned int max_bytes) const
{
    std::string s;
    for (unsigned int i = 0; i < max_bytes; i++) {
        const char c = (char)((i & 1) ? (buffer[i / 2] >> 8) : (buffer[i / 2] & 0xFF));
        if (c == 0) break;
        s += c;
    }
    return s;
}

// Store a NUL-terminated string in the file command buffer and zero the rest.
void AZBKDisk::put_cmos_string(const std::string &s)
{
    memset(m_cmos, 0, sizeof(m_cmos));
    for (size_t i = 0; i < s.size() && i < sizeof(m_cmos) - 1; i++)
        m_cmos[i / 2] |= (uint16_t)((uint8_t)s[i] << ((i & 1) ? 8 : 0));
}

void AZBKDisk::fat_now(uint16_t &date, uint16_t &time) const
{
    const uint64_t s = now_seconds();
    int y, mo, d;
    civil_from_days((int64_t)(s / 86400), y, mo, d);
    const unsigned int sod = (unsigned int)(s % 86400);
    date = (uint16_t)((y >= 1980 && y < 2108) ? (((y - 1980) << 9) | (mo << 5) | d) : 0);
    time = (uint16_t)(((sod / 3600) << 11) | (((sod / 60) % 60) << 5) | ((sod % 60) / 2));
}

// FatFs treats repeated separators as one. Collapse them because the
// snapshot parser would read "//" in a value as the start of a comment.
static std::string collapse_separators(const std::string &s)
{
    std::string out;
    for (size_t i = 0; i < s.size(); i++) {
        const bool sep = (s[i] == '/' || s[i] == '\\');
        if (sep && !out.empty() && (out[out.size() - 1] == '/' || out[out.size() - 1] == '\\')) continue;
        out += s[i];
    }
    return out;
}

// Return true if a card command started a transfer that finish_long() completes.
bool AZBKDisk::card_command(unsigned int cmd)
{
    if (!card().present()) {
        m_err = true;
        return false;
    }
    switch (cmd) {
    case 013:       // Fail immediately if no directory is open.
        if (!m_dir_open) {
            m_errword = E_NODIR;
            m_err = true;
            return false;
        }
        m_buf = BUF_DIRREC;
        m_buf_len = DIRREC_WORDS;
        start_long(cmd, m_command_us);
        return true;
    case 051:       // Length from 050 or 054, zero after 053 or a failed open.
        stream_out(m_length, 2, OUT_STREAM);
        return false;
    case 054:       // Receive the write length as two words via DR.
        stream_in(IN_LENGTH, m_length, 2);
        m_buf = BUF_LENGTH;
        return false;
    case 057:
        stream_out(m_sizecard, 2, OUT_STREAM);
        return false;
    case 003:
    case 004:
    case 014:       // Commands 003, 004 and 014 leave both DR state machines intact.
        start_long(cmd, m_command_us);
        return true;
    default:
        break;
    }
    clear_regs();
    switch (cmd) {
    case 052:
    case 055:
        start_long(cmd, m_block_us);
        return true;
    case 047: {     // Allow one card transfer per 512 bytes, rounding up.
        const uint64_t blocks = m_file.open ? ((uint64_t)length() + 511) / 512 : 0;
        start_long(cmd, m_command_us + blocks * m_block_us);
        return true;
    }
    case 044: {
        std::vector<Region> regions;
        screen_plan(regions);
        uint64_t words = 0;
        for (size_t i = 0; i < regions.size(); i++) words += regions[i].words;
        start_long(cmd, m_command_us + (words * 2 + 1024 + 511) / 512 * m_block_us);
        return true;
    }
    default:        // 050, 053, 056
        start_long(cmd, m_command_us);
        return true;
    }
}

// Command 003 reads the directory path from the 016 block buffer. It
// requires an active write stream (016 or another) and pads it with zeros.
// Report the result in the error word with CSR bit 15 clear. A failed
// lookup leaves a previously open directory marked open but invalid for 013.
void AZBKDisk::open_dir()
{
    if (m_in_target == IN_NONE) {
        m_errword = E_NO016;
        return;
    }
    zero_rest_of_input();
    m_dir.clear();
    m_dir_pos = 0;
    std::string path;
    int result = AzSdCard::parse(buffer_string(m_iobuf, 512), path);
    if (result == AzSdCard::FR_OK) result = card().list(path, m_dir);
    if (result != AzSdCard::FR_OK) {
        m_dir.clear();
        m_dir_valid = false;
        m_errword = (uint16_t)(E_DIR | result);
        return;
    }
    m_dir_path = path;
    m_dir_open = true;
    m_dir_valid = true;
    m_errword = 0;
}

// Command 013 prepares a 12-word FatFs FILINFO for 015. Short names only.
// The fields are size (two words), FAT date and time, attributes and a
// NUL-terminated "NAME.EXT" (13 bytes). At the end, f_readdir clears just
// the first name byte of the previous entry. The board omits "." and "..".
void AZBKDisk::read_dir()
{
    m_errword = 0;
    if (!m_dir_valid) {
        m_errword = (uint16_t)(E_DIR | 9);      // FR_INVALID_OBJECT
        return;
    }
    if (m_dir_pos >= m_dir.size()) {
        m_dirrec[4] &= 0x00FF;
        return;
    }
    const AzSdCard::Entry &e = m_dir[m_dir_pos++];
    uint8_t rec[DIRREC_WORDS * 2] = {};
    rec[0] = (uint8_t)e.size;
    rec[1] = (uint8_t)(e.size >> 8);
    rec[2] = (uint8_t)(e.size >> 16);
    rec[3] = (uint8_t)(e.size >> 24);
    rec[4] = (uint8_t)e.date;
    rec[5] = (uint8_t)(e.date >> 8);
    rec[6] = (uint8_t)e.time;
    rec[7] = (uint8_t)(e.time >> 8);
    rec[8] = e.dir ? 020 : 040;         // FAT directory or archive attribute
    for (size_t k = 0; k < e.name.size() && k < 12; k++) rec[9 + k] = (uint8_t)e.name[k];
    for (unsigned int w = 0; w < DIRREC_WORDS; w++) m_dirrec[w] = (uint16_t)(rec[w * 2] | (rec[w * 2 + 1] << 8));
}

// Extract one byte from the block buffer, low byte first.
static unsigned int iobuf_byte(const uint16_t * b, unsigned int i)
{
    return (i & 1) ? (b[i / 2] >> 8) & 0xFF : b[i / 2] & 0xFF;
}

// Command 004 parses "Dnn=path" in the block buffer. Require two digits
// (first 0-3) and a NUL within 384 bytes. Uppercase card paths starting
// with '0'. The result goes in the error word with CSR bit 15 clear.
// The board also tries network paths (A, N, P, R, S) and other drives.
// Offline they leave the drive empty without an error. This command
// does not update AZ.INI.
void AZBKDisk::mount()
{
    const unsigned int c0 = (unsigned int)path_char((char)iobuf_byte(m_iobuf, 0));
    if (c0 != 'D') {
        m_errword = E_NOT_D;
        return;
    }
    const unsigned int d1 = iobuf_byte(m_iobuf, 1), d2 = iobuf_byte(m_iobuf, 2);
    if (d1 < '0' || d1 > '3' || d2 < '0' || d2 > '9') {
        m_errword = E_UNIT;
        return;
    }
    const unsigned int n = (d1 - '0') * 10 + (d2 - '0');
    // Firmware accepts 32 and writes past its table. Reject it here.
    if (n >= UNITS) {
        m_errword = E_RANGE;
        return;
    }
    if (m_units[n] != nullptr && m_units[n]->attached()) {
        m_errword = E_OPEN;
        return;
    }
    if (iobuf_byte(m_iobuf, 3) != '=') {
        m_errword = E_NO_EQ;
        return;
    }
    const bool local = iobuf_byte(m_iobuf, 4) == '0';
    std::string path;
    bool ended = false;
    for (unsigned int k = 0; k < 384; k++) {
        const char c = (char)iobuf_byte(m_iobuf, 4 + k);
        if (c == 0) {
            ended = true;
            break;
        }
        path += local ? path_char(c) : c;
    }
    if (!ended) {
        m_errword = E_LONG;
        return;
    }
    m_errword = 0;
    if (!local) return;
    // A local image needs a drive present in this machine's configuration.
    if (m_units[n] == nullptr) {
        m_errword = E_RANGE;
        return;
    }
    std::string p, host;
    const std::vector<uint8_t> * data = nullptr;
    if (AzSdCard::parse(path, p) != AzSdCard::FR_OK || p.empty() || !card().mount_source(p, host, data)) {
        m_errword = E_STAT;
        return;
    }
    if (!mount_unit(n, path)) m_errword = (uint16_t)(E_FOPEN | AzSdCard::FR_DENIED);
}

// A drive mounted by 004 or AZ.INI still belongs to the card if its image
// name matches. A different image may have come from the GUI or a script.
bool AZBKDisk::card_mounted(unsigned int n) const
{
    if (n >= UNITS || m_mount_path[n].empty() || m_units[n] == nullptr || !m_units[n]->attached()) return false;
    const std::string file = dsk_tools::get_filename(const_cast<HddUnit*>(m_units[n])->hdd_image().file_name());
    return str_tolower(m_mount_file[n]) == str_tolower(file);
}

// Mount a card path ("0:/...") on free drive n. Use the card overlay or
// a host file, enabling host writes only when the card allows them.
bool AZBKDisk::mount_unit(unsigned int n, const std::string &text)
{
    const std::string given = collapse_separators(str_trim(text));
    std::string path, host;
    const std::vector<uint8_t> * data = nullptr;
    if (n >= UNITS || m_units[n] == nullptr || m_units[n]->attached()
        || AzSdCard::parse(given, path) != AzSdCard::FR_OK || path.empty()
        || !card().mount_source(path, host, data))
        return false;
    const bool ok = (data != nullptr) ? m_units[n]->attach_data("0:/" + path, *data)
                                      : m_units[n]->attach_file(host, card().writes_host());
    if (!ok) return false;
    m_mount[n] = given;
    m_mount_file[n] = dsk_tools::get_filename(m_units[n]->hdd_image().file_name());
    m_mount_path[n] = path;
    m_mount_writes[n] = m_units[n]->writes();
    return true;
}

// Unmount drive n. Keep guest changes to a volatile card image as a file
// in the card's in-memory overlay (up to 32 MiB).
void AZBKDisk::drop_unit(unsigned int n)
{
    if (n >= UNITS || m_units[n] == nullptr) return;
    HddUnit * u = m_units[n];
    // Use the write policy in effect when the image was opened. A later
    // change to the card switch must not discard the guest's writes.
    if (card_mounted(n) && u->hdd_image().is_volatile() && u->writes() != m_mount_writes[n]) {
        std::vector<uint8_t> image;
        uint16_t date, time;
        fat_now(date, time);
        if (u->hdd_image().contents(image)) {
            // Trim sector padding to the original file size.
            uint32_t size = 0;
            if (card().file_size(m_mount_path[n], size) == AzSdCard::FR_OK && size <= image.size()) image.resize(size);
            card().store(m_mount_path[n], image, date, time);
        }
    }
    u->detach();
    m_mount[n].clear();
    m_mount_file[n].clear();
    m_mount_path[n].clear();
}

// Follow the firmware's AZ.INI parser. Drop spaces and \r, skip lines
// starting with ';' and process only lines terminated by \n.
// [NETWORK] accepts MAC=000E35220B01. In [DISKS], "Dn=path" accepts one
// or more decimal digits for a drive below 32 and a path shorter than
// 384 bytes. Uppercase card paths starting with '0'.
// Mount each listed image. Keep the current image when the card path
// matches so guest writes survive a restart. Drop unlisted card mounts.
// Keep unlisted images supplied by the configuration or GUI. The physical
// board has no other image source for those drives.
//
// Where the board would display a Fatal Error and stop, keep running.
// Skip entries outside a section (#12), malformed entries (#13) and
// overlong paths (#14). A missing card file (#15) leaves the drive empty.
// Ignore unconfigured drives (D4 and up here). The configuration supplies
// the ROM slots and logo, so skip [ROM] and [LOGO]. The emulator also
// ignores [BOOT] and [ALTBOOT].
void AZBKDisk::apply_az_ini()
{
    memcpy(m_mac, DEFAULT_MAC, sizeof(m_mac));
    AzSdCard &c = card();
    uint32_t size = 0;
    if (!c.present() || c.file_size("AZ.INI", size) != AzSdCard::FR_OK || size == 0 || size > 65536) return;
    std::vector<uint8_t> raw(size);
    if (!c.read("AZ.INI", 0, raw.data(), size)) return;
    std::map<unsigned int, std::string> disks;
    std::string section, line;
    for (size_t pos = 0; pos < raw.size(); pos++) {
        const char ch = (char)raw[pos];
        if (ch == ' ' || ch == '\r') continue;
        if (ch != '\n') {
            if (line.size() < 512) line += ch;
            continue;
        }
        const std::string l = line;
        line.clear();
        if (l.empty() || l[0] == ';') continue;
        if (l[0] == '[') {
            const size_t close = l.find(']');
            section = str_toupper(l.substr(1, close == std::string::npos ? std::string::npos : close - 1));
            continue;
        }
        if (section == "NETWORK") {
            if (str_toupper(l.substr(0, 4)) == "MAC=" && l.size() >= 16) {
                uint8_t mac[6];
                bool ok = true;
                for (unsigned int i = 0; i < 6 && ok; i++) {
                    unsigned int v = 0;
                    for (unsigned int k = 0; k < 2; k++) {
                        const char h = l[4 + i * 2 + k];
                        const int dgt = (h >= '0' && h <= '9') ? h - '0' : (h >= 'A' && h <= 'F') ? h - 'A' + 10
                                      : (h >= 'a' && h <= 'f') ? h - 'a' + 10 : -1;
                        if (dgt < 0) ok = false;
                        v = v * 16 + (unsigned int)(dgt < 0 ? 0 : dgt);
                    }
                    mac[i] = (uint8_t)v;
                }
                if (ok) memcpy(m_mac, mac, sizeof(m_mac));
            }
            continue;
        }
        if (section != "DISKS" || path_char(l[0]) != 'D') continue;
        size_t i = 1;
        unsigned int n = 0;
        while (i < l.size() && l[i] >= '0' && l[i] <= '9') {
            n = std::min(n * 10 + (unsigned int)(l[i] - '0'), 1000u);
            i++;
        }
        if (i == 1 || n >= UNITS || i >= l.size() || l[i] != '=') continue;
        std::string path = l.substr(i + 1);
        if (path.size() >= 384) continue;
        if (!path.empty() && path[0] == '0')
            for (size_t k = 0; k < path.size(); k++) path[k] = path_char(path[k]);
        disks[n] = collapse_separators(path);
    }
    for (unsigned int n = 0; n < UNITS; n++) {
        if (m_units[n] == nullptr) continue;
        std::map<unsigned int, std::string>::const_iterator it = disks.find(n);
        if (it == disks.end()) {
            if (card_mounted(n)) drop_unit(n);
            continue;
        }
        std::string want;
        if (AzSdCard::parse(it->second, want) != AzSdCard::FR_OK || want.empty()) continue;
        if (card_mounted(n) && m_mount_path[n] == want) {
            m_mount[n] = it->second;
            continue;
        }
        if (m_units[n]->attached()) drop_unit(n);
        mount_unit(n, it->second);
    }
}

// Command 014 takes "Dnn" from the block buffer, with exactly two digits
// as in 004. It ignores the drive number in DR. Report the result in the
// error word with CSR bit 15 clear. Firmware ORs successive parse errors
// into the startup status. For a volatile card image, keep guest writes
// in the card overlay as a file of up to 32 MiB.
void AZBKDisk::unmount()
{
    if (path_char((char)iobuf_byte(m_iobuf, 0)) != 'D') {
        m_status |= E_NOT_D;
        m_errword = m_status;
        return;
    }
    const unsigned int d1 = iobuf_byte(m_iobuf, 1), d2 = iobuf_byte(m_iobuf, 2);
    if (d1 < '0' || d1 > '3' || d2 < '0' || d2 > '9') {
        m_status |= E_UNIT;
        m_errword = m_status;
        return;
    }
    const unsigned int n = (d1 - '0') * 10 + (d2 - '0');
    if (n >= UNITS) {
        m_errword = E_RANGE;
        return;
    }
    if (m_units[n] == nullptr || !m_units[n]->attached()) {
        m_errword = E_NOT_OPEN;
        return;
    }
    drop_unit(n);
    m_errword = 0;
}

// Read up to count bytes at pos from the file opened by 050. Like f_read,
// stop at EOF. Cache the size at open to avoid listing directories per block.
uint32_t AZBKDisk::read_file(uint32_t pos, uint8_t * buffer, uint32_t count)
{
    if (!m_file.open || m_file.write || pos >= m_file.size) return 0;
    const uint32_t n = std::min(count, m_file.size - pos);
    return card().read(m_file.path, pos, buffer, n) ? n : 0;
}

// Command 050 takes up to 256 bytes of the file name from the 023 buffer.
// On failure, 051 returns length zero. Firmware evaluates 1 << 31 + code
// as 1 << (31 + code). The wiki describes the error code with bit 31 set.
void AZBKDisk::open_read()
{
    m_file = CardFile();
    set_length(0);
    std::string path;
    uint32_t size = 0;
    int result = AzSdCard::parse(buffer_string(m_cmos, 256), path);
    if (result == AzSdCard::FR_OK) result = path.empty() ? AzSdCard::FR_INVALID_NAME : card().file_size(path, size);
    if (result != AzSdCard::FR_OK) return;
    m_file.open = true;
    m_file.path = path;
    m_file.size = size;
    set_length(size);
}

// Command 052 reads up to 512 bytes at the current position. Clear the
// buffer first if fewer remain. Close the file at the recorded length.
void AZBKDisk::read_file_block()
{
    const uint32_t remaining = length() - m_file.pos;
    const uint32_t want = std::min<uint32_t>(remaining, 512);
    if (want < 512) memset(m_cmos, 0, sizeof(m_cmos));
    uint8_t block[512];
    const uint32_t got = read_file(m_file.pos, block, want);
    for (uint32_t i = 0; i < got; i++) {
        if (i & 1) m_cmos[i / 2] = (uint16_t)((m_cmos[i / 2] & 0x00FF) | (block[i] << 8));
        else m_cmos[i / 2] = (uint16_t)((m_cmos[i / 2] & 0xFF00) | block[i]);
    }
    m_file.pos += got;
    if (m_file.pos >= length()) m_file.open = false;
}

// Command 053 creates or truncates the file now. Its length stays zero until 054.
void AZBKDisk::open_write()
{
    m_file = CardFile();
    set_length(0);
    std::string path;
    int result = AzSdCard::parse(buffer_string(m_cmos, 256), path);
    if (result == AzSdCard::FR_OK) {
        uint16_t date, time;
        fat_now(date, time);
        result = path.empty() ? AzSdCard::FR_INVALID_NAME : card().create(path, date, time);
    }
    if (result != AzSdCard::FR_OK) return;
    m_file.open = true;
    m_file.write = true;
    m_file.path = path;
}

// Command 055 appends up to 512 bytes from the buffer. Stop at the length
// set by 054 and close the file when that length is reached.
void AZBKDisk::write_file_block()
{
    const uint32_t remaining = length() - m_file.pos;
    const uint32_t n = std::min<uint32_t>(remaining, 512);
    uint32_t put = 0;
    if (m_file.open && m_file.write && n > 0) {
        uint8_t block[512];
        for (unsigned int i = 0; i < 256; i++) {
            block[i * 2] = (uint8_t)m_cmos[i];
            block[i * 2 + 1] = (uint8_t)(m_cmos[i] >> 8);
        }
        if (card().append(m_file.path, block, n)) put = n;
    }
    m_file.pos += put;
    if (m_file.pos >= length()) m_file.open = false;
}

// Command 047 copies the file opened by 050 to physical AZ RAM. Firmware
// computes the word address as (word 0 + word 1) << 16. The wiki's low/high
// word pair agrees when word 0 is zero. The address must be in the range
// 0x100000..0x800000. The limit check adds the byte length from 050 to
// the word address and rejects sums above 0x800000. Buffer word 0 reports
// success (0), bad address (1), bad length (2) or read error (3). The rest
// holds the last block read. For a tail shorter than 512 bytes, firmware
// uses the wrong buffer, writing zeros for each remaining whole word.
void AZBKDisk::read_into_memory()
{
    const uint32_t word = ((uint32_t)m_cmos[0] + m_cmos[1]) << 16;
    if ((int32_t)word < 0x100000 || (int32_t)word > 0x800000) {
        m_cmos[0] = 1;
        return;
    }
    const uint32_t len = length();
    if (len == 0 || (uint64_t)len + word > 0x800000) {
        m_cmos[0] = 2;
        return;
    }
    uint8_t * mem = m_board->memory();
    uint64_t byte = (uint64_t)word * 2;
    const uint64_t first = byte;
    uint32_t left = len;
    bool failed = false;
    // Read the card once, then process the data in blocks as firmware does.
    const uint32_t blocks = (len + 511) / 512;
    std::vector<uint8_t> data((size_t)blocks * 512, 0);
    const uint32_t have = read_file(m_file.pos, data.data(), blocks * 512);
    uint32_t taken = 0;
    while (left > 0 && !failed) {
        const uint32_t part = std::min<uint32_t>(left, 512);
        if (!m_file.open || m_file.write) {
            failed = true;
            break;
        }
        const uint32_t got = (have > taken) ? std::min<uint32_t>(512, have - taken) : 0;
        const uint8_t * block = data.data() + taken;
        taken += got;
        m_file.pos += got;
        for (uint32_t i = 0; i < got; i++) {
            if (i & 1) m_cmos[i / 2] = (uint16_t)((m_cmos[i / 2] & 0x00FF) | (block[i] << 8));
            else m_cmos[i / 2] = (uint16_t)((m_cmos[i / 2] & 0xFF00) | block[i]);
        }
        // A short read within a full block leaves the previous buffer tail intact.
        const uint32_t bytes = (part == 512) ? 512 : (part & ~1u);
        if (byte + bytes > m_board->memory_size()) break;
        if (part == 512) {
            for (unsigned int i = 0; i < 256; i++) {
                mem[byte + i * 2] = (uint8_t)m_cmos[i];
                mem[byte + i * 2 + 1] = (uint8_t)(m_cmos[i] >> 8);
            }
        } else
            memset(mem + byte, 0, bytes);
        byte += bytes;
        left -= part;
    }
    for (uint64_t p = first / AZBK::PAGE_BYTES; byte > first && p <= (byte - 1) / AZBK::PAGE_BYTES; p++)
        m_board->touch_page((unsigned int)p);
    if (failed) {
        m_cmos[0] = 3;
        return;
    }
    m_file.open = false;
    m_cmos[0] = 0;
}

// Command 044 selects physical AZ RAM regions from the header on page 076
// (MAXIOL wiki). Firmware ignores the 0240 tag. Try the word address and
// word count first (two words each, count 1..0x100000), then the start page
// and page count (1..512). Otherwise use the saved video registers. Bits
// 15-12 of the 177230 copy select the roll length (8192 words for values
// 12 and up). Capture layer 0 or all three layers in multilayer mode.
void AZBKDisk::screen_plan(std::vector<Region> &regions) const
{
    regions.clear();
    const uint8_t * mem = m_board->memory();
    const uint32_t base = 076 * AZBK::PAGE_BYTES;
    if (mem == nullptr || base + 1024 > m_board->memory_size()) return;
    uint16_t h[40];
    for (unsigned int i = 0; i < 40; i++) h[i] = (uint16_t)(mem[base + i * 2] | (mem[base + i * 2 + 1] << 8));
    const uint32_t address = (uint32_t)h[1] | ((uint32_t)h[2] << 16);
    const uint32_t length = (uint32_t)h[3] | ((uint32_t)h[4] << 16);
    if (length != 0 && length <= 0x100000) {
        regions.push_back(Region{address, length});
    } else if (h[6] > 0 && h[6] <= 0x200) {
        regions.push_back(Region{(uint32_t)h[5] << 11, (uint32_t)h[6] << 11});
    } else {
        const unsigned int mode = h[29];
        const unsigned int roll = (mode >> 12) & 15;
        const uint32_t words = (roll < 12) ? AZBKVga::ROLL_WORDS[roll] : 0x2000;
        regions.push_back(Region{(uint32_t)h[30] << 11, words});
        if (mode & 4) {
            regions.push_back(Region{(uint32_t)h[31] << 11, words});
            regions.push_back(Region{(uint32_t)h[32] << 11, words});
        }
    }
}

// Command 044 writes the first KiB of page 076 followed by the selected
// regions. If the name in the 023 buffer is shorter than 10 characters,
// firmware replaces it with 0:/SCREENS/DDHHMMSS.SCR using the board clock.
// On open failure the buffer contains "ERROR <code> f_open <name>".
// Skip regions of 256 words or fewer, keeping the header. Addresses wrap
// at the RAM size (32 MiB for a 24-bit word address).
void AZBKDisk::screenshot()
{
    std::string name = buffer_string(m_cmos, 512);
    if (name.size() < 10) {
        const uint64_t s = now_seconds();
        int y, mo, d;
        civil_from_days((int64_t)(s / 86400), y, mo, d);
        const unsigned int sod = (unsigned int)(s % 86400);
        char buf[40];
        std::snprintf(buf, sizeof(buf), "0:/SCREENS/%02d%02u%02u%02u.SCR", d, sod / 3600, (sod / 60) % 60, sod % 60);
        name = buf;
        put_cmos_string(name);
    }
    std::string path;
    uint16_t date, time;
    fat_now(date, time);
    int result = AzSdCard::parse(name, path);
    if (result == AzSdCard::FR_OK) result = path.empty() ? AzSdCard::FR_INVALID_NAME : card().create(path, date, time);
    if (result != AzSdCard::FR_OK) {
        put_cmos_string("ERROR " + std::to_string(result) + " f_open " + name);
        return;
    }
    std::vector<Region> regions;
    screen_plan(regions);
    const uint8_t * mem = m_board->memory();
    const uint64_t size = m_board->memory_size();
    card().append(path, mem + 076 * AZBK::PAGE_BYTES, 1024);
    std::vector<uint8_t> data;
    for (size_t i = 0; i < regions.size(); i++) {
        if (regions[i].words <= 256) continue;
        data.resize((size_t)regions[i].words * 2);
        for (uint32_t w = 0; w < regions[i].words; w++) {
            const uint64_t b = ((uint64_t)(regions[i].word + w) * 2) % size;
            data[w * 2] = mem[b];
            data[w * 2 + 1] = mem[b + 1];
        }
        card().append(path, data.data(), (uint32_t)data.size());
    }
}

//------------------------------------------------------- Bus access ---

// Only CSR responds while the controller is busy.
bool AZBKDisk::refused()
{
    if (m_done) return false;
    m_refused++;
    if (m_mapper != nullptr) m_mapper->no_device = true;
    return true;
}

// Reading DR past a stream sets ERR and ends the stream. After a short reply
// DR returns the error word. Command 027 keeps repeating its final word.
uint16_t AZBKDisk::dr_read()
{
    switch (m_out_mode) {
    case OUT_STREAM:
        if (m_out_pos < m_out.size()) return m_last_out = m_out[m_out_pos++];
        m_out_mode = OUT_IDLE;
        m_err = true;
        return m_last_out = 0;
    case OUT_SEQ:
        if (m_out_pos < m_out.size()) {
            m_last_out = m_out[m_out_pos++];
            if (m_out_pos >= m_out.size()) m_out_mode = OUT_IDLE;
            return m_last_out;
        }
        m_out_mode = OUT_IDLE;
        break;
    case OUT_STICKY:
        if (m_out_pos < m_out.size()) m_last_out = m_out[m_out_pos++];
        return m_last_out;
    default:
        break;
    }
    return m_last_out = m_errword;
}

uint16_t AZBKDisk::dr_peek() const
{
    switch (m_out_mode) {
    case OUT_STREAM: return (m_out_pos < m_out.size()) ? m_out[m_out_pos] : 0;
    case OUT_SEQ:    if (m_out_pos < m_out.size()) return m_out[m_out_pos]; break;
    case OUT_STICKY: return (m_out_pos < m_out.size()) ? m_out[m_out_pos] : m_last_out;
    default: break;
    }
    return m_errword;
}

// A CPU starting at 0177224 or 0177226 executes the boot register output
// on machines without an AZ ROM. BOOT1 supplies BR . three times, MTPS
// -(PC) with operand 340 and a branch to 177220. CSR and DR then supply
// the loader named by B4= in AZ.INI [ALTBOOT]. BOOT2 supplies MTPS,
// MOV -(PC),R0 and the words of the B6= file. The БК boots the BIOS from
// ROM without these files. Here BOOT1 repeats the last BR and BOOT2
// returns zeros in place of the loaders.
static const uint16_t BOOT1_WORDS[] = { 0777, 0777, 0777, 0106447, 0340, 0775 };
static const uint16_t BOOT2_WORDS[] = { 0106447, 0340, 014700 };

uint16_t AZBKDisk::boot_read(bool second, bool peek)
{
    unsigned int &pos = second ? m_boot2 : m_boot1;
    const uint16_t * w = second ? BOOT2_WORDS : BOOT1_WORDS;
    const unsigned int n = second ? 3 : 6;
    const uint16_t v = (pos < n) ? w[pos] : (second ? 0 : 0775);
    if (!peek && pos < n) pos++;
    return v;
}

unsigned int AZBKDisk::get_value_word(unsigned int address)
{
    const unsigned int a = address & ~1u;
    if (a == R_CSR) return csr();
    if (refused()) return 0177777;
    if (a == R_DR) return dr_read();
    if (a == R_BOOT1) return boot_read(false, false);
    if (a == R_BOOT2) return boot_read(true, false);
    return 0177777;
}

unsigned int AZBKDisk::get_value(unsigned int address)
{
    const unsigned int v = get_value_word(address);
    return (address & 1) ? (v >> 8) & 0xFF : v & 0xFF;
}

unsigned int AZBKDisk::get_direct(unsigned int address)
{
    const unsigned int a = address & ~1u;
    unsigned int v;
    if (a == R_CSR) v = csr();
    else if (a == R_DR) v = dr_peek();
    else if (a == R_BOOT1) v = boot_read(false, true);
    else if (a == R_BOOT2) v = boot_read(true, true);
    else v = 0;
    return (address & 1) ? (v >> 8) & 0xFF : v & 0xFF;
}

void AZBKDisk::set_value_word(unsigned int address, unsigned int value, bool force)
{
    (void)force;
    const unsigned int a = address & ~1u;
    value &= 0177777;
    if (a == R_CSR) {
        command(value);
        return;
    }
    if (refused()) return;
    if (a != R_DR) return;
    // Until clear_regs() resets the stream, DR writes leave the command
    // argument alone. Excess words set ERR here. Firmware writes past the buffer.
    if (m_in_target != IN_NONE) {
        if (m_in != nullptr && m_in_pos < m_in_size) m_in[m_in_pos] = (uint16_t)value;
        else m_err = true;
        if (m_in_pos < 0x10000) m_in_pos++;
        return;
    }
    m_arg = value;
}

// The controller accepts only word writes to its registers.
void AZBKDisk::set_value(unsigned int address, unsigned int value, bool force)
{
    (void)address;
    (void)value;
    (void)force;
    note_unsupported("byte write");
}

//---------------------------------------------------------- Saved state ---

void AZBKDisk::save_state(StateWriter &w)
{
    AddressableDevice::save_state(w);
    w.b("done", m_done);
    w.b("error", m_err);
    w.b("big", m_big);
    w.b("ie", m_ie);
    w.b("network", m_network);
    w.b("irq_pending", m_irq_pending);
    w.u("offered", m_irq.offered(), 16);
    w.u("arg", m_arg, 16);
    w.u("command", m_command, 8);
    w.n("unit_no", m_unit);
    w.n("block", m_block);
    w.b("block_low", m_block_low);
    w.u("errword", m_errword, 16);
    w.u("status", m_status, 16);
    w.b("busy", m_busy);
    w.u("busy_command", m_busy_cmd, 8);
    w.n64("busy_us", m_busy_us);
    w.n64("us_acc", m_us_acc);
    w.n64("restart_left", m_restart_left);
    w.n64("clocks", m_clocks);
    w.n64("rtc_shift", (uint64_t)m_rtc_shift);
    w.array("iobuf", m_iobuf, 256);
    w.array("cmos", m_cmos, 256);
    w.array("eeprom", m_eeprom, EEPROM_WORDS);
    w.b("eeprom_valid", m_eeprom_valid);
    w.array("timestamp", m_timestamp, 14);
    w.array("simple_in", m_simple_in, 7);
    w.array("ipdata", m_ipdata, 12);
    w.array("mac", m_mac, 6);
    w.n("buf", m_buf);
    w.n("buf_len", m_buf_len);
    w.n("out_mode", m_out_mode);
    if (!m_out.empty()) w.array("out", m_out.data(), m_out.size());
    w.n("out_size", (uint32_t)m_out.size());
    w.n("out_pos", m_out_pos);
    w.u("last_out", m_last_out, 16);
    w.n("in_target", m_in_target);
    w.n("in_size", m_in_size);
    w.n("in_pos", m_in_pos);
    w.n("boot1", m_boot1);
    w.n("boot2", m_boot2);
    w.n("commands", m_commands);
    w.b("dir_open", m_dir_open);
    w.b("dir_valid", m_dir_valid);
    w.s("dir_path", m_dir_path);
    w.n("dir_pos", m_dir_pos);
    w.array("dirrec", m_dirrec, DIRREC_WORDS);
    for (unsigned int i = 0; i < UNITS; i++) {
        if (m_mount[i].empty()) continue;
        const std::string k = std::to_string(i);
        w.s(("mount_" + k).c_str(), m_mount[i]);
        w.s(("mount_file_" + k).c_str(), m_mount_file[i]);
        w.s(("mount_path_" + k).c_str(), m_mount_path[i]);
        w.n(("mount_writes_" + k).c_str(), m_mount_writes[i]);
    }
    w.b("file_open", m_file.open);
    w.b("file_write", m_file.write);
    w.s("file_path", m_file.path);
    w.n("file_size", m_file.size);
    w.n("file_pos", m_file.pos);
    w.array("length", m_length, 2);
    w.array("sizecard", m_sizecard, 2);
}

emulator::Result AZBKDisk::load_state(const StateReader &r)
{
    emulator::Result res = AddressableDevice::load_state(r);
    if (!res) return res;
    r.b("done", m_done);
    r.b("error", m_err);
    m_big = false;
    r.b("big", m_big);
    r.b("ie", m_ie);
    r.b("network", m_network);
    r.b("irq_pending", m_irq_pending);
    unsigned int offered = 0;
    if (r.u("offered", offered)) m_irq.set_offered(offered);
    r.u("arg", m_arg);
    r.u("command", m_command);
    // Older snapshots stored the drive number plus one, with zero for no selection.
    unsigned int unit = 0;
    if (r.u("unit_no", unit)) m_unit = unit;
    else if (r.u("unit", unit)) m_unit = (unit >= 1) ? unit - 1 : 0;
    r.u("block", m_block);
    r.b("block_low", m_block_low);
    unsigned int v = 0;
    m_errword = 0;
    if (r.u("errword", v)) m_errword = (uint16_t)v;
    m_status = 0;
    if (r.u("status", v)) m_status = (uint16_t)v;
    r.b("busy", m_busy);
    r.u("busy_command", m_busy_cmd);
    r.n64("busy_us", m_busy_us);
    r.n64("us_acc", m_us_acc);
    r.n64("restart_left", m_restart_left);
    r.n64("clocks", m_clocks);
    uint64_t shift = 0;
    if (r.n64("rtc_shift", shift)) m_rtc_shift = (int64_t)shift;
    r.array("iobuf", m_iobuf, 256);
    r.array("cmos", m_cmos, 256);
    // Older snapshots used a separate input buffer for 023, consumed by 024.
    r.array("eeprom_in", m_cmos, EEPROM_WORDS);
    r.array("eeprom", m_eeprom, EEPROM_WORDS);
    r.b("eeprom_valid", m_eeprom_valid);
    r.array("timestamp", m_timestamp, 14);
    r.array("simple_in", m_simple_in, 7);
    r.array("ipdata", m_ipdata, 12);
    memcpy(m_mac, DEFAULT_MAC, sizeof(m_mac));
    r.array("mac", m_mac, 6);
    m_buf = BUF_IOBUF;
    m_buf_len = 256;
    r.u("buf", m_buf);
    r.u("buf_len", m_buf_len);
    if (m_buf > BUF_LENGTH) m_buf = BUF_IOBUF;
    if (m_buf_len > UNITS * ENTRY_WORDS) m_buf_len = UNITS * ENTRY_WORDS;
    unsigned int out_size = 0;
    r.u("out_size", out_size);
    if (out_size > UNITS * ENTRY_WORDS) out_size = 0;
    m_out.assign(out_size, 0);
    if (out_size > 0) r.array("out", m_out.data(), out_size);
    r.u("out_pos", m_out_pos);
    m_out_mode = out_size > 0 ? OUT_STREAM : OUT_IDLE;
    r.u("out_mode", m_out_mode);
    if (m_out_mode > OUT_STICKY) m_out_mode = OUT_IDLE;
    unsigned int last = 0;
    if (r.u("last_out", last)) m_last_out = (uint16_t)last;
    r.u("in_target", m_in_target);
    r.u("in_size", m_in_size);
    r.u("in_pos", m_in_pos);
    m_in = nullptr;
    if (m_in_target == IN_IOBUF && m_in_size <= 256) m_in = m_iobuf;
    else if (m_in_target == IN_CMOS && m_in_size <= 256) m_in = m_cmos;
    else if (m_in_target == IN_SIMPLE && m_in_size <= 7) m_in = m_simple_in;
    else if (m_in_target == IN_LENGTH && m_in_size <= 2) m_in = m_length;
    else m_in_target = IN_NONE;
    if (m_in_target == IN_NONE) m_in_size = m_in_pos = 0;
    if (m_out_pos > m_out.size()) m_out_pos = (unsigned int)m_out.size();
    m_boot1 = m_boot2 = 0;
    r.u("boot1", m_boot1);
    r.u("boot2", m_boot2);
    r.u("commands", m_commands);

    r.b("dir_open", m_dir_open);
    m_dir_valid = m_dir_open;
    r.b("dir_valid", m_dir_valid);
    r.s("dir_path", m_dir_path);
    r.u("dir_pos", m_dir_pos);
    r.array("dirrec", m_dirrec, DIRREC_WORDS);
    // Accept only card paths in the canonical form produced by the guest path parser.
    std::string check;
    if (AzSdCard::parse(m_dir_path, check) != AzSdCard::FR_OK || check != m_dir_path) m_dir_valid = false;
    for (unsigned int i = 0; i < UNITS; i++) {
        const std::string k = std::to_string(i);
        m_mount[i].clear();
        m_mount_file[i].clear();
        m_mount_path[i].clear();
        m_mount_writes[i] = 0;
        r.s(("mount_" + k).c_str(), m_mount[i]);
        r.s(("mount_file_" + k).c_str(), m_mount_file[i]);
        r.s(("mount_path_" + k).c_str(), m_mount_path[i]);
        r.u(("mount_writes_" + k).c_str(), m_mount_writes[i]);
        if (AzSdCard::parse(m_mount_path[i], check) != AzSdCard::FR_OK || check != m_mount_path[i]) m_mount_path[i].clear();
    }
    m_file = CardFile();
    r.b("file_open", m_file.open);
    r.b("file_write", m_file.write);
    r.s("file_path", m_file.path);
    r.u("file_pos", m_file.pos);
    if (AzSdCard::parse(m_file.path, check) != AzSdCard::FR_OK || check != m_file.path) m_file.open = false;
    r.u("file_size", m_file.size);
    memset(m_length, 0, sizeof(m_length));
    if (!r.array("length", m_length, 2)) r.array("length_in", m_length, 2);
    r.array("sizecard", m_sizecard, 2);
    return emulator::Result::ok();
}

// Rebuild the listing after the card socket has also been restored.
// The directory contents may have changed since the snapshot.
void AZBKDisk::state_restored()
{
    AddressableDevice::state_restored();
    m_dir.clear();
    if (m_dir_valid && (!card().present() || card().list(m_dir_path, m_dir) != AzSdCard::FR_OK)) m_dir_valid = false;
    if (m_dir_pos > m_dir.size()) m_dir_pos = (unsigned int)m_dir.size();
    // Older snapshots omit the directories created at startup. Create any
    // that are missing and leave existing directories intact.
    if (card().present()) {
        card().make_dir("TEMP");
        card().make_dir("SCREENS");
    }
}

// Removing or replacing a card closes the directory and file and detaches
// its images. Changes held in memory go away with the card. Changing only
// the write destination closes an open output file. Its existing contents
// stay at the original destination.
void AZBKDisk::card_changed(bool replaced)
{
    if (m_file.write) m_file = CardFile();
    if (!replaced) return;
    m_dir_open = false;
    m_dir_valid = false;
    m_dir.clear();
    m_dir_pos = 0;
    m_file = CardFile();
    for (unsigned int i = 0; i < UNITS; i++) {
        // Keep a replacement image inserted through the GUI.
        if (card_mounted(i)) m_units[i]->detach();
        m_mount[i].clear();
        m_mount_file[i].clear();
        m_mount_path[i].clear();
    }
    // Create the usual startup directories on the newly inserted card.
    if (card().present()) {
        card().make_dir("TEMP");
        card().make_dir("SCREENS");
    }
}

//--------------------------------------------------------------- Fields ---

std::vector<DeviceFieldInfo> AZBKDisk::get_device_fields()
{
    std::vector<DeviceFieldInfo> r = AddressableDevice::get_device_fields();
    r.push_back({"csr",      "0177220 as read: 200 ready, 100000 error, 40000 BIG", false});
    r.push_back({"command",  "Last command taken",                                 false});
    r.push_back({"unit",     "Selected unit (as written for 001)",                 false});
    r.push_back({"block",    "Block number",                                       false});
    r.push_back({"error",    "Error word: 0177222 read outside a stream",          false});
    r.push_back({"busy",     "1 while a long command runs",                        false});
    r.push_back({"commands", "Commands taken since power-on",                      false});
    r.push_back({"refused",  "Accesses refused while busy (trap to 4)",           false});
    r.push_back({"trace",    "The last 64 command words written to 0177220",       false});
    r.push_back({"eeprom",   "Non-volatile memory words from-to",                  true});
    r.push_back({"rtc",      "Clock: year, month, day, hour, minute, second",      false});
    r.push_back({"vector",   "Vector offered to the processor, or 0",              false});
    r.push_back({"sd",       "1 if the microSD card is in",                       false});
    r.push_back({"file",     "Card file of 050/053: open, 1 if for writing, bytes read or written, length", false});
    return r;
}

bool AZBKDisk::get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out)
{
    out.numeric = true;
    out.width = 16;
    if (field == "csr")      { out.values.push_back(csr()); return true; }
    if (field == "command")  { out.width = 8; out.values.push_back(m_command); return true; }
    if (field == "unit")     { out.values.push_back(m_unit & 0177777); return true; }
    if (field == "block")    { out.width = 32; out.values.push_back(m_block); return true; }
    if (field == "error")    { out.values.push_back(m_errword); return true; }
    if (field == "busy")     { out.width = 1; out.values.push_back((m_busy || !m_done) ? 1 : 0); return true; }
    if (field == "commands") { out.width = 32; out.values.push_back(m_commands); return true; }
    if (field == "refused")  { out.width = 32; out.values.push_back(m_refused); return true; }
    if (field == "vector")   { out.values.push_back(m_irq.offered()); return true; }
    if (field == "sd")       { out.width = 1; out.values.push_back(card().present() ? 1 : 0); return true; }
    if (field == "file") {
        out.width = 32;
        out.values.push_back(m_file.open ? 1 : 0);
        out.values.push_back(m_file.write ? 1 : 0);
        out.values.push_back(m_file.pos);
        out.values.push_back(length());
        return true;
    }
    if (field == "trace")    { out.width = 8; for (uint16_t v : m_trace) out.values.push_back(v); return true; }
    if (field == "eeprom") {
        if (to < from) to = from;
        for (unsigned int i = from; i <= to && i < EEPROM_WORDS; i++) out.values.push_back(m_eeprom[i]);
        return true;
    }
    if (field == "rtc") {
        out.width = 0;
        const uint64_t s = now_seconds();
        int y, mo, d;
        civil_from_days((int64_t)(s / 86400), y, mo, d);
        const unsigned int sod = (unsigned int)(s % 86400);
        out.values.push_back((unsigned int)y);
        out.values.push_back((unsigned int)mo);
        out.values.push_back((unsigned int)d);
        out.values.push_back(sod / 3600);
        out.values.push_back((sod / 60) % 60);
        out.values.push_back(sod % 60);
        return true;
    }
    out.numeric = false;
    out.width = 0;
    return AddressableDevice::get_field(field, from, to, out);
}

ComputerDevice * create_azbk_disk(InterfaceManager *im, EmulatorConfigDevice *cd)
{
    return new AZBKDisk(im, cd);
}
