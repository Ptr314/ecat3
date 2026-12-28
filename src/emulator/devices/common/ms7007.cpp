// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: MS7007 switch matrix with diode-coded returns for the 8279.

#include "ms7007.h"
#include "keyboard.h"
#include <sstream>

namespace {
// D20 selects a row. The diodes combine the returns of all closed
// contacts, even when two contacts share some (or all) of their RL bits.
class MS7007 : public Keyboard
{
    Interface sl, rl;
    struct Contact { unsigned row, mask; std::string id; };
    std::map<std::string, unsigned> ids;
    struct Binding { unsigned contact; ShiftMode shift; };
    std::map<unsigned, Binding> hosts;
    std::vector<Contact> contacts;
    struct Event { unsigned source, contact; bool down; };
    compat_mutex mutex;
    std::vector<Event> queue;
    std::map<unsigned, unsigned> held;
    bool sync_chord = false;

    void drive_shift(bool down, bool) override {
        queue.push_back({EmuKey::Shift, hosts.at(EmuKey::Shift).contact, down});
    }

    void host_event(unsigned key, bool down) {
        const auto it = hosts.find(key);
        if (it == hosts.end()) return;
        compat_lock_guard lock(mutex);
        const Binding &binding = it->second;
        if (key == EmuKey::Shift) return shift_key(down);
        if (binding.shift != ShiftMode::Keep) {
            shift_symbol(key, binding.shift, down);
            sync_chord = true;
        }
        queue.push_back({key, binding.contact, down});
    }
    void send_key_id(const std::string &id, bool down) override {
        const auto it = ids.find(id);
        if (it == ids.end()) return;
        compat_lock_guard lock(mutex);
        queue.push_back({KEY_NO_REMAP | it->second, it->second, down});
    }
    emulator::Result parse_key_table(const std::vector<std::string> &body,
                                      const std::string &file) override {
        for (const auto &line : body) {
            std::istringstream in(line);
            std::string id, key;
            unsigned row, mask;
            if (!(in >> id >> std::oct >> row >> mask) || id.find("key_") != 0 ||
                row > 7 || !mask || mask > 0377 || ids.count(id))
                return emulator::Result::error(emulator::ErrorCode::ConfigError, file + ": " + line);
            const unsigned index = static_cast<unsigned>(contacts.size());
            ids[id] = index;
            contacts.push_back({row, mask, id});
            register_key_id(id);
            while (in >> key) {
                ShiftMode shift;
                unsigned code = translate_matrix_key(key, shift);
                if (code == _FFFF || hosts.count(code) ||
                    (code == EmuKey::Shift && shift != ShiftMode::Keep))
                    return emulator::Result::error(emulator::ErrorCode::ConfigError, file + ": " + key);
                hosts[code] = {index, shift};
            }
        }
        if (!hosts.count(EmuKey::Shift))
            for (const auto &host : hosts)
                if (host.second.shift != ShiftMode::Keep)
                    return emulator::Result::error(emulator::ErrorCode::ConfigError, file + ": missing shift");
        return emulator::Result::ok();
    }
    void clear_input() {
        compat_lock_guard lock(mutex);
        queue.clear();
        held.clear();
        reset_shift();
        sync_chord = false;
    }

public:
    MS7007(InterfaceManager *im, EmulatorConfigDevice *cd)
        : Keyboard(im, cd), sl(this, im, 3, "sl", MODE_R, 1), rl(this, im, 8, "rl", MODE_W) {}

    emulator::Result load_config(SystemData *sd) override {
        auto result = Keyboard::load_config(sd);
        if (!result) return result;
        if (contacts.empty())
            return emulator::Result::error(emulator::ErrorCode::ConfigError, name + ": missing MS7007 keys");
        return result;
    }
    void reset(bool cold) override {
        Keyboard::reset(cold);
        clear_input();
        rl.change(0);
    }
    emulator::Result load_state(const StateReader &r) override {
        clear_input();
        return Keyboard::load_state(r);
    }
    bool keypad_keys() const override { return true; }
    bool needs_shift_char(char ch, unsigned) override { return ch >= 'A' && ch <= 'Z'; }
    void key_down(unsigned key) override { host_event(key, true); }
    void key_up(unsigned key) override { host_event(key, false); }

    void interface_callback(unsigned, unsigned row, unsigned) override {
        // Synchronous SL strobe from the controller's clock, never the GUI.
        row &= 7;
        {
            compat_lock_guard lock(mutex);
            // Change a synthetic chord on a sweep boundary. Otherwise a key
            // past row 4 can reach the firmware with the previous NR state.
            if (!sync_chord || row == 0) {
                apply_queue();
                sync_chord = false;
            }
        }
        unsigned value = 0;
        for (const auto &key : held) {
            const Contact &c = contacts[key.second];
            if (c.row == row) value |= c.mask;
        }
        rl.change(value);
    }

private:
    void apply_queue() {
        for (const auto &e : queue) {
            if (e.down) held[e.source] = e.contact;
            else held.erase(e.source);
            bool active = e.down;
            if (!active)
                for (const auto &h : held)
                    if (h.second == e.contact) { active = true; break; }
            note_id(contacts[e.contact].id, active);
        }
        queue.clear();
    }
};
}

ComputerDevice *create_ms7007(InterfaceManager *im, EmulatorConfigDevice *cd)
{
    return new MS7007(im, cd);
}
