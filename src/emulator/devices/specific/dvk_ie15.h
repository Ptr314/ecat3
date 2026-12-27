// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: 15ИЭ-00-013 terminal (ДВК-1, ДВК-2): its logic block and 15ВВВ keyboard

#pragma once

#include <atomic>
#include <deque>

#include "emulator/core.h"
#include "emulator/thread_compat.h"
#include "emulator/devices/common/mapkeyboard.h"

class IE15IO;
class IE15Display;

// The 15ИЭ terminal and the Ириша share the 15ВВВ-97-006 keyboard codes
// (data/15vvv.keys, encoder ROM 15bbb.rt5). On the Ириша the codes go to
// a computer port. Here they go to ie15-io. The five mode switches send
// no codes (KEY_ROLE_TOGGLE). The firmware can read ДУП, ЛИН, РЕД and СДВ
// through ports. The model tracks ПЧ only for its switch and lamp.
//
// Five of the eight lamps above the keys mirror the switches (MAME
// ie15.cpp). ЛАТ indicates Latin mode, НР follows the lowercase latch
// and ПРД stays lit. Only the firmware controls РУС/ЛАТ and the ЛАТ lamp
// via flag 4. With SA1 in its normal position (1-2), РУС and ЛАТ send
// $0E and $0F and repeat like other keys in the main block.
//
// ДК identifies the cursor block and numeric keypad. In VT52 mode the
// firmware turns the arrows and Home into ESC sequences. Home and СУ+H
// both produce $08. ДК tells the firmware to prefix Home with ESC and
// send СУ+H as a single byte.
//
// IE15IO needs both press and release to maintain the ready flag.
// The host key code or the key ID in the drawing identifies the key
// across both events.
class IE15Keyboard: public MapKeyboard
{
private:
    IE15IO * m_terminal = nullptr;
    bool m_dk = false;
    std::string m_token;            // key whose code send_key() is forwarding
    std::string m_caps_id;          // РУС or ЛАТ held by the host РУС/ЛАТ key
    // Host keys arrive on the GUI thread, TYPE and paste on the emulation
    // thread. Serialize access to the shared token and ДК bit. With m_turn
    // held, call send_id() directly. send_key_id() takes the same lock.
    compat_mutex m_turn;
    void send_id(const std::string &id, bool press);
    // Cache the switches as SW_* bits. Each firmware poll would otherwise
    // take a mutex and look up a string in toggled().
    std::atomic<unsigned> m_switches{0};

protected:
    void toggles_changed() override;
    void send_key(unsigned int value, bool alt = false) override;
    void send_key_id(const std::string &id, bool press) override;
    bool port_required() const override { return false; }

public:
    IE15Keyboard(InterfaceManager *im, EmulatorConfigDevice *cd);
    emulator::Result load_config(SystemData *sd) override;
    void reset(bool cool) override;
    void key_down(unsigned int key) override;
    void key_up(unsigned int key) override;
    std::vector<Indicator> indicators() const override;
    void save_state(StateWriter &w) override;
    emulator::Result load_state(const StateReader &r) override;

    void set_terminal(IE15IO * t) { m_terminal = t; }
    enum { SW_DUP = 1, SW_LIN = 2, SW_RED = 4, SW_PCH = 8, SW_SDV = 16 };
    bool switch_on(unsigned sw) const { return (m_switches.load(std::memory_order_relaxed) & sw) != 0; }
    // On the emulation thread, keep the encoder in step with firmware
    // flag 4 (MAME set_ruslat). SO/SI from the computer also change it.
    void follow_ruslat(bool lat) { if (rus_mode == lat) set_rus(!lat); }
};

// The 15ИЭ displays 80 columns by 25 rows. Each cell is 10 x 11 pixels
// on an 800 x 275 surface. The КОИ-8 character generator holds 256 glyphs
// of 7 x 8 dots, eight bytes per glyph with bit 7 on the left. IE15IO
// controls raster timing on the emulation thread. It calls draw_line()
// at the end of each visible scan line and end_frame() after the last.
class IE15Display: public GenericDisplay
{
private:
    // Cache the character generator at reset. A font ROM declared after
    // the display may still be empty during load_config().
    Memory * m_font_rom = nullptr;
    std::vector<uint8_t> m_font;
    uint32_t m_colors[2] = {0, 0};
    uint8_t m_palette[2][3] = {{0, 0, 0}, {0, 255, 0}};
    // Read-only view of IE15IO's VRAM for text and status. Reading through
    // port 00 would advance the beam's address counter and clear the latch.
    const uint8_t * m_vram = nullptr;

    // The text and status fields read live VRAM at the start addresses
    // sampled on scan line 0 of each row. _FFFF means the first cell
    // was blanked. All rows share one ФЛ7 sample. Snapshots preserve
    // the addresses and this sample.
    unsigned int m_row_addr[25];
    bool m_fl7 = false;             // ФЛ7 from cell 0 of the most recently sampled row

protected:
    void render_all(bool force_render) override;

public:
    static const unsigned WIDTH = 800;
    static const unsigned ROWS = 25;
    static const unsigned CELL_H = 11;
    static const unsigned HEIGHT = ROWS * CELL_H;

    IE15Display(InterfaceManager *im, EmulatorConfigDevice *cd);
    emulator::Result load_config(SystemData *sd) override;
    void reset(bool cold) override;
    void set_renderer(VideoRenderer &vr) override;
    void get_screen_constraints(unsigned int * sx, unsigned int * sy) override;
    bool own_frames() const override { return true; }

    // Each cell holds the byte fetched by the beam and these ГС display signals.
    static const uint16_t CELL_SHOW = 0x100;    // show glyph, otherwise leave cell dark
    static const uint16_t CELL_CTRL = 0x200;    // visible blink phase for control codes
    static const uint16_t CELL_FL7 = 0x400;     // ФЛ7 replaces code bit 7 with bit 5

    // Draw 80 cells at raster line y (0 starts the status row).
    // line runs from 0 to 10 within the cell. On line 0, row_addr
    // supplies the first character's VRAM address or _FFFF if blanked.
    void draw_line(unsigned y, unsigned line, const uint16_t * cells, unsigned row_addr);
    void end_frame();
    void set_vram(const uint8_t * vram) { m_vram = vram; }

    std::vector<DeviceFieldInfo> get_device_fields() override;
    bool get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out) override;
    void save_state(StateWriter &w) override;
    emulator::Result load_state(const StateReader &r) override;
};

// The terminal's microprogrammed processor (МПУ, ie15-cpu) reaches this
// logic through ports 00-17 and flags 20-27 in its mapper. The port map
// follows MAME ie15.cpp. See ТО 15ИЭ section 6.1 for the boards.
// Port numbers and the return value 200 are octal.
//
// Port   Read                                  Write
//  00    VRAM byte                             Store the byte on the second OTA 00
//        A read or completed write advances the 12-bit address by one.
//        A read cancels the first OTA 00 of an incomplete pair.
//  01    0 if a received byte is waiting
//  02                                          Set VRAM address bits 4-11
//  03                                          Set bits 0-3 from the high nibble
//  04                                          Increment the VRAM address
//  05                                          Decrement the VRAM address
//  06    Read byte and clear receive ready     Transmit a byte
//  07                                          Send a break (unmodelled)
//  10    200 if the transmitter is free        Ring the bell
//  11    Key code
//  12    200 if РЕД is down (normal operation)
//  13    0 if the keyboard has a code ready
//  14    200 if СДВ is down (setup)            Baud rate (code 0 = 9600, 7 = 75)
//  15    200 if ДК is set (cursor or keypad)   Clear keyboard ready
//  16    200 if ДУП is down
//  17    200 if ЛИН is down
//
// Port  Flag  Read                                Write
//  20    0    Horizontal blanking                 РИН (video enable)
//  21    1    МСВ (marker lines 8-10)             Cursor under this row
//  22    2    Outside vertical blank (ОКРН low)   1 short bell, 0 long bell
//  23    3    ФЛ7                                 Blank the status row
//  24    4    РУС/ЛАТ (1 for ЛАТ)                 Select РУС/ЛАТ
//  27    7                                        ФЛ7 (КОИ-7 Н2)
//
// With ФЛ7 set, the character generator takes bit 5 of the code in place
// of bit 7, so lowercase Latin letters appear as uppercase Cyrillic.
// The firmware reads flag 3 to check ФЛ7 before changing flag 7.
//
// Keyboard ready (ТО 6.1.5.2, Alex_K, zx-pk.ru thread 36791) is set on
// a press and again at 15 Hz after a one-second hold. A write to port 15
// or release of the selected key clears it. The matrix counter stops at
// the first held key. With autorepeat enabled (setup group II, bit 2
// clear), the firmware clears ready after taking the code. With repeat
// disabled it waits for release before accepting another key.
//
// The firmware polls once per frame. Stretch short presses (a tap on
// the drawing or a script key with no delay) to at least 40 ms. After
// release, allow 6.4 ms for a full scan of 64 positions at 10 kHz before
// selecting the next held key. This lets the firmware see ready clear.
//
// The bell (ИВВ, ТО 6.1.5.4) drives ~beep at 2400 Hz. A write to port
// 10 samples flag 2 and starts a 0.15 s tone if set or a 0.4 s tone
// if clear (measured on hardware, zx-pk.ru thread 20744).
//
// The 3.08 MHz МПУ clock gives five dots per tick at 15.4 MHz. Each
// scan line takes 200 ticks including 40 of horizontal blanking.
// A frame spans 28 rows of 11 lines (61,600 ticks at 50 Hz). Rows
// 2-26 are visible, leaving three rows for vertical blanking (ОКРН).
// At the end of horizontal blanking, МСВ reports whether the next
// scan line is a marker line, as in MAME.
//
// The beam samples cell x at tick 40 + 2x for all 80 columns. It shares
// a single VRAM address counter with the МПУ. With РИН set (flag 0),
// each fetch advances the counter, so the firmware reloads the next
// line's start address during every horizontal blank. video_sync()
// processes the cells the beam has already passed before the МПУ
// reads port 00, writes ports 00-05 or changes flags 0, 1, 3 or 7.
//
// This accounts for the "snow" described by Titus (zx-pk.ru, EmuStudio
// thread). The firmware disables video while clearing a row. If that
// takes longer than the three marker lines, the next scan line starts
// dark. If video resumes without an address reload, the beam continues
// from the address left by the firmware's writes.
//
// As on the DL11 link to the КСМ, the serial interfaces carry whole
// bytes. ~txd sends a byte after ten bit periods at the selected baud
// rate. ~rxd accepts each byte from the computer immediately. If the
// previous byte is still unread, it is overwritten and an overrun
// is counted.
class IE15IO: public AddressableDevice
{
private:
    Interface i_txd;
    Interface i_rxd;
    Interface i_beep;

    IE15Display * m_display = nullptr;
    IE15Keyboard * m_keyboard = nullptr;
    // Both ДВК-1 and ДВК-2 use 4 KiB of plain RAM for ie15-vram. The
    // МПУ accesses it only through these ports. IE15IO implements the
    // address counter and write latch. RAM owns and saves the bytes.
    // Using its buffer avoids a virtual call per fetch (up to 80 x 275
    // cells per frame at 50 Hz). On reset, IE15IO binds both views.
    // Memory::load_state() restores the bytes in place.
    // Direct access requires writable RAM without access callbacks.
    // load_config() only checks for a Memory device of at least 4 KiB.
    Memory * m_vram_dev = nullptr;
    uint8_t * m_vram = nullptr;

    // Video memory (ЗУ)
    unsigned int m_ptr = 0;             // 12-bit VRAM counter shared with the beam
    bool m_latch = false;               // first OTA 00 of a pair has executed

    // Output flags
    bool m_video = false;               // 0  РИН (video enable)
    bool m_cursor = false;              // 1  cursor marker
    bool m_short_beep = false;          // 2  short bell
    bool m_status_off = false;          // 3  blank the status row
    bool m_lat = false;                 // 4  ЛАТ
    bool m_fl7 = false;                 // 7  ФЛ7

    // Raster timing
    unsigned int m_pos = 0;             // tick within the scan line
    unsigned int m_line = 0;            // scan line within the frame
    bool m_line_drawn = false;          // horizontal blanking has ended on this line
    bool m_marker = false;              // МСВ for the next scan line
    bool m_line_on = false;             // collecting a visible line in m_cells
    unsigned int m_draw_x = 0;          // cells already sampled on this line
    unsigned int m_row_start = _FFFF;   // VRAM address of cell 0, _FFFF if blanked
    uint16_t m_cells[80];
    bool m_cells_on = false;            // at least one cell with РИН set
    bool m_cells_off = false;           // at least one cell with РИН clear
    unsigned int m_snow = 0;            // glyph lines (0-7) with both states of РИН
    unsigned int m_frame = 0;

    // Serial link
    uint8_t m_rx_char = 0;
    bool m_rx_full = false;
    uint8_t m_tx_char = 0;
    bool m_tx_busy = false;
    uint64_t m_tx_left = 0;
    unsigned int m_speed = 0;           // baud rate selector, 0 for 9600
    std::deque<uint8_t> m_feed;         // bytes queued by the receive command
    uint64_t m_feed_left = 0;

    // Bell
    uint64_t m_beep_left = 0;           // ticks remaining in the tone
    uint64_t m_beep_phase = 0;          // half-cycle phase in units of 1/4800 tick
    bool m_beep_level = false;

    // GUI and script input queue key events. Only clock() applies
    // them to the keyboard matrix.
    struct KeyEvent {
        std::string token;
        uint8_t code;
        bool dk;
        bool press;
    };
    struct HeldKey {
        std::string token;
        uint8_t code;
        bool dk;
        bool released;                  // released, still within the minimum 40 ms hold
        uint64_t held;                  // ticks since the press
    };
    std::deque<KeyEvent> m_key_events;
    compat_mutex m_key_mutex;
    std::atomic<unsigned> m_events_waiting{0};  // skip locking on idle ticks
    std::vector<HeldKey> m_held;        // press order, counter stops at the first key
    std::atomic<unsigned> m_keys_held{0};       // count for the keys field
    bool m_kb_on = false;               // matrix counter stopped on the first key
    uint64_t m_kb_time = 0;             // ticks since the counter stopped
    uint64_t m_kb_next = 0;             // m_kb_time of the next repeat strobe
    uint64_t m_scan_left = 0;           // МПУ ticks left in the scan after release
    uint32_t m_min_hold_clock = 0;      // clock rate used to compute m_min_hold
    uint64_t m_min_hold = 0;            // minimum hold of 40 ms in ticks
    uint8_t m_kb_code = 0;
    bool m_kb_dk = false;
    bool m_kb_ready = false;            // keyboard ready (port 13 reads 0 when set)
    void key_events();
    void keyboard(unsigned int counter);
    void strobe_first();

    unsigned int m_received = 0;
    unsigned int m_sent = 0;
    unsigned int m_overruns = 0;
    unsigned int m_bells = 0;

    uint64_t char_ticks() const;
    void receive(uint8_t c);
    void begin_line();
    void end_line();
    void render_to(unsigned int x_end);
    void video_sync();
    unsigned int read_flag(unsigned int n);
    void write_flag(unsigned int n, bool v);

public:
    IE15IO(InterfaceManager *im, EmulatorConfigDevice *cd);
    emulator::Result load_config(SystemData *sd) override;
    void reset(bool cold) override;
    void clock(unsigned int counter) override;
    void interface_callback(unsigned int callback_id, unsigned int new_value, unsigned int old_value) override;

    unsigned int get_value(unsigned int address) override;
    unsigned int get_direct(unsigned int address) override;
    void set_value(unsigned int address, unsigned int value, bool force = false) override;

    // Either thread can queue a press or release. The token identifies
    // the key and dk marks the cursor block or keypad. An empty token
    // queues a release immediately after the press.
    void key_press(const std::string &token, uint8_t c, bool dk);
    void key_release(const std::string &token);

    std::vector<DeviceFieldInfo> get_device_fields() override;
    bool get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out) override;
    void save_state(StateWriter &w) override;
    emulator::Result load_state(const StateReader &r) override;
    std::vector<DeviceCommandInfo> get_device_commands() override;
    emulator::Result send_command(const std::string &command, const std::string &parameters) override;
};

ComputerDevice * create_ie15_io(InterfaceManager *im, EmulatorConfigDevice *cd);
ComputerDevice * create_ie15_display(InterfaceManager *im, EmulatorConfigDevice *cd);
ComputerDevice * create_ie15_keyboard(InterfaceManager *im, EmulatorConfigDevice *cd);
