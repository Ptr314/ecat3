// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: МС7004 keyboard (a DEC LK201 workalike) on a serial line

#pragma once

#include <deque>

#include "emulator/devices/common/keyboard.h"
#include "emulator/thread_compat.h"

// МС7004 is a DEC LK201 derivative with extra Cyrillic
// keys. Its КР1816ВЕ35 sends LK201 key codes over
// a 4800 baud serial link. The terminal translates codes
// to characters. КСМ uses the ROM table at 0AFD + ~code.
//
// Behaviour follows docs-external/DVK/MC7004_keyboard_original.rom
// and its listing ms7004.lst. It differs from the LK201 specification.
// Ordinary keys send their code on press only. Firmware
// tracks three held keys and ignores a fourth (017D).
// Both ВР keys send $AE and СУ sends $AF. Releasing either
// modifier sends $B3 (0231), even with the other held.
// КСМ clears СУ first and then ВР (0587). Releasing ВР
// while holding СУ therefore leaves ВР active instead
// of СУ until СУ is released, as on the machine.
// Keyboard repeat sends $B4 for the last held key after
// repeat_delay and every repeat_period thereafter (029B). The
// terminal repeats its last character (КСМ 057A unless disabled
// in setup, likewise КЦГД). Exclude ВК ($BD), the top row below $80
// and $80-$8F. The window discards host repeats via isAutoRepeat.
// Terminal commands arrive on ~rxd. Restart $FD replies
// $01 and three zeros (КЦГД factory test KC.SAV error
// 17) and enables repeat. $AB replies $01 $00. $89
// replies $B7 and discards codes until $8B. $D3 replies
// $BA. $E1 and $D9 disable repeat, $E3 enables it.
// P1.3 drives the piezo (~sound). Bell (00E4) lasts 254
// half-periods of 78 cycles, 1.97 kHz for 65 ms. Click (00C7) is
// one 870 us pulse. $A7 and $9F set action bits (045D, 0494).
// Matrix scan processes bell before click (02CA), checking
// enables at that point. $A1 and $99 disable bell and click.
// $23 and $1B followed by 10000xxx enable them. Firmware
// ignores LK201 volume xxx. $FD enables both and clears
// actions. Power-up rings twice unconditionally (013E).
// Despite the manual, ordinary key presses do not click.
// Only repeat ($B4 at 02B6) and $9F trigger clicks.
// For LEDs (0421-066E) $13 plus a byte lights and $11
// plus a byte clears. In 1000abcd, d selects ОЖИД (P2.4),
// c КОМПОЗ (P2.5), b ФКС (P2.6), a СТОП КАДР (P2.7).
// For 1001xxxx the sense reverses. $13 clears P1.5 and $11
// sets it. ЛАТ lights when P1.5 is set. $89 lights ОЖИД
// and $8B clears it. Power-up and $FD clear all lamps.
// Firmware timing assumes 46 machine cycles per 150 us per
// its listing, about 33 ms per scan, 11 scans before repeat
// and a 7710-cycle wait plus transmission and click between
// repeats. Two firmware limitations remain unmodelled. During
// repeat it ignores other keys and during bell it scans none.
//
// Host keypad maps to МС7004 codes 92h-A0h (ВВОД
// 95h) via EmuKey::Keypad and keypad_keys(). Unmapped
// keypad keys fall back to their main counterparts.
//
// As on УК-НЦ, map entries use host key: code
// [+shift|-shift]. Match Latin legends so Russian mode
// follows the МС7004 ЙЦУКЕН layout (use_remap = 0).
// +shift forces ВР and -shift suppresses it even with
// host Shift down. Restore it on release. The letter
// tag marks symbols in the letter group (Ш Щ Э Ч Ю Ъ
// in Latin mode give [ \ ] ^ _ @ and their shifted forms).
//
// The terminal maintains ФКС. To keep marked symbols
// stable, invert ВР when ФКС would alter them. The fks
// parameter selects how to track it. In lamp mode КЦГД
// drives the ФКС lamp and changes only the letter group.
// Invert ВР only with ЛАТ lit because in Russian
// mode those keys are letters and should follow ФКС.
// In toggle mode КСМ drives no lamps but toggles ФКС
// on every press (05CD). Count outgoing $B0 codes.
// КСМ changes letters, digits and symbols, so
// compensate all marked keys. Omit fks to ignore ФКС.
//
// Send a whole byte on ~data at most once per interval clocks
// (one character at 4800 baud). As on УК-НЦ the window
// thread queues codes and the emulation thread drains them.
class MS7004: public Keyboard
{
private:
    enum ShiftMode { SHIFT_ANY, SHIFT_ON, SHIFT_OFF };
    enum FksMode { FKS_NONE, FKS_LAMP, FKS_TOGGLE };

    struct KeyEntry {
        unsigned int host;
        unsigned int code;
        ShiftMode    shift;
        bool         letter;
    };
    std::vector<KeyEntry> m_keys;

    Interface i_data;
    Interface i_rxd;                    // terminal commands, whole bytes
    Interface i_sound;                  // piezo output P1.3

    unsigned int m_interval = 3000;
    unsigned int m_wait = 0;            // clocks until next code

    // Host and firmware down/up key
    // states (firmware byte 36H)
    bool m_shift_host = false;
    bool m_ctrl_host = false;
    bool m_shift_machine = false;
    bool m_ctrl_machine = false;
    unsigned int m_forced = 0;          // marked keys held
    FksMode m_fks_mode = FKS_NONE;
    bool m_fks = false;                 // terminal ФКС from $B0 count (toggle)

    // Held ordinary keys with host key
    // and code, up to three, newest last
    std::vector<std::pair<unsigned int, unsigned int> > m_held;
    // Repeat the last key pressed
    unsigned int m_repeat_delay = 0;    // clocks to first $B4
    unsigned int m_repeat_period = 0;   // clocks between $B4 codes
    unsigned int m_repeat_left = 0;     // clocks to next $B4
    volatile bool m_repeat_armed = false;
    bool m_repeating = false;
    // Terminal-selected modes
    bool m_repeat_on = true;
    bool m_inhibit = false;
    bool m_second = false;              // command waiting for second byte
    unsigned int m_led_command = 0;     // pending $11 or $13
    unsigned int m_sound_command = 0;   // pending $1B or $23

    // Sound enables (22H), actions (25H) and current sound
    bool m_bell_on = true;
    bool m_click_on = true;
    unsigned int m_actions = 0;
    unsigned int m_tone_left = 0;       // remaining toggles
    unsigned int m_tone_wait = 0;       // clocks to next toggle
    unsigned int m_tone_ticks = 0;      // clocks between toggles
    bool m_level = false;
    unsigned int m_bell_half = 1;       // bell half-period in clocks
    unsigned int m_click_pulse = 1;     // click duration in clocks
    unsigned int m_bells = 0;
    unsigned int m_clicks = 0;

    // LED bits 0-3 select ОЖИД, КОМПОЗ, ФКС,
    // СТОП КАДР (P2.4-P2.7). Bit 4 is P1.5 (ЛАТ).
    volatile unsigned int m_leds = 0;

    // On-screen keys (keys) have names and codes. Use KEY_ID_BASE +
    // index as a synthetic host code to distinguish them from host keys.
    std::vector<std::pair<std::string, unsigned int> > m_id_codes;
    std::string id_of_code(unsigned int code) const;

    std::deque<unsigned int> m_queue;
    compat_mutex m_queue_mutex;
    volatile bool m_queued = false;
    unsigned int m_dropped = 0;
    unsigned int m_codes = 0;
    unsigned int m_last = 0;
    unsigned int m_commands = 0;
    std::deque<unsigned int> m_command_log;     // last 16 terminal bytes
    unsigned int m_repeats = 0;

    const KeyEntry * entry_of(unsigned int host) const;
    void press(const KeyEntry &e, bool down);
    void set_shift(bool down, bool forced);
    bool fks_inverts(const KeyEntry &e) const;
    void arm_repeat_locked();
    void send_locked(unsigned int code);
    void enqueue_locked(unsigned int code);
    void command(unsigned int code);
    void led_byte(unsigned int command, unsigned int value);
    void start_tone(unsigned int toggles, unsigned int ticks);
    void sound_clock(unsigned int counter);

protected:
    emulator::Result parse_key_table(const std::vector<std::string> &body, const std::string &file) override;
    void send_key_id(const std::string &id, bool press) override;

public:
    MS7004(InterfaceManager *im, EmulatorConfigDevice *cd);
    emulator::Result load_config(SystemData *sd) override;
    void reset(bool cold) override;
    void clock(unsigned int counter) override;

    void interface_callback(unsigned int callback_id, unsigned int new_value, unsigned int old_value) override;
    void key_down(unsigned int key) override;
    void key_up(unsigned int key) override;
    bool keypad_keys() const override { return true; }
    std::vector<Indicator> indicators() const override;

    std::vector<DeviceFieldInfo> get_device_fields() override;
    bool get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out) override;
    std::vector<DeviceCommandInfo> get_device_commands() override;
    // Save firmware ВР and СУ state, terminal
    // modes and serial timing. Omit queued
    // codes and held keys as host input.
    void save_state(StateWriter &w) override;
    emulator::Result load_state(const StateReader &r) override;
    emulator::Result send_command(const std::string &command, const std::string &parameters) override;
};

ComputerDevice * create_ms7004(InterfaceManager *im, EmulatorConfigDevice *cd);
