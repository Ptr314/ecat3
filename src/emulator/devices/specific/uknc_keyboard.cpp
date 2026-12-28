// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: УК-НЦ keyboard (МС7007)

#include "uknc_keyboard.h"
#include "emulator/utils.h"
#include "dsk_tools/core.h"

#define KEY_RELEASED    0200        // bit 7 marks release
#define SCAN_SHIFT      0105        // both НР keys

#define QUEUE_LIMIT     16          // pending code limit, discard further input

#define CALLBACK_READ   1           // code register read
#define CALLBACK_ENABLE 2           // interrupt enable bit

UKNCKeyboard::UKNCKeyboard(InterfaceManager *im, EmulatorConfigDevice *cd):
      Keyboard(im, cd)
    , i_ready(this, im, 1, "ready", MODE_W)
    , i_pressed(this, im, 1, "pressed", MODE_W)
    , i_read(this, im, 1, "read", MODE_R, CALLBACK_READ)
    , i_irq_enable(this, im, 1, "irq_enable", MODE_R, CALLBACK_ENABLE)
    , i_virq(this, im, 1, "virq", MODE_W)
    , i_vector(this, im, 16, "vector", MODE_W)
    , i_virq_in(this, im, 1, "virq_in", MODE_R, CALLBACK_ENABLE)
    , i_vector_in(this, im, 16, "vector_in", MODE_R)
    , m_irq(i_virq, i_vector)
{
    m_clocked = true;   // clock() delivers queued codes
}

emulator::Result UKNCKeyboard::load_config(SystemData *sd)
{
    emulator::Result res = Keyboard::load_config(sd);
    if (!res) return res;

    m_vector = read_confg_value(cd, "vector", false, (unsigned int)0300);

    // Key code destination register, 177702 on hardware
    const std::string port_name = read_confg_value(cd, "port-value", false, std::string(""));
    if (!port_name.empty())
        m_port = dynamic_cast<AddressableDevice*>(im->dm->get_device_by_name(port_name, false));
    if (m_port == nullptr)
        return emulator::Result::error(emulator::ErrorCode::ConfigError,
            "{UKNCKeyboard|" + std::string(QT_TRANSLATE_NOOP("UKNCKeyboard", "A port to put the key code into is expected")) + "} " + name);

    // Map host key names to machine key numbers. Modifiers have
    // their own numbers and ROM translates them, so there are
    // no /S modifiers. Symbols can carry a shift annotation.
    const std::string map_file = find_file_location(sd, cd->get_parameter("map", false).value);
    if (map_file.empty())
        return emulator::Result::error(emulator::ErrorCode::ConfigError,
            "{UKNCKeyboard|" + std::string(QT_TRANSLATE_NOOP("UKNCKeyboard", "Keyboard map file is expected")) + "} " + name);

    const std::string content = dsk_tools::utf8_read_file(map_file);
    if (content.empty())
        return emulator::Result::error(emulator::ErrorCode::ConfigError,
            "{UKNCKeyboard|" + std::string(QT_TRANSLATE_NOOP("UKNCKeyboard", "Error reading map file")) + "} " + map_file);

    const std::vector<std::string> lines = split_string(content, '\n', true);
    for (size_t i = 0; i < lines.size(); i++)
    {
        std::string line = str_trim(lines[i]);
        const size_t comment = line.find("//");
        if (comment != std::string::npos) line = str_trim(line.substr(0, comment));
        if (line.empty()) continue;

        const size_t colon = line.find(':');
        if (colon == std::string::npos)
            return emulator::Result::error(emulator::ErrorCode::ConfigError,
                "{UKNCKeyboard|" + std::string(QT_TRANSLATE_NOOP("UKNCKeyboard", "Map file entry is incorrect")) + "} " + line);

        const std::string key_name = str_trim(line.substr(0, colon));
        std::string value = str_trim(line.substr(colon + 1));

        // After a key number, +shift requires
        // НР and -shift suppresses it.
        ShiftMode shift = SHIFT_ANY;
        const size_t space = value.find_first_of(" \t");
        if (space != std::string::npos) {
            const std::string mark = str_trim(value.substr(space));
            value = str_trim(value.substr(0, space));
            if      (mark == "+shift") shift = SHIFT_ON;
            else if (mark == "-shift") shift = SHIFT_OFF;
            else
                return emulator::Result::error(emulator::ErrorCode::ConfigError,
                    "{UKNCKeyboard|" + std::string(QT_TRANSLATE_NOOP("UKNCKeyboard", "Map file entry is incorrect")) + "} " + line);
        }

        const unsigned int host = translate_key(key_name);
        if (host == _FFFF)
            return emulator::Result::error(emulator::ErrorCode::ConfigError,
                "{UKNCKeyboard|" + std::string(QT_TRANSLATE_NOOP("UKNCKeyboard", "Unknown key in the map file")) + "} " + line);

        unsigned int scan;
        try {
            scan = parse_numeric_value(value);
        } catch (const std::exception &) {
            return emulator::Result::error(emulator::ErrorCode::ConfigError,
                "{UKNCKeyboard|" + std::string(QT_TRANSLATE_NOOP("UKNCKeyboard", "Invalid value in the map file")) + "} " + line);
        }

        KeyEntry e;
        e.host = host;
        e.scan = scan & 0177;
        e.shift = shift;
        m_keys.push_back(e);
    }

    m_ready = false;
    i_ready.change(0);
    i_pressed.change(0);
    update_irq();

    return emulator::Result::ok();
}

void UKNCKeyboard::reset(const bool cold)
{
    Keyboard::reset(cold);
    {
        // GUI press_key() updates НР under the same lock.
        compat_lock_guard lock(m_queue_mutex);
        m_queue.clear();
        m_queued = false;
        m_shift_host = m_shift_machine = false;
        m_forced = 0;
    }
    m_codes = 0;
    m_last = 0;
    m_ready = false;
    m_irq.clear();
    i_ready.change(0);
    i_pressed.change(0);
    update_irq();
}

const UKNCKeyboard::KeyEntry * UKNCKeyboard::entry_of(unsigned int host) const
{
    for (size_t i = 0; i < m_keys.size(); i++)
        if (m_keys[i].host == host) return &m_keys[i];
    return nullptr;
}

// Handle a machine press or release with НР.
// Remember and forward НР itself. For a marked symbol
// force the required НР state, restoring the host
// level when the last marked symbol is released.
void UKNCKeyboard::press_key(unsigned int scan, ShiftMode shift, bool press)
{
    // The GUI delivers keys while the emulation thread clears these fields
    // on reset. Without locking, НР could stick until the next press.
    compat_lock_guard lock(m_queue_mutex);

    if (scan == SCAN_SHIFT) {
        m_shift_host = press;
        // While a marked symbol is down its НР state takes precedence over host Shift.
        if (m_forced == 0 && m_shift_machine != press) {
            m_shift_machine = press;
            enqueue_locked(scan, press);
        }
        return;
    }

    if (shift == SHIFT_ANY) {
        enqueue_locked(scan, press);
        return;
    }

    if (press) {
        const bool want = (shift == SHIFT_ON);
        if (m_shift_machine != want) {
            m_shift_machine = want;
            enqueue_locked(SCAN_SHIFT, want);
        }
        m_forced++;
        enqueue_locked(scan, true);
    } else {
        enqueue_locked(scan, false);
        if (m_forced > 0) m_forced--;
        if (m_forced == 0 && m_shift_machine != m_shift_host) {
            m_shift_machine = m_shift_host;
            enqueue_locked(SCAN_SHIFT, m_shift_host);
        }
    }
}

// Any thread may enqueue a key here.
void UKNCKeyboard::enqueue(unsigned int scan, bool press)
{
    compat_lock_guard lock(m_queue_mutex);
    enqueue_locked(scan, press);
}

void UKNCKeyboard::enqueue_locked(unsigned int scan, bool press)
{
    // Release sets bit 7 and retains only the low four bits
    // of the number. ROM uses BIC #177760 at 104614 to search
    // the repeat buffer for ordinary keys. It expects 205 for НР
    // (105), 206 for УПР and ГРАФ (46, 66) and 207 for ФИКС
    // (107). Full numbers released letters but left НР stuck.
    const unsigned int code = press? (scan & 0177) : (KEY_RELEASED | (scan & 017));

    if (m_queue.size() >= QUEUE_LIMIT) {
        m_dropped++;
        return;
    }
    m_queue.push_back(code);
    m_queued = true;
}

// On the emulation thread deliver only after the previous
// code has been read. A port strobe can precede register
// data delivery, so replacing the code in the strobe
// handler could return the next code too early.
void UKNCKeyboard::clock(MAYBE_UNUSED unsigned int counter)
{
    if (!m_queued || m_ready) return;

    unsigned int code;
    {
        compat_lock_guard lock(m_queue_mutex);
        if (m_queue.empty()) {
            m_queued = false;
            return;
        }
        code = m_queue.front();
        m_queue.pop_front();
        m_queued = !m_queue.empty();
    }
    send(code);
}

void UKNCKeyboard::send(unsigned int code)
{
    const bool press = (code & KEY_RELEASED) == 0;
    m_last = code;
    m_codes++;

    // Force the code into the register as controller
    // output, bypassing software write handling.
    m_port->set_value_word(0, code, true);

    // Hold ready until software reads the code register.
    m_ready = true;
    i_ready.change(1);
    i_pressed.change(press? 1 : 0);
    update_irq();
}

// Machine map entries pair an МС7007 key name with its number.
// No shift annotations apply here. Modifier keys have their
// own codes and ROM translates all keys into characters.
// The base class has stripped comments and empty lines.
emulator::Result UKNCKeyboard::parse_key_table(const std::vector<std::string> &body, const std::string &file)
{
    for (size_t i = 0; i < body.size(); i++)
    {
        const size_t colon = body[i].find(':');
        if (colon == std::string::npos)
            return emulator::Result::error(emulator::ErrorCode::ConfigError,
                "{UKNCKeyboard|" + std::string(QT_TRANSLATE_NOOP("UKNCKeyboard", "Key table entry is incorrect")) + "} " + body[i] + " (" + file + ")");

        IdEntry e;
        e.id = str_trim(body[i].substr(0, colon));
        try {
            e.scan = parse_numeric_value(str_trim(body[i].substr(colon + 1))) & 0177;
        } catch (const std::exception &) {
            return emulator::Result::error(emulator::ErrorCode::ConfigError,
                "{UKNCKeyboard|" + std::string(QT_TRANSLATE_NOOP("UKNCKeyboard", "Invalid value in the key table")) + "} " + body[i] + " (" + file + ")");
        }

        // Both НР keys share a number. A modifier name declared in
        // the header appears again with its number. register_key_id()
        // retains the existing role without duplicating the name.
        m_ids.push_back(e);
        register_key_id(e.id);
    }
    return emulator::Result::ok();
}

// An on-screen key already names a machine
// key. Send its number unchanged on press
// and bit 7 with its low nibble on release.
void UKNCKeyboard::send_key_id(const std::string &id, bool press)
{
    for (size_t i = 0; i < m_ids.size(); i++)
        if (m_ids[i].id == id) {
            press_key(m_ids[i].scan, SHIFT_ANY, press);
            return;
        }
}

// Use the first МС7007 name matching the host key number. Both НР
// keys share 105 and resolve to key_shift_1. Ignore shift annotations
// here since temporary НР for symbols bypasses group checks.
std::string UKNCKeyboard::host_key_id(unsigned int code) const
{
    const KeyEntry * e = entry_of(code);
    if (e == nullptr) return std::string();
    for (size_t i = 0; i < m_ids.size(); i++)
        if (m_ids[i].scan == e->scan) return m_ids[i].id;
    return std::string();
}

void UKNCKeyboard::update_irq()
{
    // Bit 6 of 177700 enables keyboard interrupts when
    // set. The equivalent БК bit has opposite polarity.
    const bool enabled = (i_irq_enable.value & 1) != 0;

    m_irq.offer(VirqLine::chain((m_ready && enabled) ? m_vector : 0, i_virq_in, i_vector_in));
}

void UKNCKeyboard::interface_callback(unsigned int callback_id, MAYBE_UNUSED unsigned int new_value, MAYBE_UNUSED unsigned int old_value)
{
    if (callback_id == CALLBACK_READ) {
        // Reading the code clears ready.
        m_ready = false;
        i_ready.change(0);
    }
    update_irq();
}

void UKNCKeyboard::key_down(unsigned int key)
{
    const KeyEntry * e = entry_of(key);
    if (e != nullptr) press_key(e->scan, e->shift, true);
}

void UKNCKeyboard::key_up(unsigned int key)
{
    const KeyEntry * e = entry_of(key);
    if (e != nullptr) press_key(e->scan, e->shift, false);
}

void UKNCKeyboard::save_state(StateWriter &w)
{
    Keyboard::save_state(w);
    w.b("ready", m_ready);
    w.n("codes", m_codes);
    w.u("last", m_last);
    w.b("shift_machine", m_shift_machine);
    w.u("offered", m_irq.offered());
    //The queue holds what the host has typed and the machine has not taken.
    //The host is typing nothing when a snapshot is opened, and m_shift_host
    //follows the host keyboard the same way
}

emulator::Result UKNCKeyboard::load_state(const StateReader &r)
{
    emulator::Result res = Keyboard::load_state(r);
    if (!res) return res;
    r.b("ready", m_ready);
    r.u("codes", m_codes);
    r.u("last", m_last);
    r.b("shift_machine", m_shift_machine);
    uint32_t offered = 0;
    if (r.u("offered", offered)) m_irq.set_offered(offered);
    {
        compat_lock_guard lock(m_queue_mutex);
        m_queue.clear();
        m_queued = false;
    }
    m_shift_host = false;
    m_forced = 0;
    return emulator::Result::ok();
}

std::vector<DeviceFieldInfo> UKNCKeyboard::get_device_fields()
{
    std::vector<DeviceFieldInfo> r = Keyboard::get_device_fields();
    r.push_back({"codes", "Сколько кодов отдано машине с пуска",       false});
    r.push_back({"last",  "Последний отданный код, разряд 7 - отпускание", false});
    r.push_back({"keys",  "Сколько клавиш в раскладке хоста",          false});
    r.push_back({"ids",   "Сколько клавиш у самой машины (рисунок)",   false});
    r.push_back({"queued",  "Сколько кодов ждут, пока машина прочтёт предыдущий", false});
    r.push_back({"dropped", "Сколько кодов не влезло в очередь",          false});
    return r;
}

bool UKNCKeyboard::get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out)
{
    out.numeric = true;
    out.width = 8;
    if (field == "codes") { out.values.push_back(m_codes); return true; }
    if (field == "last")  { out.values.push_back(m_last);  return true; }
    if (field == "keys")  { out.values.push_back((unsigned int)m_keys.size()); return true; }
    if (field == "ids")   { out.values.push_back((unsigned int)m_ids.size());  return true; }
    if (field == "dropped") { out.values.push_back(m_dropped); return true; }
    if (field == "queued") {
        compat_lock_guard lock(m_queue_mutex);
        out.values.push_back((unsigned int)m_queue.size());
        return true;
    }
    out.numeric = false;
    out.width = 0;
    return Keyboard::get_field(field, from, to, out);
}

ComputerDevice * create_uknc_keyboard(InterfaceManager *im, EmulatorConfigDevice *cd)
{
    return new UKNCKeyboard(im, cd);
}
