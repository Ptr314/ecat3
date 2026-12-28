// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: The DW hard disk controller: the board of the Электроника МС 0585 and its ДВК copy

#pragma once

#include "emulator/core.h"
#include "emulator/devices/common/hdd_image.h"

// DW hard disk controllers on Э-85 (3.858.232, e85-knmd) and the
// derivative ДВК КЗД (3.057.316, dvk-dw) share firmware and differ
// in their bus interfaces. This class implements registers,
// commands, sector buffer, errors, sector search, track IDs, image
// access and timing per Э-85 ТО5. While busy only РСНУ responds.
// Other accesses time out and trap through vector 4 (ТО5 §4.6.1,
// also ДВК КЗД per Alex_K). Subclasses map addresses, convert ЗОА
// and ЗОБ to interrupts and specify sector layout within image tracks.
//
//   +0   РИ      Reads 000401. Access clears ЗОБ.
//   +4   РОШПК   High byte holds errors cleared by reset and every command
//                (see dw_controller.cpp). Low byte sets precompensation, write only.
//   +6   РАССЗ   Sector (0-4) and service byte (8-15). Access clears ЗОА
//                and rewinds the buffer.
//   +10  РД      Buffer word. Access clears ЗОБ. Next word ready after word_time.
//                Without a command both reads and writes wrap continuously.
//   +12  РАЦ     Cylinder, 10 bits.
//   +14  РАП     Head, 3 bits.
//   +16  РКС2    Low byte selects command (020 home, 040 read, 060 write,
//                120 format, only bits 6-4 count). High byte indicates 400 error,
//                4000 data request 2, 10000 seek complete, 40000 drive ready.
//                Access clears ЗОА and rewinds the buffer.
//   +20  РСНУ    1 operation complete (ЗОА), 10 reset (write), 200 data request 1
//                (ЗОБ), 400 5 MB drive, 100000 busy.
//
// Reset via init or РСНУ bit 10 asserts busy for init_time during self-test
// and homing, then signals ЗОА. Without a drive it never finishes.
// Search for a missing sector for two revolutions (format_time each).
// A failed read still signals ЗОБ and data request with error bits, then ЗОА
// after the buffer drains. A failed write signals ЗОА with error. The buffer
// pointer counts words. On wrap firmware repeats the final action, e.g.
// rewriting a sector. The drive decodes only enough РАП bits to select
// its heads but the controller compares full register values against IDs.
// Keep ID head numbers outside the image for tracks formatted this session.
//
// Parameters include heads, sectors, cylinders (default from image size),
// small (5 MB jumper, default from cylinder count), and seek_time, step_time,
// word_time, init_time and format_time in microseconds. known_geometry()
// overrides heads, sectors and cylinders for recognized image sizes.
class DWController: public AddressableDevice, public HddImageOwner
{
private:
    // Ring of register accesses exposed as trace.
    // Each entry records direction, register and value.
    struct TraceEntry { uint16_t kind; uint16_t reg; uint16_t value; };
    TraceEntry m_trace[1024] = {};
    unsigned int m_trace_next = 0;
    void trace(unsigned int kind, unsigned int reg, unsigned int value);

    Interface i_init;

    MemoryMapper * m_mapper = nullptr;
    unsigned int m_refused = 0;         // accesses refused by the busy board

    // Scheduled event in microseconds
    unsigned int m_event = 0;
    uint64_t m_timeout = 0;
    uint64_t m_acc = 0;
    // Keep word-ready separate so a data register access
    // cannot cancel a pending reset, read or write.
    uint64_t m_word_timeout = 0;
    uint64_t m_word_acc = 0;
    bool m_word_pending = false;
    unsigned int m_seek_us = 0;
    unsigned int m_step_us = 0;
    unsigned int m_word_us = 0;
    unsigned int m_init_us = 0;
    unsigned int m_rev_us = 0;          // one revolution

    int m_small = -1;                   // 5 MB jumper, -1 selects by cylinder count

    unsigned int m_err = 0;
    unsigned int m_sector = 0;
    unsigned int m_cyl = 0;
    unsigned int m_head = 0;
    unsigned int m_csr = 0;
    unsigned int m_track = 0;           // current head position
    unsigned int m_command = 0;
    unsigned int m_pointer = 0;         // buffer word address and word count

    uint16_t m_buf[256] = {};

    // Track ID head indexed by cylinder * 8 + physical head
    enum { ID_TRACKS = 1024 * 8 };
    uint8_t m_id_head[ID_TRACKS];

    unsigned int m_reads = 0;
    unsigned int m_writes = 0;
    unsigned int m_formats = 0;

    emulator::Result attach(const std::string &file_name);
    void reset_ids();
    void schedule(unsigned int event, unsigned int us);
    void schedule_word();
    unsigned int seek_us(unsigned int cylinder) const;
    bool small_drive() const;
    void set_status(unsigned int status);
    void raise_done();
    void clear_done();
    void raise_data();
    void clear_data();
    void command(unsigned int cmd);
    bool refused(unsigned int address);
    void next_word();
    void csr_touched();
    void buffer_end();
    unsigned int physical_head() const;
    bool track_offset(uint64_t &offset) const;
    bool sector_found(uint64_t &offset) const;
    void finish();
    void fail(unsigned int err);
    void give_buffer();
    void complete(unsigned int err);
    void read_done();
    void write_done();
    void format_done();
    void event_done(unsigned int event);

protected:
    // Register indices in words within the window
    enum Reg {
        DW_ID = 0, DW_ERR = 2, DW_SECTOR = 3, DW_DATA = 4, DW_CYL = 5,
        DW_HEAD = 6, DW_CSR = 7, DW_STATUS = 8, DW_NONE = 0xFF
    };
    // РСНУ bits
    static const unsigned int ST_DONE  = 0000001;
    static const unsigned int ST_INIT  = 0000010;
    static const unsigned int ST_DRQ1  = 0000200;
    static const unsigned int ST_SMALL = 0000400;
    static const unsigned int ST_BUSY  = 0100000;
    // ЗОА signals operation complete, ЗОБ requests data
    enum Request { REQ_A = 0, REQ_B = 1 };
    // Firmware action on buffer wrap persists beyond command completion. Do nothing,
    // signal ЗОА after draining, write or format. Values match the snapshot format.
    enum Op { OP_NONE = 0, OP_READ, OP_WRITE, OP_FORMAT };
    enum Event { EV_NONE = 0, EV_RESTORE, EV_READ, EV_WRITE, EV_FORMAT, EV_READ_MISS, EV_WRITE_MISS, EV_INIT };

    HddImage m_image;
    unsigned int m_cylinders = 0;
    unsigned int m_cfg_cylinders = 0;   // configured value, 0 derives from image size
    unsigned int m_cfg_heads = 4;
    unsigned int m_cfg_sectors = 16;
    unsigned int m_heads = 4;           // mounted image
    unsigned int m_sectors = 16;
    bool m_grows_image = false;         // pad short images with zeros

    unsigned int m_status = 0;          // РСНУ excluding bus-specific bits
    unsigned int m_op = OP_NONE;

    DWController(InterfaceManager *im, EmulatorConfigDevice *cd, unsigned int window);

    bool busy() const { return (m_status & ST_BUSY) != 0; }
    unsigned int pending_event() const { return m_event; }
    // Older snapshot with a different event using the same countdown
    void set_pending_event(unsigned int event) { m_event = event; }
    // Legacy snapshot with word readiness in the shared event
    void adopt_word_event();
    void set_buffer_position(unsigned int pointer) { m_pointer = pointer & 255; }

    // Parameters loaded. Mount the configured image and start initialization.
    emulator::Result load_image();
    emulator::Result open_image(const std::string &file_name);
    void init_controller();

    //Board-specific bus and image operations
    virtual bool geometry_ok() const = 0;
    // Identify drive by image byte count.
    // False selects configured geometry.
    virtual bool known_geometry(MAYBE_UNUSED uint64_t size, MAYBE_UNUSED unsigned int &heads,
                                MAYBE_UNUSED unsigned int &cylinders, MAYBE_UNUSED unsigned int &sectors) const
        { return false; }
    // Position of this sector number on the image track, false if absent
    virtual bool image_sector(unsigned int id, unsigned int &index) const
        { index = id; return id < m_sectors; }
    // Register at address or DW_NONE for no responder
    virtual unsigned int reg_of(unsigned int address) const = 0;
    // ЗОА or ЗОБ changed level
    virtual void request_changed(unsigned int request, bool up) = 0;
    // Initialize the board before clearing requests
    virtual void bus_init() {}
    // РСНУ write before any initialization it triggers
    virtual void status_written(MAYBE_UNUSED unsigned int value) {}

    unsigned int read_reg(unsigned int reg, bool peek);
    void write_reg(unsigned int reg, unsigned int value);

public:
    std::string files;
    HddImage & hdd_image() override { return m_image; }
    const std::string & hdd_files() const override { return files; }

    emulator::Result load_config(SystemData *sd) override;
    void reset(bool cold) override;
    void clock(unsigned int counter) override;
    void interface_callback(unsigned int callback_id, unsigned int new_value, unsigned int old_value) override;

    unsigned int get_value(unsigned int address) override;
    void set_value(unsigned int address, unsigned int value, bool force=false) override;
    unsigned int get_value_word(unsigned int address) override;
    void set_value_word(unsigned int address, unsigned int value, bool force=false) override;
    unsigned get_direct(unsigned address) override;

    ConfigFields get_config_fields() override;
    std::vector<DeviceFieldInfo> get_device_fields() override;
    std::vector<DeviceCommandInfo> get_device_commands() override;
    bool get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out) override;
    emulator::Result send_command(const std::string &command, const std::string &parameters) override;
    void save_state(StateWriter &w) override;
    emulator::Result load_state(const StateReader &r) override;
    bool state_owns_file(const std::string &parameter) const override
        { return parameter == "image"; }
};
