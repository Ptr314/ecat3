// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: УК-НЦ IDE hard disk controller, source

#include <cstring>

#include "uknc_hdd.h"
#include "emulator/utils.h"
#include "dsk_tools/core.h"
// get_file_ext() lives in the internal dsk_tools header. Use an explicit
// path, as dsk_tools/core.h now does. MSVC searches the directories of
// including files too, so a bare "utils.h" in dsk_tools.h used to pick up
// emulator/utils.h.
#include "libs/dsk_tools/src/utils.h"

#define SECTOR_SIZE         512

// Inverted address bits 1-3 select the drive register.
#define REG_DATA            0
#define REG_ERROR           1
#define REG_SECTOR_COUNT    2
#define REG_SECTOR_NUMBER   3
#define REG_CYLINDER_LSB    4
#define REG_CYLINDER_MSB    5
#define REG_HEAD_NUMBER     6
#define REG_STATUS          7

#define ST_ERROR            0x01
#define ST_INDEX            0x02
#define ST_BUFFER_READY     0x08
#define ST_SEEK_COMPLETE    0x10
#define ST_DRIVE_READY      0x40
#define ST_BUSY             0x80

#define CMD_READ            0x20
#define CMD_READ1           0x21
#define CMD_WRITE           0x30
#define CMD_WRITE1          0x31
#define CMD_SET_CONFIG      0x91
#define CMD_IDENTIFY        0xEC

#define ERR_NONE            0x00
#define ERR_BAD_SECTOR      0x80

// Pending drive events
#define EVT_NONE            0
#define EVT_RESET_DONE      1
#define EVT_READ_DONE       2
#define EVT_WRITE_DONE      3

// Bit 6 of the drive/head register selects LBA when set and CHS when clear.
// Bit 4 selects the drive and bits 0-3 hold the head number in CHS mode.
#define HEAD_LBA            0x40
#define HEAD_MASK           0x0F

// Default sector and seek times in microseconds. A typical drive of the time
// took 16.7 ms per revolution. At 63 sectors per track that works out to about
// 265 us per sector. Allow 256 us per sector and 1 ms per seek. UKNCBTL waits
// 256 frame ticks of 4 us each per sector. Some drivers time out polling the
// buffer ready bit during that longer delay.
#define DEFAULT_SECTOR_US   256
#define DEFAULT_SEEK_US     1000

UKNCHDD::UKNCHDD(InterfaceManager *im, EmulatorConfigDevice *cd):
    AddressableDevice(im, cd)
{
    device_class = "hdd";
    m_clocked = true;
    can_read = true;
    can_write = true;
    addresable_size = 020000;   // Upper half of the ROM cartridge window (110000-117777)
    memset(m_buffer, 0, sizeof(m_buffer));
    memset(m_passport, 0, sizeof(m_passport));
}

UKNCHDD::~UKNCHDD()
{
    unload();
}

//--------------------------- Hard disk image -------------------------------//

emulator::Result UKNCHDD::load_image(const std::string &file_name)
{
    // Guest writes normally go straight to the image file. HddImage tries
    // read/write access first and falls back to read-only. Eject the old
    // image first so that a failed load leaves the slot empty.
    unload();

    std::string error;
    if (!m_image.open(file_name, error)) {
        if (error == "size")
            return emulator::Result::error(emulator::ErrorCode::ConfigError,
                "{UKNCHDD|" + std::string(QT_TRANSLATE_NOOP("UKNCHDD", "Unrecognized hard disk image")) + "} " + file_name);
        return emulator::Result::error(emulator::ErrorCode::ConfigError,
            "{UKNCHDD|" + std::string(QT_TRANSLATE_NOOP("UKNCHDD", "Hard disk image file not found")) + "} " + file_name);
    }
    const uint64_t size = m_image.size();

    uint8_t first[SECTOR_SIZE];
    if (!m_image.read(0, first)) {
        m_image.close();
        return emulator::Result::error(emulator::ErrorCode::ConfigError,
            "{UKNCHDD|" + std::string(QT_TRANSLATE_NOOP("UKNCHDD", "Unrecognized hard disk image")) + "} " + file_name);
    }

    unsigned int sectors = 0, heads = 0, table_cylinders = 0;
    bool inverted = false;
    const uint16_t * w = (const uint16_t *)first;

    // The first 512 bytes of an HDI file hold the IDENTIFY block. Sector 0
    // follows it. As in bkemu, words 1, 3 and 6 give the cylinder count,
    // head count and sectors per track.
    uint64_t base = 0;
    unsigned int hdi_cylinders = 0, hdi_heads = 0, hdi_sectors = 0;
    {
        const std::string ext = str_tolower(dsk_tools::get_file_ext(file_name));
        if (ext == ".hdi" && size > SECTOR_SIZE) {
            base = SECTOR_SIZE;
            hdi_cylinders = w[1];
            hdi_heads = w[3] & 0xFF;
            hdi_sectors = w[6] & 0xFF;
        }
    }

    if (m_bk) {
        // On the БК СМК-512, use the partition table in block 7, then the
        // .hdi geometry if available, then bkemu's default of 16 heads and
        // 63 sectors per track. The image holds the bytes as stored on the
        // drive, so the CPU sees their bitwise complement on the 1801 bus.
        inverted = true;
        if (!altpro_geometry(size, table_cylinders, heads, sectors, base)) {
            if (hdi_sectors != 0 && hdi_heads != 0 && hdi_cylinders != 0) {
                table_cylinders = hdi_cylinders;
                heads = hdi_heads;
                sectors = hdi_sectors;
            } else {
                sectors = 63;
                heads = 16;
            }
        }
    } else {
        // УК-НЦ utilities record the disk layout in sector 0, which follows
        // the IDENTIFY block in .hdi files. A trimmed file may end before
        // the whole sector is available.
        uint8_t boot[SECTOR_SIZE];
        bool marked = true;
        if (base == 0) memcpy(boot, first, SECTOR_SIZE);
        else marked = m_image.read(base, boot);
        const uint16_t * b = (const uint16_t *)boot;

        if (!marked) {
            // If sector 0 cannot be read, fall back to the .hdi geometry below.
        } else if ((b[0] == 0x54A9 && b[1] == 0xFFEF && b[2] == 0xFEFF)
            || (b[0] == 0xAB56 && b[1] == 0x0010 && b[2] == 0x0100)) {
            // HD stores sectors per track and per cylinder in words 4 and 5.
            // The signature tells us whether the bits are inverted.
            inverted = (b[0] == 0xAB56);
            uint16_t nsec = b[4], ncyl = b[5];
            if (inverted) { nsec = ~nsec; ncyl = ~ncyl; }
            sectors = nsec;
            if (sectors != 0) heads = (ncyl / sectors) & 0xFF;
        } else {
            // WD and ID store sectors per track in byte 0 and heads in byte 1.
            // All ones in the unused bytes at 0x1F0-0x1FB indicate inversion.
            uint8_t test = 0xFF;
            for (int i = 0x1F0; i <= 0x1FB; i++) test &= boot[i];
            inverted = (test == 0xFF);
            sectors = inverted? (uint8_t)~boot[0] : boot[0];
            heads   = inverted? (uint8_t)~boot[1] : boot[1];
        }

        // As with the БК partition table, the disk layout takes precedence
        // because the driver uses it for addressing. Use the .hdi geometry
        // if the disk has no layout. If heads and sectors per track agree,
        // take the cylinder count from the header too. The file length would
        // underestimate it on a trimmed image.
        if (hdi_sectors != 0 && hdi_heads != 0 && hdi_cylinders != 0) {
            if (sectors == 0 || heads == 0) {
                sectors = hdi_sectors;
                heads = hdi_heads;
                table_cylinders = hdi_cylinders;
            } else if (sectors == hdi_sectors && heads == hdi_heads) {
                table_cylinders = hdi_cylinders;
            }
        }
    }

    unsigned int cylinders = table_cylinders;
    if (cylinders == 0 && sectors != 0 && heads != 0)
        cylinders = (unsigned int)((size - base) / SECTOR_SIZE / sectors / heads);

    if (sectors == 0 || heads == 0 || cylinders == 0 || cylinders > (m_bk ? 65535u : 1024u)) {
        m_image.close();
        return emulator::Result::error(emulator::ErrorCode::ConfigError,
            "{UKNCHDD|" + std::string(QT_TRANSLATE_NOOP("UKNCHDD", "Unrecognized hard disk geometry")) + "} " + file_name);
    }

    m_data_offset = base;
    m_has_passport = (base != 0);
    if (m_has_passport) memcpy(m_passport, first, SECTOR_SIZE);
    m_inverted = inverted;
    m_sectors = sectors;
    m_heads = heads;
    m_cylinders = cylinders;

    // Images distributed for bkemu may end at the last used sector. Expose
    // the full capacity given by the geometry. Missing bytes read as zeros
    // in a plain image and as all ones in an inverted image.
    m_image.extend(base + (uint64_t)cylinders * heads * sectors * SECTOR_SIZE,
                   inverted ? 0xFF : 0x00);

    reset(true);

    return emulator::Result::ok();
}

// The АльтПро partition table runs backwards from the end of block 7.
// Its words are bitwise inverted. Octal byte offsets 776, 774 and 772
// hold cylinders, heads and sectors per track. The low byte at 770 gives
// the logical drive count, followed towards lower addresses by two words
// per drive and the checksum. Subtracting all the table words from the
// checksum must leave 012701 modulo 65536.
bool UKNCHDD::altpro_geometry(uint64_t size, unsigned int &cylinders,
                              unsigned int &heads, unsigned int &sectors, uint64_t base)
{
    if (size < base + 8 * SECTOR_SIZE) return false;
    uint8_t block[SECTOR_SIZE];
    if (!m_image.read(base + 7 * SECTOR_SIZE, block)) return false;
    auto word = [&](unsigned int offset) -> unsigned int {
        return (~(block[offset] | (block[offset + 1] << 8))) & 0xFFFF;
    };
    const unsigned int disks = word(0770) & 0xFF;
    if (disks > 125) return false;
    unsigned int pos = 0770 - disks * 4 - 2;
    unsigned int sum = word(pos);
    do {
        pos += 2;
        sum -= word(pos);
    } while (pos < 0776);
    if ((sum & 0xFFFF) != 012701) return false;
    sectors = word(0772);
    heads = word(0774) & 0xFF;
    cylinders = word(0776);
    return sectors != 0 && sectors <= 255 && heads != 0 && heads <= 16 && cylinders != 0;
}

void UKNCHDD::unload()
{
    m_image.close();
    m_data_offset = 0;
    m_has_passport = false;
    m_cylinders = m_heads = m_sectors = 0;
}

emulator::Result UKNCHDD::load_config(SystemData *sd)
{
    emulator::Result res = AddressableDevice::load_config(sd);
    if (!res) return res;

    files = cd->get_parameter("files", false).value;     // Verbatim file dialog filter
    m_bk = read_confg_value(cd, "board", false, std::string("uknc")) == "bk";
    m_image.set_write_protect(read_confg_value(cd, "write_protect", false, false));
    m_image.set_volatile(read_confg_value(cd, "volatile", false, false));

    // Each drive has its own timings in microseconds. Drivers also vary
    // in how long they wait for the drive to become ready.
    m_sector_us = read_confg_value(cd, "sector_time", false, (unsigned int)DEFAULT_SECTOR_US);
    m_seek_us   = read_confg_value(cd, "seek_time",   false, (unsigned int)DEFAULT_SEEK_US);

    // Hard disk images can take hundreds of megabytes and ship separately
    // from the machine. A missing file leaves the slot empty so the user
    // can attach an image later with the load command.
    // Preserve the filename's case. read_confg_value() lowercases strings,
    // which broke mixed-case paths on Linux and in the web build.
    const std::string image = str_trim(cd->get_parameter("image", false).value);
    if (!image.empty()) {
        const std::string file = find_file_location(sd, image);
        if (!file.empty()) {
            emulator::Result img = load_image(file);
            if (!img) return img;
        }
    }

    return emulator::Result::ok();
}

//--------------------------- Image I/O -------------------------------------//

void UKNCHDD::invert_buffer()
{
    for (unsigned int i = 0; i < SECTOR_SIZE; i++) m_buffer[i] = (uint8_t)~m_buffer[i];
}

bool UKNCHDD::lba_mode() const
{
    return (m_curheadreg & HEAD_LBA) != 0;
}

uint64_t UKNCHDD::sector_offset() const
{
    // LBA packs one 28-bit address into four registers, independent of
    // geometry. The sector number holds bits 0-7, the two cylinder bytes
    // hold bits 8-23 and the low nibble of the head register holds bits 24-27.
    if (lba_mode())
        return m_data_offset + (uint64_t)(((uint32_t)(m_curheadreg & HEAD_MASK) << 24)
                          | ((m_curcylinder & 0xFFFF) << 8)
                          | (m_cursector & 0xFF)) * SECTOR_SIZE;

    // CHS sector numbers start at 1 on each track.
    const uint64_t sector = ((uint64_t)m_curcylinder * m_heads + m_curhead) * m_sectors
                          + (m_cursector > 0? m_cursector - 1 : 0);
    return m_data_offset + sector * SECTOR_SIZE;
}

bool UKNCHDD::read_sector()
{
    if (!m_image.read(sector_offset(), m_buffer)) return false;
    m_sectors_read++;
    return true;
}

bool UKNCHDD::write_sector()
{
    if (!m_image.write(sector_offset(), m_buffer)) return false;
    m_sectors_written++;
    return true;
}

//--------------------------- Command execution -----------------------------//

void UKNCHDD::schedule(unsigned int event, unsigned int us)
{
    m_event = event;
    m_timeout = us;
    // The ticks left over from the previous event would make this one come
    // early - by several microseconds after a long time slice
    m_acc = 0;
}

void UKNCHDD::reset(MAYBE_UNUSED bool cold)
{
    m_status = ST_BUSY;
    m_error = ERR_NONE;
    m_command = 0;
    m_bufferoffset = 0;
    m_curcylinder = m_curhead = m_curheadreg = m_cursector = 0;
    m_sectorcount = 0;
    m_acc = 0;
    schedule(EVT_RESET_DONE, 8);
}

void UKNCHDD::clock(unsigned int counter)
{
    if (m_event == EVT_NONE || m_system_clock == 0) return;

    // Keep the fractional remainder when converting clock domain ticks
    // to microseconds. At 6.25 MHz one microsecond spans 6.25 ticks.
    m_acc += (uint64_t)counter * 1000000ull;
    const uint64_t step = m_system_clock;
    while (m_acc >= step && m_timeout > 0) {
        m_acc -= step;
        m_timeout--;
    }
    if (m_timeout > 0) return;

    const unsigned int event = m_event;
    m_event = EVT_NONE;
    switch (event) {
        case EVT_RESET_DONE:
            m_status &= ~ST_BUSY;
            m_status |= ST_DRIVE_READY | ST_SEEK_COMPLETE;
            break;
        case EVT_READ_DONE:
            read_sector_done();
            break;
        case EVT_WRITE_DONE:
            write_sector_done();
            break;
    }
}

void UKNCHDD::read_sector_done()
{
    m_status &= ~(ST_BUSY | ST_ERROR);
    m_status |= ST_BUFFER_READY | ST_SEEK_COMPLETE;

    if (!read_sector()) {
        m_status |= ST_ERROR;
        m_error = ERR_BAD_SECTOR;
        return;
    }

    if (m_sectorcount > 0) m_sectorcount--;
    if (m_sectorcount > 0) next_sector();

    m_error = ERR_NONE;
    m_bufferoffset = 0;
}

void UKNCHDD::write_sector_done()
{
    m_status &= ~(ST_BUSY | ST_ERROR);
    m_status |= ST_BUFFER_READY | ST_SEEK_COMPLETE;

    if (!write_sector()) {
        m_status |= ST_ERROR;
        m_error = ERR_BAD_SECTOR;
        return;
    }

    if (m_sectorcount > 0) m_sectorcount--;
    if (m_sectorcount > 0) next_sector();

    m_error = ERR_NONE;
    m_bufferoffset = 0;
}

void UKNCHDD::next_sector()
{
    // For a multi-sector LBA transfer, increment the address as a single
    // number and split it back across the same registers.
    if (lba_mode()) {
        const uint32_t lba = (((uint32_t)(m_curheadreg & HEAD_MASK) << 24)
                              | ((m_curcylinder & 0xFFFF) << 8)
                              | (m_cursector & 0xFF)) + 1;
        m_cursector = lba & 0xFF;
        m_curcylinder = (lba >> 8) & 0xFFFF;
        m_curheadreg = (m_curheadreg & ~HEAD_MASK) | ((lba >> 24) & HEAD_MASK);
        m_curhead = m_curheadreg & HEAD_MASK;
        return;
    }

    m_cursector++;
    if (m_cursector > m_sectors) {
        m_cursector = 1;
        m_curhead++;
        if (m_curhead >= m_heads) {
            m_curhead = 0;
            m_curcylinder++;
        }
    }
}

void UKNCHDD::continue_read()
{
    m_bufferoffset = 0;
    m_status &= ~(ST_BUFFER_READY | ST_BUSY);

    if (m_sectorcount > 0) {
        m_status |= ST_BUSY;
        schedule(EVT_READ_DONE, m_sector_us);        // Advance to the next sector.
    }
}

void UKNCHDD::continue_write()
{
    m_bufferoffset = 0;
    m_status &= ~ST_BUFFER_READY;
    m_status |= ST_BUSY;
    schedule(EVT_WRITE_DONE, m_sector_us);
}

void UKNCHDD::handle_command(unsigned int command)
{
    m_command = command;
    switch (command) {
        case CMD_READ:
        case CMD_READ1:
            m_status |= ST_BUSY;
            m_status &= ~ST_BUFFER_READY;
            schedule(EVT_READ_DONE, m_seek_us);      // Seek to the track.
            break;

        case CMD_SET_CONFIG:
            // The formatting utility supplies the drive geometry.
            if (m_sectorcount != 0) m_sectors = m_sectorcount;
            m_heads = m_curhead + 1;
            break;

        case CMD_WRITE:
        case CMD_WRITE1:
            m_bufferoffset = 0;
            m_status |= ST_BUFFER_READY;
            break;

        case CMD_IDENTIFY:
            identify_drive();
            m_bufferoffset = 0;
            // IDENTIFY returns exactly one buffer. Clear any remaining READ
            // count so draining this buffer cannot start a sector read.
            m_sectorcount = 0;
            m_status |= ST_BUFFER_READY | ST_SEEK_COMPLETE | ST_DRIVE_READY;
            m_status &= ~(ST_BUSY | ST_ERROR);
            break;

        default:
            break;
    }
}

// IDENTIFY strings store the two bytes of each word in reverse order.
static void swap_strncpy(uint8_t * dst, const char * src, int words)
{
    int i;
    for (i = 0; src[i] != 0; i++) dst[i ^ 1] = (uint8_t)src[i];
    for (; i < words * 2; i++) dst[i ^ 1] = ' ';
}

// Use the same CHS geometry in the .hdi IDENTIFY reply and in sector_offset().
// Otherwise a program relying on the header would address the wrong sectors.
// The active geometry comes from the image at load time (normally from the
// partition table on the БК) or from command 0x91. A valid header from a real
// drive with matching geometry stays unchanged.
// Update words 54-58 only if bit 0 of word 53 marks them valid, and words
// 60-61 only if the header supplies a sector count there. Recompute the
// checksum in word 255 when its low byte carries the 0xA5 signature.
void UKNCHDD::fit_passport_geometry()
{
    const uint32_t total = (uint32_t)m_cylinders * m_heads * m_sectors;
    uint16_t * w = (uint16_t *)m_buffer;
    w[1] = (uint16_t)m_cylinders;
    w[3] = (uint16_t)m_heads;
    w[6] = (uint16_t)m_sectors;
    if (w[53] & 1) {
        w[54] = (uint16_t)m_cylinders;
        w[55] = (uint16_t)m_heads;
        w[56] = (uint16_t)m_sectors;
        w[57] = (uint16_t)total;
        w[58] = (uint16_t)(total >> 16);
    }
    if (w[60] != 0 || w[61] != 0) {
        w[60] = (uint16_t)total;
        w[61] = (uint16_t)(total >> 16);
    }
    if ((w[255] & 0xFF) == 0xA5) {
        uint8_t sum = 0;
        for (unsigned int i = 0; i < SECTOR_SIZE - 1; i++) sum += m_buffer[i];
        m_buffer[SECTOR_SIZE - 1] = (uint8_t)(0x100 - sum);
    }
}

void UKNCHDD::identify_drive()
{
    if (m_has_passport) {
        memcpy(m_buffer, m_passport, SECTOR_SIZE);
        fit_passport_geometry();
    } else {
        build_passport();
    }

    // IDENTIFY travels over the same inverting bus as sector data. The CPU
    // must see the complement of the drive's reply for every image format.
    // The .hdi header holds the drive's bytes, but the transfer buffer
    // follows the image format. Inverted images (including all БК images)
    // already use the drive's representation. For plain images, invert the
    // reply here to cancel the inversion in read_port() before bus transfer.
    //
    // The MKDOS 3.18 loader reads the model at 177756 using SWAB and COM.
    // An uncomplemented reply printed garbage after "HDD:" and byte 0214
    // switched the БК0010 monitor into extended memory mode. UKNCBTL always
    // inverts the IDENTIFY block, so with inverted images its CPU receives
    // the original drive bytes.
    if (!m_inverted) invert_buffer();
}

// For a headerless image, build IDENTIFY data from the geometry and emulator model.
void UKNCHDD::build_passport()
{
    const uint32_t total = (uint32_t)m_cylinders * m_heads * m_sectors;

    memset(m_buffer, 0, SECTOR_SIZE);

    uint16_t * w = (uint16_t *)m_buffer;
    w[0]  = 0x045A;                     // Fixed disk
    w[1]  = (uint16_t)m_cylinders;
    w[3]  = (uint16_t)m_heads;
    w[6]  = (uint16_t)m_sectors;
    swap_strncpy((uint8_t*)(w + 10), "0000000000", 10);     // Serial number
    swap_strncpy((uint8_t*)(w + 23), "1.0", 4);             // Firmware revision
    swap_strncpy((uint8_t*)(w + 27), "eCat3 Hard Disk", 20);// Model
    w[47] = 0x8001;
    w[49] = 0x2F00;
    w[53] = 1;
    w[54] = (uint16_t)m_cylinders;
    w[55] = (uint16_t)m_heads;
    w[56] = (uint16_t)m_sectors;
    memcpy(w + 57, &total, 4);          // Capacity in sectors at the current geometry
    memcpy(w + 60, &total, 4);
    memcpy(w + 100, &total, 4);
}

//--------------------------- Drive registers -------------------------------//

unsigned int UKNCHDD::read_port(unsigned int reg, bool peek)
{
    switch (reg) {
        case REG_DATA: {
            if ((m_status & ST_BUFFER_READY) == 0) return 0;
            uint16_t data;
            memcpy(&data, m_buffer + m_bufferoffset, 2);
            if (!m_inverted) data = (uint16_t)~data;
            if (peek) return data;
            m_bufferoffset += 2;
            if (m_bufferoffset >= SECTOR_SIZE) continue_read();
            return data;
        }
        case REG_ERROR:         return 0xFF00 | m_error;
        case REG_SECTOR_COUNT:  return 0xFF00 | (m_sectorcount & 0xFF);
        case REG_SECTOR_NUMBER: return 0xFF00 | (m_cursector & 0xFF);
        case REG_CYLINDER_LSB:  return 0xFF00 | (m_curcylinder & 0xFF);
        case REG_CYLINDER_MSB:  return 0xFF00 | ((m_curcylinder >> 8) & 0xFF);
        case REG_HEAD_NUMBER:
            // The БК board returns alternate status in the high byte.
            return (m_bk ? (m_status << 8) : 0xFF00) | (m_curheadreg & 0xFF);
        default:
            return (m_bk ? (drive_address() << 8) : 0xFF00) | m_status;
    }
}

void UKNCHDD::set_port(unsigned int reg, unsigned int value)
{
    switch (reg) {
        case REG_DATA: {
            if ((m_status & ST_BUFFER_READY) == 0) return;
            uint16_t data = (uint16_t)value;
            if (!m_inverted) data = (uint16_t)~data;
            memcpy(m_buffer + m_bufferoffset, &data, 2);
            m_bufferoffset += 2;
            if (m_bufferoffset >= SECTOR_SIZE) continue_write();
            break;
        }
        case REG_ERROR:
            // The drive ignores the write precompensation setting.
            break;
        case REG_SECTOR_COUNT:
            m_sectorcount = (value & 0xFF) == 0? 256 : (value & 0xFF);
            break;
        case REG_SECTOR_NUMBER:
            m_cursector = value & 0xFF;
            break;
        case REG_CYLINDER_LSB:
            m_curcylinder = (m_curcylinder & 0xFF00) | (value & 0xFF);
            break;
        case REG_CYLINDER_MSB:
            m_curcylinder = (m_curcylinder & 0x00FF) | ((value & 0xFF) << 8);
            break;
        case REG_HEAD_NUMBER:
            m_curheadreg = value & 0xFF;
            m_curhead = value & HEAD_MASK;
            break;
        default:
            handle_command(value & 0xFF);
            break;
    }
}

//--------------------------- Bus access ------------------------------------//

// Inverted address bits 1-3 select the register. On the УК-НЦ, 110000
// selects status/command and 110016 selects data.
static inline unsigned int address_to_reg(unsigned int address)
{
    return (~(address >> 1)) & 7;
}

// The IDE drive address register (0x3F7) reports the selected head and
// drive on active-low lines.
unsigned int UKNCHDD::drive_address() const
{
    const unsigned int drive = (m_curheadreg >> 4) & 1;
    return 0xC0 | (((~m_curhead) & 0x0F) << 2) | (drive ? 0x01 : 0x02);
}

unsigned int UKNCHDD::get_value_word(unsigned int address)
{
    // With an empty slot on the УК-НЦ, no drive responds and the lines
    // stay low. The БК board still decodes the registers. IDE data lines
    // are pulled low so an empty channel cannot appear busy. The inverting
    // bus presents these lows to the CPU as all ones.
    if (!m_image.attached()) return m_bk ? 0xFFFF : 0;
    // The board passes the inverted data on the 1801 bus straight through.
    return (~read_port(address_to_reg(address))) & 0xFFFF;
}

// Byte reads via the debugger or LOG mapper.value leave the buffer position
// unchanged. LOG mapper.value16 calls get_value_word() and consumes a word
// from the data register, as in boot-uknc-hdd.ecat.
unsigned UKNCHDD::get_direct(unsigned address)
{
    if (!m_image.attached()) return m_bk ? 0xFF : 0;
    const unsigned int w = (~read_port(address_to_reg(address & ~1u), true)) & 0xFFFF;
    return (address & 1)? ((w >> 8) & 0xFF) : (w & 0xFF);
}

void UKNCHDD::set_value_word(unsigned int address, unsigned int value, MAYBE_UNUSED bool force)
{
    if (!m_image.attached()) return;
    set_port(address_to_reg(address), (~value) & 0xFFFF);
}

unsigned int UKNCHDD::get_value(unsigned int address)
{
    // As in UKNCBTL, a CPU byte read of the data register consumes a
    // whole word. The drive can only transfer complete words.
    const unsigned int w = get_value_word(address & ~1u);
    return (address & 1)? ((w >> 8) & 0xFF) : (w & 0xFF);
}

void UKNCHDD::set_value(unsigned int address, unsigned int value, bool force)
{
    // As in UKNCBTL, the 1801 bus transfers a word even for a byte write.
    // Address bit 0 selects the half that carries the byte.
    // On the БК board a byte write at 177743 targets the control register.
    // Bit 2 resets the drive when asserted (low on the CPU side).
    if (m_bk && (address & 1) && address_to_reg(address & ~1u) == REG_HEAD_NUMBER) {
        if (m_image.attached() && ((~value) & 0x04)) reset(false);
        return;
    }
    const unsigned int w = (address & 1)? ((value & 0xFF) << 8) : (value & 0xFF);
    set_value_word(address & ~1u, w, force);
}

//--------------------------- Fields and commands ---------------------------//

ConfigFields UKNCHDD::get_config_fields()
{
    // Link to the image file. With write-through enabled, changes to a
    // temporary copy extracted from the configuration would be lost.
    ConfigField f;
    f.name = "image";
    f.title = QT_TRANSLATE_NOOP("ConfigFields", "Hard disk image");
    f.type = CONFIG_FIELD_FILE;
    f.files = cd->get_parameter("files", false).value;
    f.embeddable = false;

    ConfigField v;
    v.name = "volatile";
    v.title = QT_TRANSLATE_NOOP("ConfigFields", "Hard disk writes");
    v.type = CONFIG_FIELD_CHOICE;
    v.def = "0";
    v.values.push_back({"0", QT_TRANSLATE_NOOP("ConfigFields", "Into the image file")});
    v.values.push_back({"1", QT_TRANSLATE_NOOP("ConfigFields", "Into memory only, the image stays as it was")});
    return {f, v};
}

void UKNCHDD::save_state(StateWriter &w)
{
    AddressableDevice::save_state(w);

    w.u("status", m_status, 8);
    w.u("error", m_error, 8);
    w.u("command", m_command, 8);
    w.n("sectorcount", m_sectorcount);
    w.n("cursector", m_cursector);
    w.n("curcylinder", m_curcylinder);
    w.n("curhead", m_curhead);
    w.n("curheadreg", m_curheadreg);
    w.n("bufferoffset", m_bufferoffset);
    w.hex("buffer", m_buffer, sizeof(m_buffer));
    w.n("event", m_event);
    w.n64("timeout", m_timeout);
    w.n64("acc", m_acc);
    w.n("sectors_read", m_sectors_read);
    w.n("sectors_written", m_sectors_written);
    w.b("write_protect", m_image.write_protect());

    if (!m_image.attached()) return;
    w.b("attached", true);
    w.b("inverted", m_inverted);
    w.b("volatile", m_image.is_volatile());
    w.n("cylinders", m_cylinders);
    w.n("heads", m_heads);
    w.n("sectors", m_sectors);

    // Save the live image including any sectors held only in memory.
    m_image.save_state(w, "image", name);
}

emulator::Result UKNCHDD::load_state(const StateReader &r)
{
    emulator::Result res = AddressableDevice::load_state(r);
    if (!res) return res;

    //The image goes in first: load_image() ends in a reset, which would throw
    //away every register read before it - a snapshot taken in the middle of a
    //transfer would come back as a drive that has just been powered on
    bool attached = false;
    if (r.b("attached", attached) && attached) {
        //The state names the copy in its own bundle, and load_image() opens it
        //the way the configuration would have
        std::string file;
        if (!r.s("image", file) || file.empty())
            return emulator::Result::error(emulator::ErrorCode::FileError,
                "{MachineState|Saved state} " + name + ": missing disk image");
        const std::string path = find_file_location(sd, file);
        if (path.empty())
            return emulator::Result::error(emulator::ErrorCode::FileError,
                "{MachineState|Saved state} " + name + ": file not found: " + file);
        res = load_image(path);
        if (!res) return res;
        r.b("inverted", m_inverted);
        //The file is the snapshot's own copy, and its RAM beside it was
        //taken against exactly these sectors. Written through, the first
        //write of the guest would put the two out of step, and opening
        //the snapshot again would give an inconsistent file system. So a
        //restored disk keeps its writes in memory, as a floppy does
        m_image.set_volatile(true);
        r.u("cylinders", m_cylinders);
        r.u("heads", m_heads);
        r.u("sectors", m_sectors);
    }

    r.u("status", m_status);
    r.u("error", m_error);
    r.u("command", m_command);
    r.u("sectorcount", m_sectorcount);
    r.u("cursector", m_cursector);
    r.u("curcylinder", m_curcylinder);
    r.u("curhead", m_curhead);
    r.u("curheadreg", m_curheadreg);
    r.u("bufferoffset", m_bufferoffset);
    // Transfers use whole words. Align the restored byte offset and make
    // sure both bytes fit in the sector buffer before memcpy uses it.
    m_bufferoffset &= ~1u;
    if (m_bufferoffset > SECTOR_SIZE - 2) m_bufferoffset = 0;
    r.hex("buffer", m_buffer, sizeof(m_buffer));
    r.u("event", m_event);
    r.n64("timeout", m_timeout);
    r.n64("acc", m_acc);
    r.u("sectors_read", m_sectors_read);
    r.u("sectors_written", m_sectors_written);
    bool write_protect = false;
    if (r.b("write_protect", write_protect)) m_image.set_write_protect(write_protect);
    return emulator::Result::ok();
}

std::vector<DeviceFieldInfo> UKNCHDD::get_device_fields()
{
    std::vector<DeviceFieldInfo> r = AddressableDevice::get_device_fields();
    r.push_back({"attached",  "1, когда образ вставлен",                  false});
    r.push_back({"file",      "Имя образа",                               false});
    r.push_back({"inverted",  "1, когда образ снят в обратном коде",       false});
    r.push_back({"lba",       "1, когда адрес задан линейно, а не CHS",     false});
    r.push_back({"protected", "1, когда запись в образ запрещена",         false});
    r.push_back({"volatile",  "1, когда запись идёт в память, а не в файл", false});
    r.push_back({"geometry",  "Цилиндры, головки и секторы образа",        false});
    r.push_back({"cylinders", "Число цилиндров",                          false});
    r.push_back({"heads",     "Число головок",                            false});
    r.push_back({"sectors",   "Число секторов на дорожке",                 false});
    r.push_back({"status",    "Регистр состояния накопителя",              false});
    r.push_back({"error",     "Регистр ошибки",                           false});
    r.push_back({"command",   "Последняя команда",                        false});
    r.push_back({"cylinder",  "Текущий цилиндр",                          false});
    r.push_back({"head",      "Текущая головка",                          false});
    r.push_back({"sector",    "Текущий сектор",                           false});
    r.push_back({"reads",     "Сколько секторов прочитано",                false});
    r.push_back({"writes",    "Сколько секторов записано",                 false});
    return r;
}

std::vector<DeviceCommandInfo> UKNCHDD::get_device_commands()
{
    std::vector<DeviceCommandInfo> r = AddressableDevice::get_device_commands();
    r.push_back({"load",    "\"file\"", "Вставляет образ винчестера"});
    r.push_back({"eject",   "",         "Вынимает образ"});
    r.push_back({"protect", "[0|1]",    "Запрещает или разрешает запись в образ"});
    r.push_back({"volatile", "[0|1]",   "Запись в память вместо файла; выключение забывает записанное"});
    return r;
}

bool UKNCHDD::get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out)
{
    if (field == "file") {
        out.text = m_image.file_name();
        return true;
    }
    if (field == "geometry") {
        out.text = std::to_string(m_cylinders) + "/" + std::to_string(m_heads) + "/" + std::to_string(m_sectors);
        return true;
    }

    out.numeric = true;
    out.width = 16;
    if (field == "attached")  { out.values.push_back(m_image.attached()? 1 : 0);  return true; }
    if (field == "inverted")  { out.values.push_back(m_inverted? 1 : 0);  return true; }
    if (field == "lba")       { out.values.push_back(lba_mode()? 1 : 0);  return true; }
    if (field == "protected") { out.values.push_back(m_image.is_protected()? 1 : 0); return true; }
    if (field == "volatile")  { out.values.push_back(m_image.is_volatile()? 1 : 0);  return true; }
    if (field == "cylinders") { out.values.push_back(m_cylinders);        return true; }
    if (field == "heads")     { out.values.push_back(m_heads);            return true; }
    if (field == "sectors")   { out.values.push_back(m_sectors);          return true; }
    if (field == "status")    { out.values.push_back(m_status);           return true; }
    if (field == "error")     { out.values.push_back(m_error);            return true; }
    if (field == "command")   { out.values.push_back(m_command);          return true; }
    if (field == "cylinder")  { out.values.push_back(m_curcylinder);      return true; }
    if (field == "head")      { out.values.push_back(m_curhead);          return true; }
    if (field == "sector")    { out.values.push_back(m_cursector);        return true; }
    out.width = 32;
    if (field == "reads")     { out.values.push_back(m_sectors_read);     return true; }
    if (field == "writes")    { out.values.push_back(m_sectors_written);  return true; }

    out.numeric = false;
    out.width = 0;
    return AddressableDevice::get_field(field, from, to, out);
}

emulator::Result UKNCHDD::send_command(const std::string &command, const std::string &parameters)
{
    std::vector<std::string> p = split_params(parameters);

    if (command == "load") {
        if (p.empty() || p[0].empty())
            return emulator::Result::error(emulator::ErrorCode::BadParameters,
                "{UKNCHDD|" + std::string(QT_TRANSLATE_NOOP("UKNCHDD", "Command 'load' expects a file name")) + "}");
        std::string file = find_file_location(sd, p[0]);
        if (file.empty()) file = p[0];
        return load_image(file);
    }

    if (command == "eject") {
        unload();
        return emulator::Result::ok();
    }

    if (command == "protect") {
        m_image.set_write_protect((p.empty() || p[0].empty()) ? !m_image.write_protect()
                                                               : parse_numeric_value(p[0], 10) != 0);
        return emulator::Result::ok();
    }

    if (command == "volatile") {
        // Turning volatile mode off discards the in-memory writes.
        m_image.set_volatile((p.empty() || p[0].empty()) ? !m_image.is_volatile()
                                                          : parse_numeric_value(p[0], 10) != 0);
        return emulator::Result::ok();
    }

    return AddressableDevice::send_command(command, parameters);
}

ComputerDevice * create_uknc_hdd(InterfaceManager *im, EmulatorConfigDevice *cd)
{
    return new UKNCHDD(im, cd);
}
