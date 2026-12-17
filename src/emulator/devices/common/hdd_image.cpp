// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: Hard disk image file shared by the hard disk controllers

#include <cstring>
#include <vector>

#include "hdd_image.h"
#include "emulator/state.h"
#include "dsk_tools/core.h"
//Часть помощников dsk_tools объявлена в его внутреннем заголовке, и звать
//его надо по полному пути (см. uknc_hdd.cpp)
#include "libs/dsk_tools/src/utils.h"

#ifdef _WIN32
#include <cwchar>
#include <share.h>
#endif

HddImage::SourceFactory HddImage::source_factory = nullptr;

HddImage::~HddImage()
{
    close();
}

// Имя файла в кодировке UTF-8: на Windows его надо перевести в UTF-16, иначе
// путь с кириллицей не откроется. И открывать без запрета совместного
// доступа: _wfopen на запись не пускает к файлу другие процессы, и
// параллельный прогон тестов на одном образе не открывал его даже на чтение
static std::FILE * open_file(const std::string &file_name, bool for_write)
{
#ifdef _WIN32
    std::wstring w = dsk_tools::utf8_to_wide(file_name);
    return _wfsopen(w.c_str(), for_write? L"r+b" : L"rb", _SH_DENYNO);
#else
    return std::fopen(file_name.c_str(), for_write? "r+b" : "rb");
#endif
}

bool HddImage::open(const std::string &file_name, std::string &error, bool read_only_wanted)
{
    close();

    if (source_factory != nullptr) {
        std::unique_ptr<HddSource> source = source_factory(file_name);
        if (source) {
            const uint64_t size = source->size();
            if (size == 0) {
                error = "size";
                return false;
            }
            compat_lock_guard lock(m_mutex);
            close_locked();
            m_source = std::move(source);
            m_file_name = file_name;
            m_file_size = size;
            m_size = (size + SECTOR_SIZE - 1) / SECTOR_SIZE * SECTOR_SIZE;
            m_read_only = true;
            return true;
        }
    }

    bool read_only = read_only_wanted;
    std::FILE * f = read_only ? nullptr : open_file(file_name, true);
    if (f == nullptr) {
        read_only = true;
        f = open_file(file_name, false);
    }
    if (f == nullptr) {
        error = "not found";
        return false;
    }

    std::fseek(f, 0, SEEK_END);
    const long size = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    // Длина может быть и не кратной сектору: недостающее в последнем
    // секторе читается как пустой диск
    if (size <= 0) {
        std::fclose(f);
        error = "size";
        return false;
    }

    compat_lock_guard lock(m_mutex);
    close_locked();
    m_file = f;
    m_file_name = file_name;
    m_file_size = (uint64_t)size;
    m_size = (m_file_size + SECTOR_SIZE - 1) / SECTOR_SIZE * SECTOR_SIZE;
    m_read_only = read_only;
    return true;
}

void HddImage::close_locked()
{
    ++m_generation;
    if (m_file != nullptr) {
        std::fclose(m_file);
        m_file = nullptr;
    }
    m_source.reset();
    m_file_name.clear();
    m_size = 0;
    m_file_size = 0;
    m_fill = 0;
    m_overlay.clear();
}

bool HddImage::open_source(std::unique_ptr<HddSource> source, const std::string &name)
{
    close();
    if (!source || source->size() == 0) return false;
    const uint64_t size = source->size();
    compat_lock_guard lock(m_mutex);
    close_locked();
    m_source = std::move(source);
    m_file_name = name;
    m_file_size = size;
    m_size = (size + SECTOR_SIZE - 1) / SECTOR_SIZE * SECTOR_SIZE;
    m_read_only = true;
    return true;
}

void HddImage::close()
{
    compat_lock_guard lock(m_mutex);
    close_locked();
}

void HddImage::set_volatile(bool on)
{
    compat_lock_guard lock(m_mutex);
    m_volatile = on;
    if (!on) m_overlay.clear();
}

bool HddImage::is_led_on()
{
    const unsigned n = m_accesses.load();
    const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
    if (n != m_led_seen) {
        m_led_seen = n;
        m_led_start = now;
        m_led_active = true;
    } else if (m_led_active && now - m_led_start > std::chrono::milliseconds(500)) {
        m_led_active = false;
    }
    return m_led_active;
}

void HddImage::extend(uint64_t size, uint8_t fill)
{
    compat_lock_guard lock(m_mutex);
    if (!attached()) return;
    m_fill = fill;
    if (size > m_size) m_size = size;
}

// Байты образа, сколько их есть в файле, а дальше - пустой диск
bool HddImage::read_file(uint64_t offset, uint8_t * buffer, size_t length)
{
    size_t have = 0;
    if (offset < m_file_size)
        have = (m_file_size - offset < length) ? (size_t)(m_file_size - offset) : length;
    if (have > 0) {
        if (m_source) {
            if (!m_source->read(offset, buffer, have)) return false;
        } else {
            if (offset > 0x7FFFFFFFull) return false;
            if (std::fseek(m_file, (long)offset, SEEK_SET) != 0) return false;
            if (std::fread(buffer, 1, have, m_file) != have) return false;
        }
    }
    memset(buffer + have, m_fill, length - have);
    return true;
}

bool HddImage::read(uint64_t offset, uint8_t * buffer)
{
    compat_lock_guard lock(m_mutex);
    if (!attached() || offset + SECTOR_SIZE > m_size) return false;
    m_accesses++;
    const auto kept = m_overlay.find(offset);
    if (kept != m_overlay.end()) {
        memcpy(buffer, kept->second.data(), SECTOR_SIZE);
        return true;
    }
    return read_file(offset, buffer, SECTOR_SIZE);
}

bool HddImage::write(uint64_t offset, const uint8_t * buffer)
{
    compat_lock_guard lock(m_mutex);
    if (!attached() || m_write_protect || offset + SECTOR_SIZE > m_size) return false;
    m_accesses++;
    if (m_volatile || m_source) {
        // Файл только на чтение этому не мешает: в него ничего не пишется.
        // Внешний источник иначе и не пишется
        memcpy(m_overlay[offset].data(), buffer, SECTOR_SIZE);
        return true;
    }
    if (m_read_only || offset > 0x7FFFFFFFull) return false;
    if (offset > m_file_size && m_fill != 0) {
        // Запись за концом обрезанного образа: промежуток - пустой диск. Он
        // может быть в сотню мегабайт (каталог в конце тома), и пишется
        // крупными кусками. Нулями его заполняет сама ОС: запись за концом
        // файла удлиняет его нулями
        const size_t chunk = 64 * 1024;
        const std::vector<uint8_t> blank(chunk, m_fill);
        if (std::fseek(m_file, (long)m_file_size, SEEK_SET) != 0) return false;
        for (uint64_t p = m_file_size; p < offset; ) {
            const size_t n = (offset - p < chunk) ? (size_t)(offset - p) : chunk;
            if (std::fwrite(blank.data(), 1, n, m_file) != n) return false;
            p += n;
        }
        m_file_size = offset;
    }
    if (std::fseek(m_file, (long)offset, SEEK_SET) != 0) return false;
    if (std::fwrite(buffer, 1, SECTOR_SIZE, m_file) != SECTOR_SIZE) return false;
    if (std::fflush(m_file) != 0 || std::ferror(m_file)) return false;
    if (offset + SECTOR_SIZE > m_file_size) m_file_size = offset + SECTOR_SIZE;
    return true;
}

//The image with the written sectors already merged in: byte for byte what
//the guest sees, which the file on disk may never have had
bool HddImage::contents_locked(std::vector<uint8_t> &image)
{
    if (!attached() || m_size == 0) return false;
    image.assign(static_cast<size_t>(m_size), 0);
    //In pieces, so that one request does not hold the source for long
    const size_t piece = 1024 * 1024;
    for (size_t p = 0; p < image.size(); p += piece) {
        const size_t n = (image.size() - p < piece) ? image.size() - p : piece;
        if (!read_file(p, image.data() + p, n)) return false;
    }
    for (std::map<uint64_t, std::array<uint8_t, SECTOR_SIZE>>::const_iterator it = m_overlay.begin();
         it != m_overlay.end(); ++it)
        if (it->first + SECTOR_SIZE <= image.size())
            memcpy(image.data() + it->first, it->second.data(), SECTOR_SIZE);
    return true;
}

bool HddImage::contents(std::vector<uint8_t> &image)
{
    compat_lock_guard lock(m_mutex);
    return contents_locked(image);
}

void HddImage::save_state(StateWriter &w, const char * key, const std::string &device_name,
                          bool preserve_length)
{
    compat_lock_guard lock(m_mutex);
    std::vector<uint8_t> image;
    if (!contents_locked(image)) {
        w.media_error(device_name);
        return;
    }
    // WD1010 checks the physical byte count. Omit only the implicit padding
    // of a partial sector, never an extended disk or a sector written in RAM.
    if (preserve_length && m_size > m_file_size && m_size - m_file_size < SECTOR_SIZE &&
        m_size % SECTOR_SIZE == 0 && !m_overlay.count(m_size - SECTOR_SIZE))
        image.resize(static_cast<size_t>(m_file_size));
    if (preserve_length) w.n64("image_bytes", image.size());
    w.blob(key, dsk_tools::get_filename(m_file_name.empty() ? (device_name + ".img") : m_file_name),
           image.data(), image.size());
}
