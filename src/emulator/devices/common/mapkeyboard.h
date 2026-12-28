// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2025 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: Port-based keyboard device

#pragma once

#include "emulator/utils.h"     // _FFFF in the field initializer below
#include "emulator/devices/common/keyboard.h"

struct KeyMapData {
    unsigned int key_code;
    unsigned int value;
    bool shift;
    bool ctrl;
    bool rus;
};

// The same entry addressed by the machine's own key id instead of a host code.
// Both tables describe one keyboard, they just answer different questions:
// "which host key reaches this" and "what this key of the machine sends".
struct KeyIdData {
    std::string  id;
    unsigned int value;
    bool shift;
    bool ctrl;
    bool rus;
    //Marks the entry a letter key sends when the case latch calls for it (/L).
    //A key without such an entry is left alone by ЗАГЛ and СТР, which is what
    //keeps the digit row working under them.
    bool lcase;
};


class MapKeyboard: public Keyboard
{
private:
    Interface i_ruslat;
    Interface i_ready;
    Interface i_pressed;

    // Interrupt vector handed to the processor with the code. The БК keyboard
    // controller has two: a code typed with АР2, and a handful of control codes
    // whatever the modifiers, go through the second one, and the firmware makes
    // an eight-bit code out of the pair. _FFFF: the machine sees the code alone.
    Interface i_vector;
    unsigned int m_vector = _FFFF;
    unsigned int m_alt_vector = _FFFF;
    std::vector<unsigned int> m_alt_codes;
    bool alt_vector_for(unsigned int code, bool alt) const;

    // Host keys currently held down (fields held and count). Keys pressed on the
    // drawing are counted separately: they carry an id, not a host code.
    std::vector<unsigned int> keys_held;
    std::vector<std::string> ids_down;
    // The held host keys that sent the machine a code: only these drive
    // i_pressed. A modifier is a line of its own that changes the code of a
    // key and is no key itself (НР, СУ, АР2 of the БК are outside the matrix
    // of К1801ВП1-014), and neither is a host key without a code. Shift held
    // after the letter it typed kept the line up, and MK-DOS and ANDOS
    // repeated the letter until Shift was let go
    std::vector<unsigned int> keys_sent;
    void note_sent(unsigned int key);
    void update_pressed();

    // Machine key id of a host code, so that typing on the real keyboard lights
    // the drawing up too. Built by matching the two tables on the value they send.
    std::vector<std::pair<unsigned int, std::string> > code_to_id;
    void build_code_to_id();
    std::string id_of_code(unsigned int code) const;
    // The same lookup for the key groups (`groups`) of the base class
    std::string host_key_id(unsigned int code) const override { return id_of_code(resolve_keypad(code)); }

    // The map names keys of the host keypad (kp0..kp9, kpdot...): the keypad
    // is then this machine's, see keypad_keys(). A keypad key the map lacks is
    // the plain key, as for a keyboard without a keypad
    bool m_keypad = false;
    unsigned int resolve_keypad(unsigned int key) const;

protected:
    bool shift_pressed;
    bool ctrl_pressed;
    bool alt_pressed = false;
    // Alt of the host keyboard, kept apart from the latch on the drawing: letting
    // one of them go must not release the other
    bool host_alt_pressed = false;
    bool alt_held() const { return alt_pressed || host_alt_pressed; }
    // case-latch: a letter typed on the host follows the case latch and the
    // Rus register the way the drawing does, see key_down()
    bool m_case_latch = false;
    unsigned code_ruslat;
    unsigned ruslat_bit;
    unsigned rus_value;
    bool m_use_pin = true;
    bool m_use_codes = false;
    bool m_has_rus_switches = false;
    uint8_t m_rus_switches[2];

    Port * port_value;
    Port * port_ruslat;

    std::vector<KeyMapData> key_map;
    std::vector<KeyIdData> id_map;

    void set_rus(bool new_rus) override;
    // Where a code goes. Virtual for a keyboard that hands it to a terminal
    // (ie15-keyboard) instead of a port the machine reads
    virtual void send_key(unsigned int value, bool alt = false);
    virtual bool port_required() const { return true; }

    //What went out last, so that ПОВТ can send it again
    unsigned int m_last_value = _FFFF;
    bool m_last_alt = false;
    void repeat_key(const std::string &id, bool press) override;

    emulator::Result parse_key_table(const std::vector<std::string> &body, const std::string &file) override;
    int find_id_entry(const std::string &id, bool shift, bool lcase, bool match_rus) const;
    void send_key_id(const std::string &id, bool press) override;
    void set_shift_state(bool pressed) override { shift_pressed = pressed; }
    void save_state(StateWriter &w) override;
    emulator::Result load_state(const StateReader &r) override;
    void set_ctrl_state(bool pressed) override { ctrl_pressed = pressed; }
    bool ctrl_state() const override { return ctrl_pressed; }
    void set_alt_state(bool pressed) override { alt_pressed = pressed; }

public:
    unsigned int rus_switch_key() const override { return (code_ruslat == 0) ? _FFFF : code_ruslat; }
    MapKeyboard(InterfaceManager *im, EmulatorConfigDevice *cd);

    void key_down(unsigned int key) override;
    void key_up(unsigned int key) override;
    bool needs_shift(unsigned int key) override;
    bool key_for_char(unsigned int codepoint, unsigned int &key, bool &shift) override;
    bool keypad_keys() const override { return m_keypad; }

    emulator::Result load_config(SystemData *sd) override;

    void reset(bool cool) override;

    std::vector<DeviceFieldInfo> get_device_fields() override;
    bool get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out) override;
};

ComputerDevice * create_mapkeyboard(InterfaceManager *im, EmulatorConfigDevice *cd);
