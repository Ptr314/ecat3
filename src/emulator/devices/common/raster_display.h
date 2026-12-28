// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2025 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: Abstract class for raster displays, which need frame/line events for working

#pragma once

#include "emulator/core.h"

class RasterDisplay:public GenericDisplay
{
private:
    unsigned m_frame_rate;
    unsigned m_half_frame_lines;
    bool m_interlaced;
    unsigned m_line_counter;
    unsigned m_current_line;
    unsigned m_counts_per_line;     // Clocks of a line, rounded down
    unsigned m_frame_clocks = 0;    // Clocks of a frame, exactly
    unsigned m_line_rem = 0;        // m_frame_clocks % m_lines, spread over the lines
    unsigned m_rem_acc = 0;         // Of m_line_rem, what has built up so far
    unsigned m_line_length = 0;     // Of the line being scanned: m_counts_per_line or one more
    unsigned m_screen_line;
    unsigned m_hsync_counter;
    unsigned m_hsync_length_ms;
    unsigned m_counts_hsync;
    unsigned m_counts_sync_end = 0; // Clocks into a line where its horizontal sync pulse ends, 0: no event
    bool m_hsync_active;
    bool m_beam = false;            // The high precision mode as taken at the start of this line

protected:
    // Chosen by the subclass before load_config(): "625/50" (the default),
    // "vp1-037", the 320 line progressive raster of the БК video controller,
    // "uknc", the 312 line progressive raster of the УК-НЦ, or "apple-pal" /
    // "apple-ntsc", the 65 clock lines of the Apple //e (312 / 262 of them),
    // "oric", the 64 clock lines of the Oric ULA, or "pk11", the 312
    // progressive lines of 512 CLC of the PK-11/16
    std::string m_standart;
    unsigned m_lines;
    unsigned m_top_blank;
    unsigned m_bottom_blank;
    // Clocks HSYNC(line, 2) comes after the pulse ends, for a subclass whose
    // event passes a latch on the way. Set before load_config()
    unsigned m_sync_end_delay = 0;

    virtual void FRAME_SYNC() {};
    virtual void VSYNC(const unsigned sync_val) {};
    //sync_val 0 at the line's start, 1 where it is sampled, 2 where its
    //horizontal sync pulse ends (the line boundary for pk11)
    virtual void HSYNC(const unsigned line, const unsigned sync_val) {};
    //The high precision mode: after every clock() of a line that started with
    //the mode on, where the beam is - the visible line and the clocks of the
    //line already passed, out of line_length(). With the mode off the base
    //does not call BEAM. PK-11 also calls it directly to keep DMA running.
    virtual void BEAM(const unsigned line, const unsigned clocks) {};

    // For a fixed-length progressive raster with no pending sample pulse.
    // The row is already in progress. clock() will start the following one.
    void seek_progressive(unsigned row, unsigned clocks) {
        m_screen_line = row;
        m_current_line = row + 1 == m_lines ? 0 : row + 1;
        m_line_counter = m_hsync_counter = clocks;
        m_hsync_active = false;
    }
    unsigned current_row() const { return m_screen_line; }
    unsigned line_clock() const { return m_line_counter; }
    unsigned sync_end_age() const { return m_line_counter - m_counts_sync_end; }

    bool beam_active() const { return m_beam; }
    unsigned line_length() const { return m_line_length; }
    //Clocks of the display's own domain per frame, both fields of an
    //interlaced one
    unsigned frame_clocks() const { return m_frame_clocks; }
    //A frame of another number of lines from here on, for a progressive
    //standard with whole lines (the 50/60 Hz switch of the Oric ULA)
    void set_frame_lines(unsigned lines, unsigned picture_lines)
    {
        m_lines = m_half_frame_lines = lines;
        m_bottom_blank = lines - m_top_blank - picture_lines;
        m_frame_clocks = m_counts_per_line * lines;
        m_line_rem = 0;
    }
    //Pictures a second, reduced: the display's clock over frame_clocks(),
    //times the pictures of a frame (2 for an interlaced one drawn in both
    //fields). For a subclass that calls frame_complete() at each picture's end
    bool raster_frame_rate(uint64_t &num, uint64_t &den, unsigned pictures = 1) const;
public:
    RasterDisplay(InterfaceManager *im, EmulatorConfigDevice *cd);
    emulator::Result load_config(SystemData *sd) override;
    void clock(unsigned int counter) override;
    //To the next line start, sampling point or end of the horizontal sync
    unsigned int clocks_to_event() const override;
    bool has_clock_events() const override { return true; }
    //Reports the end of each frame itself, see GenericDisplay::own_frames()
    bool own_frames() const override { return true; }

    std::vector<DeviceFieldInfo> get_device_fields() override;
    bool get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out) override;
    void save_state(StateWriter &w) override;
    emulator::Result load_state(const StateReader &r) override;
};
