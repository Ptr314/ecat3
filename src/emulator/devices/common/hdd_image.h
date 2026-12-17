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

// Образ винчестера - файл, в который машина пишет прямо, как в свой диск.
// Отдельно от контроллера, потому что у всех контроллеров он один и тот же:
// открыть на запись (а нет - только на чтение), прочитать и записать сектор
// по смещению, запретить запись, писать в память вместо файла, отдать образ
// со всеми записями в снимок состояния и взять его оттуда.
//
// Меню окна вставляет и вынимает образ из потока GUI, пока машина читает
// сектор в потоке эмуляции, поэтому каждый обмен берёт замок.
// Образ, которого нет в файловой системе процесса: в браузере - файл, выбранный
// посетителем на своём компьютере; он читается по кускам и в память целиком
// не попадает. Писать в него нельзя, записи остаются в памяти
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
    // Источник по имени файла, или пустой, если имя обычное. Ставит фронтенд
    // (веб-версия); в настольной сборке не задан
    typedef std::unique_ptr<HddSource> (*SourceFactory)(const std::string &file_name);
    static SourceFactory source_factory;

    static const unsigned int SECTOR_SIZE = 512;

    ~HddImage();

    // Открывает файл; при неудаче гнездо остаётся пустым, текст ошибки - в error.
    // read_only - не пытаться открыть на запись: образу, запись в который идет
    // в память (set_volatile), файл на запись не нужен, а открытый так файл
    // поставки другие процессы (параллельный прогон тестов) могут не прочитать
    bool open(const std::string &file_name, std::string &error, bool read_only = false);
    // Образ из источника, а не из файла (файл карты microSD AZBK, записанный
    // машиной только в память): читается из него, записи остаются в памяти
    bool open_source(std::unique_ptr<HddSource> source, const std::string &name);
    void close();

    bool file_backed() const { return m_file != nullptr; }
    bool attached() const { return m_file != nullptr || m_source; }
    const std::string & file_name() const { return m_file_name; }
    // Размер, округленный вверх до сектора, или больше - после extend()
    uint64_t size() const { return m_size; }
    // Exact length and mount identity for timed operations on strict images.
    uint64_t file_bytes() const { return m_file_size; }
    unsigned generation() const { return m_generation; }

    // Накопитель больше файла: образ обрезан по последнему занятому сектору.
    // Сектора за концом файла читаются байтами fill (пустой диск), запись
    // туда дописывает файл, заполняя промежуток тем же
    void extend(uint64_t size, uint8_t fill);
    bool is_protected() const { return m_read_only || m_write_protect; }

    void set_write_protect(bool on) { m_write_protect = on; }
    bool write_protect() const { return m_write_protect; }
    // Записи остаются в памяти, файл не меняется; выключение их забывает
    void set_volatile(bool on);
    bool is_volatile() const { return m_volatile; }

    bool read(uint64_t offset, uint8_t * buffer);
    bool write(uint64_t offset, const uint8_t * buffer);

    // Лампочка обращения: горит, пока идут чтения и записи, и ещё полсекунды
    // после последнего. Обмены отмечает поток эмуляции, спрашивает окно или
    // страница - один опрашивающий поток
    bool is_led_on();

    // Образ целиком, с записанными секторами
    bool contents(std::vector<uint8_t> &image);

    // Образ вместе с записанными секторами - в снимок под ключом key. Снимок
    // кладёт копию файла в свой архив; при восстановлении устройство
    // открывает эту копию и пишет уже только в память (set_volatile)
    void save_state(StateWriter &w, const char * key, const std::string &device_name,
                    bool preserve_length = false);

private:
    std::FILE * m_file = nullptr;
    std::unique_ptr<HddSource> m_source;
    std::string m_file_name;
    unsigned m_generation = 0;
    uint64_t m_size = 0;
    uint64_t m_file_size = 0;           // сколько байт на самом деле в файле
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

// Контроллер с образом винчестера: через это веб-страница показывает образ
// и сохраняет его, не зная, какой это контроллер
class HddImageOwner
{
public:
    virtual ~HddImageOwner() {}
    virtual HddImage & hdd_image() = 0;
    // Фильтр файлов образа, как в параметре files
    virtual const std::string & hdd_files() const = 0;
};
