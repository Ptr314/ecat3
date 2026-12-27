// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2025 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: Tape recorder device

#include "emulator/utils.h"
#include "emulator/devices/cpu/cpu_utils.h"
#include "tape.h"
#include "platform/checked_file.h"
#include "tape_bk.h"
#include "dsk_tools/core.h"
// Some dsk_tools helpers require the full path to the internal header.
// MSVC searches the include chain for quoted includes, so "utils.h"
// in dsk_tools.h can resolve to emulator/utils.h.
#include "libs/dsk_tools/src/utils.h"

// Transport control bits for the byte-oriented drive. Checked against
// the machine configuration in the b2m emulator and the Юниор ROM.
// The ROM starts a read with $10 (FC48) and a write with $18 (FC43).
// It pulses $80 (FC37) to end either operation.
#define CTL_REC      0x08
#define CTL_PLAY     0x10
#define CTL_BACK     0x20
#define CTL_FORWARD  0x40
#define CTL_STOP     0x80

// Bytes arrive back to back, eight bit intervals each. Two missing
// bytes are enough to indicate a gap between records.
#define SILENCE_BITS 16

#define CB_CONTROL  10
#define CB_DATA_IN  11

TapeRecorder::TapeRecorder(InterfaceManager *im, EmulatorConfigDevice *cd)
    : ComputerDevice(im, cd)
    , baud_rate(0)
    , tape_mode(TAPE_STOPPED)
    , data_size(0)
    , data_position(0)
    , bit_shift(7)
    , ticks_counter(0)
    , ticks_per_bit(1)
    , total_seconds(0)
    , i_input(this, im, 1, "input", MODE_R, 1)
    , i_output(this, im, 1, "output", MODE_W)
    , i_speaker(this, im, 1, "speaker", MODE_W)
    , i_motor(this, im, 1, "motor", MODE_R, 2)
    , i_control(this, im, 8, "control", MODE_R, CB_CONTROL)
    , i_data_out(this, im, 8, "data_out", MODE_W)
    , i_data_in(this, im, 8, "data_in", MODE_R, CB_DATA_IN)
    , i_ready(this, im, 1, "ready", MODE_W)
{
    m_clocked = true;   //clock() is overridden here
    device_class = "tape";

    //No lookup of the CPU here: a constructor must not reach for another device.
    //The clock arrives as m_system_clock from ComputerDevice::load_config()

    speaker_config = new EmulatorConfigDevice(name + "-speaker", "speaker");
    speaker_config->add_parameter("~input", "", name + ".speaker", "", "");

    speaker = new Speaker(im, speaker_config);
}

TapeRecorder::~TapeRecorder()
{
    delete speaker;
    delete speaker_config;
}

emulator::Result TapeRecorder::load_config(SystemData *sd)
{
    emulator::Result res = ComputerDevice::load_config(sd);
    if (!res) return res;

    baud_rate = read_confg_value(cd, "baudrate", false, (unsigned int)1200);

    const std::string enc_str = str_tolower(cd->get_parameter("encoding", false).value);
    if (enc_str.empty() || enc_str == "msx")
        m_tape_enc = TapeEnc::MSX;
    else if (enc_str == "rk86")
        m_tape_enc = TapeEnc::RK86;
    else if (enc_str == "uknc")
        m_tape_enc = TapeEnc::UKNC;
    else if (enc_str == "bk")
        m_tape_enc = TapeEnc::BK;
    else if (enc_str == "unior")
        m_tape_enc = TapeEnc::UNIOR;
    else if (enc_str == "ibmpc")
        m_tape_enc = TapeEnc::IBMPC;
    else if (enc_str == "apple")
        m_tape_enc = TapeEnc::APPLE;
    else if (enc_str == "oric")
        m_tape_enc = TapeEnc::ORIC;
    else
        return emulator::Result::error(emulator::ErrorCode::ConfigError, "{TapeRecorder|" + std::string(QT_TRANSLATE_NOOP("TapeRecorder", "Incorrect encoding")) + "} " + enc_str);

    // The loaded file can override the configured medium. Арго uses
    // the same recorder for its own tapes and Spectrum tapes.
    medium = (m_tape_enc == TapeEnc::UNIOR)?TapeMedium::Bytes:TapeMedium::Levels;

    files = cd->get_parameter("files", false).value;

    if (files.empty()) files = sd->allowed_files;

    // Winding speed as a multiple of playback speed, as on a real deck.
    m_fast_speed = read_confg_value(cd, "fast_speed", false, (unsigned int)15);
    if (m_fast_speed < 1) m_fast_speed = 1;

    // A blank cassette defaults to 30 minutes, one side of a C-60.
    m_blank_seconds = read_confg_value(cd, "blank_length", false, (unsigned int)1800);
    m_blank_units = (uint64_t)m_blank_seconds * baud_rate;

    if (medium == TapeMedium::Bytes)
    {
        ticks_per_bit = (baud_rate > 0)?(m_system_clock / baud_rate):1;
        if (ticks_per_bit < 1) ticks_per_bit = 1;
        m_carrier = false;
        i_ready.change(1);          // No carrier, DSR inactive
    }

    res = speaker->load_config(sd);
    if (!res) return res;

    speaker->reset(true);

    const std::string image = cd->get_parameter("image", false).value;
    if (!image.empty())
    {
        const std::string file = find_file_location(sd, image);
        if (file.empty())
            return emulator::Result::error(emulator::ErrorCode::FileError,
                "{TapeRecorder|" + std::string(QT_TRANSLATE_NOOP("TapeRecorder", "Tape image file not found")) + "} " + image);
        // Look up the extension in [TapeFiles]. If it is missing, fall back
        // to the machine's byte-oriented drive format. Its image is self-describing.
        const std::string fmt = format_for_extension(dsk_tools::get_file_ext(image));
        res = fmt.empty()?bytes_load_file(file):load_file(file, fmt);
        if (!res) return res;
    }

    return emulator::Result::ok();
}

void TapeRecorder::interface_callback(unsigned callback_id, unsigned new_value, MAYBE_UNUSED unsigned old_value)
{
    if (callback_id == CB_CONTROL)
    {
        const unsigned int v = new_value & 0xFF;
        // Stop takes priority. The ROM pulses $80 to stop the transport.
        if (v & CTL_STOP)           set_transport(T_STOP);
        else if (v & CTL_REC)       set_transport((v & CTL_PLAY)?T_RECORD:T_STOP);
        else if (v & CTL_PLAY)      set_transport(T_PLAY);
        else if (v & CTL_BACK)      set_transport(T_BACK);
        else if (v & CTL_FORWARD)   set_transport(T_FORWARD);
        else                        set_transport(T_STOP);
        return;
    }

    if (callback_id == CB_DATA_IN)
    {
        // As on the real drive, bytes from the ВВ51 transmitter reach the tape
        // only while the transport is recording.
        if (m_transport == T_RECORD)
        {
            // Place the record where the first byte reaches the head. The
            // TCP/M driver starts the transport and waits almost three seconds
            // on a timer before sending data. That delay sets the spacing
            // between the marker and the block on a real tape.
            if (m_write_buf.empty()) m_write_start = m_pos;
            m_write_last = m_pos;
            m_write_buf.push_back((uint8_t)(new_value & 0xFF));
            // Send the same byte to the speaker so recording is audible too.
            m_write_byte = (uint8_t)(new_value & 0xFF);
            m_write_bits = 8;
        }
        return;
    }

    if (callback_id == 1) {
        // Input changed
        // The Spectrum ROM writes a waveform by toggling bit 3 of port $FE
        // in SA-BYTES. Only the recording mode matters here, whether selected
        // by the window button or through the remote control connector.
        if (medium == TapeMedium::Pulses) {
            if (m_transport != T_RECORD) return;
            // Both edges count because each interval is a half-period.
            if (((old_value ^ new_value) & 1) == 0) return;
            if (has_last_edge)
                zx_write_edge((unsigned int)(cycle_counter - last_edge_cycles));
            last_edge_cycles = cycle_counter;
            has_last_edge = true;
            // Monitor the signal through the speaker while recording.
            sound_level((unsigned int)(new_value & 1));
            return;
        }
        if (is_recording) {
            // Monitor the signal through the speaker while recording.
            tape_sound((unsigned int)(new_value & 1));
            if (m_tape_enc == TapeEnc::BK) {
                // The БК decoder measures whole periods between rising edges,
                // the same reference point the monitor uses
                if ((old_value & 1) == 0 && (new_value & 1) != 0) {
                    if (has_last_edge)
                        bk_decoder.add_period((uint32_t)(cycle_counter - last_edge_cycles));
                    last_edge_cycles = cycle_counter;
                    has_last_edge = true;
                }
                return;
            }
            if (m_tape_enc == TapeEnc::ORIC) {
                // PB7 of the VIA: a bit is the period between its rising edges
                if ((old_value & 1) == 0 && (new_value & 1) != 0) {
                    if (has_last_edge) {
                        const uint64_t period = cycle_counter - last_edge_cycles;
                        oric_decoder.add_period(period > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)period);
                    }
                    last_edge_cycles = cycle_counter;
                    has_last_edge = true;
                }
                return;
            }
            if (m_tape_enc == TapeEnc::APPLE) {
                // Every toggle of $C020 closes a half period
                if (((old_value ^ new_value) & 1) == 0) return;
                if (has_last_edge) {
                    const uint64_t half = cycle_counter - last_edge_cycles;
                    apple_decoder.add_half(half > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)half);
                }
                last_edge_cycles = cycle_counter;
                has_last_edge = true;
                return;
            }
            if (m_tape_enc == TapeEnc::IBMPC) {
                // The square wave of the timer: every edge closes a half period.
                // A pause longer than 32 bits can count is still a pause
                if (((old_value ^ new_value) & 1) == 0) return;
                if (has_last_edge) {
                    const uint64_t half = cycle_counter - last_edge_cycles;
                    ibmpc_decoder.add_half(half > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)half);
                }
                last_edge_cycles = cycle_counter;
                has_last_edge = true;
                return;
            }
            if (m_tape_enc == TapeEnc::UKNC) {
                // The УК-НЦ reader times the interval between any two edges,
                // so the decoder gets every one of them
                if (((old_value ^ new_value) & 1) == 0) return;
                if (has_last_edge)
                    uknc_decoder.add_half((uint32_t)(cycle_counter - last_edge_cycles));
                last_edge_cycles = cycle_counter;
                has_last_edge = true;
                return;
            }
            if (m_tape_enc == TapeEnc::RK86) {
                // Both edges carry information here: a bit cell is two half
                // periods and the level of every one of them is a half of the
                // answer, so what the decoder gets is the level that just
                // ended and how long it was held
                if (((old_value ^ new_value) & 1) == 0) return;
                if (has_last_edge)
                    rk86_decoder.add_run((uint8_t)(old_value & 1),
                                         (uint32_t)(cycle_counter - last_edge_cycles));
                last_edge_cycles = cycle_counter;
                last_level = (uint8_t)(new_value & 1);
                has_last_edge = true;
                return;
            }
            if ((old_value & 1) != 0 && (new_value & 1) == 0) {
                if (has_last_edge) {
                    const uint64_t delta_cycles = cycle_counter - last_edge_cycles;
                    // const unsigned delta_us = static_cast<unsigned int>(delta_cycles * 1000000 / m_system_clock);
                    write_edge(delta_cycles);
                }
                last_edge_cycles = cycle_counter;
                has_last_edge = true;
            }
        }
    } else {
        // Motor changed
        // std::cout << "TapeRecorder: motor = " << (new_value & 1) << std::endl;
        // The motor line must move the tape even with the window closed,
        // including during scripts. Ириша asserts DTR and Юниор controls
        // the transport through the remote control connector.
        if ((new_value & 1)==1 && (old_value & 1)==0) {
            motor_on = true;
            if (!is_recording && data_size>0) set_tape_mode(TAPE_READ);
        }
        if ((new_value & 1)==0 && (old_value & 1)==1) {
            motor_on = false;
            if (tape_mode == TAPE_READ) set_tape_mode(TAPE_STOPPED);
        }
    }
}

void TapeRecorder::start_ibmpc_decoder()
{
    // A half period of a bit 1 is 474 us, of a bit 0 237 us; the BIOS stops
    // the timer between two records
    ibmpc_decoder.reset((uint32_t)((uint64_t)m_system_clock * 355 / 1000000),
                        (uint32_t)((uint64_t)m_system_clock * 5 / 1000));
}

void TapeRecorder::write_edge(uint64_t counter)
{
    if (writer_state == TapeWriterState::Measuring) {
        measured_time = (measured_time * measured_counter + counter) / (measured_counter + 1);
        if (++measured_counter > 100) {
            writer_state = TapeWriterState::Preamble;
            measured_time_x2 = measured_time * 2;
            max_delta = measured_time / 8;
        }
        return;
    }
    const uint64_t diff_to_short = (counter > measured_time) ? (counter - measured_time) : (measured_time - counter);
    const uint64_t diff_to_long = (counter > measured_time_x2) ? (counter - measured_time_x2) : (measured_time_x2 - counter);
    bool is_short = diff_to_short < max_delta;
    bool is_long = diff_to_long < max_delta*2;
    if (writer_state == TapeWriterState::Preamble || writer_state == TapeWriterState::Stops) {
        if (is_long) {
            // Start bit detected
            writer_state = TapeWriterState::Data;
            byte_counter = 0;
            short_counter = 0;
            current_byte = 0;
        }
        return;
    }
    if (writer_state == TapeWriterState::Data) {
        if (is_short) {
            if (short_counter != 0) {
                // 1 detected
                short_counter = 0;
                store_bit(1);
            } else
                short_counter++;
        } else
        if (is_long) {
            // 0 detected
            short_counter = 0;
            store_bit(0);
        }
    }
}

void TapeRecorder::store_bit(const unsigned bit)
{
    current_byte = current_byte | ((bit & 1) << byte_counter);
    if (byte_counter++ > 6) {
        writer_state = TapeWriterState::Stops;
        if (recorded_bytes.size() == recorded_bytes.capacity())
            recorded_bytes.reserve(recorded_bytes.capacity() + 1024);
        recorded_bytes.push_back(current_byte);
    }
}

void TapeRecorder::set_recording(bool recording)
{
    // The Spectrum decoder reconstructs blocks from the same pulse
    // durations used for playback.
    if (medium == TapeMedium::Pulses)
    {
        is_recording = recording;
        has_last_edge = false;
        // On leaving record mode, set_transport() finishes the pending block.
        // Clearing the decoder first would lose the last block only when
        // stopping with the button. The arrow control bypasses this path.
        set_transport(recording?T_RECORD:T_STOP);
        m_zx_dec.clear();
        notify_state();
        return;
    }
    if (medium == TapeMedium::Bytes) { set_transport(recording?T_RECORD:T_STOP); return; }
    if (!recording && is_recording && m_tape_enc == TapeEnc::RK86 && has_last_edge) {
        // The level the line was left at is the second half of the last bit
        // cell and carries its value, but no edge closes it: the machine stops
        // writing and the line stays where the last half period put it. The
        // run has to be closed here, or the last byte of the record - the low
        // half of the checksum - is one bit short and gets dropped.
        rk86_decoder.add_run(last_level, (uint32_t)(cycle_counter - last_edge_cycles));
        has_last_edge = false;
    }
    if (!recording && is_recording && m_tape_enc == TapeEnc::IBMPC)
        ibmpc_decoder.finish();
    if (!recording && is_recording && m_tape_enc == TapeEnc::APPLE)
        apple_decoder.finish();
    if (!recording && is_recording) tape_sound(0);
    is_recording = recording;
    if (is_recording && m_tape_enc == TapeEnc::IBMPC) {
        has_last_edge = false;
        start_ibmpc_decoder();
        recorded_bytes.clear();
    }
    if (is_recording && m_tape_enc == TapeEnc::APPLE) {
        has_last_edge = false;
        apple_decoder.reset(m_system_clock);
        recorded_bytes.clear();
    }
    if (is_recording && m_tape_enc == TapeEnc::ORIC) {
        has_last_edge = false;
        oric_decoder.reset(m_system_clock);
        recorded_bytes.clear();
    }
    if (is_recording && m_tape_enc == TapeEnc::BK) {
        has_last_edge = false;
        bk_decoder.reset();
        recorded_bytes.clear();
    }
    if (is_recording && m_tape_enc == TapeEnc::UKNC) {
        has_last_edge = false;
        uknc_decoder.reset();
        recorded_bytes.clear();
    }
    if (is_recording && m_tape_enc == TapeEnc::RK86) {
        has_last_edge = false;
        rk86_decoder.reset();
        recorded_bytes.clear();
    }
    if (is_recording && m_tape_enc == TapeEnc::MSX) {
        has_last_edge = false;
        writer_state = TapeWriterState::Measuring;
        measured_counter = 0;
        measured_time = 0;
        recorded_bytes.clear();
        recorded_bytes.reserve(1024);
    }
    notify_state();
}

unsigned TapeRecorder::get_record_size()
{
    // Export the whole byte-oriented cassette only if the guest has
    // written to it since the last export.
    if (medium == TapeMedium::Bytes)
    {
        if (!m_dirty) return 0;
        // Match the exact file size produced by build_bt(). There is no
        // file header. Each record adds three 32-bit words and needs a
        // four-byte preamble if the data do not already include one.
        size_t total = 0;
        for (size_t i = 0; i < m_records.size(); i++)
        {
            const std::vector<uint8_t> &d = m_records[i].data;
            const bool has_preamble = d.size() >= 4
                && memcmp(d.data(), bt_tape::PREAMBLE, 4) == 0;
            total += 12 + (has_preamble?0u:4u) + d.size();
        }
        return (unsigned)total;
    }
    if (medium == TapeMedium::Pulses)
    {
        if (!m_dirty) return 0;
        size_t total = 0;
        for (size_t i = 0; i < m_records.size(); i++) total += 2 + m_records[i].data.size();
        return (unsigned)total;
    }
    if (m_tape_enc == TapeEnc::BK) return bk_decoder.file()->size();
    if (m_tape_enc == TapeEnc::UKNC) return uknc_decoder.file()->size();
    if (m_tape_enc == TapeEnc::IBMPC) return ibmpc_decoder.file()->size();
    if (m_tape_enc == TapeEnc::APPLE) return apple_decoder.file()->size();
    if (m_tape_enc == TapeEnc::ORIC) return oric_decoder.file()->size();
    if (m_tape_enc == TapeEnc::RK86) {
        const size_t size = rk86_decoder.file()->size();
        const size_t skip = (size != 0 && !record_keeps_sync())? 1 : 0;
        return (unsigned)(size - skip);
    }
    return recorded_bytes.size();
}

// The first extension of a file mask like "Mikrosha (*.rkm)", with the dot.
// A compound one is kept whole: "*.uknc.tap" gives ".uknc.tap", so that a
// recording is offered under the name the machine's own tapes carry. Empty
// when the mask names none.
static std::string first_file_extension(const std::string &mask)
{
    const size_t p = mask.find("*.");
    if (p == std::string::npos) return "";
    std::string ext = ".";
    for (size_t i = p + 2; i < mask.size(); i++) {
        const char c = mask[i];
        if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'))
            ext += c;
        else if (c == '.' && ext.back() != '.')
            ext += c;
        else
            break;
    }
    if (!ext.empty() && ext.back() == '.') ext.pop_back();
    return (ext.size() > 1)? ext : std::string("");
}

// The [TapeFiles] entry describing how a file of that extension is put on the
// tape. A machine specific entry wins over the generic one, the same way the
// tape recorder window resolves it.
std::string TapeRecorder::format_for_extension(const std::string &ext)
{
    if (sd == nullptr || !sd->read_setup) return "";
    if (ext.empty()) return (m_tape_enc == TapeEnc::BK)?bk_tape::NAMED_FORMAT:"";
    std::string fmt = sd->read_setup("TapeFiles", sd->system_type + "." + ext, "");
    if (fmt.empty()) fmt = sd->read_setup("TapeFiles", ext, "");
    //An ini written before the Apple ][ tape was there does not know its
    //files: the encoding of the machine names them itself
    if (fmt.empty() && m_tape_enc == TapeEnc::APPLE)
        fmt = (str_tolower(ext) == "ptp") ? "apple:20000;data"
            : (str_tolower(ext) == "wav") ? "apple-wav:20000;data" : "apple-raw:20000;data";
    if (fmt.empty() && m_tape_enc == TapeEnc::ORIC)
        fmt = (str_tolower(ext) == "wav") ? "oric-wav:20000;data" : "oric:19231;data";
    // A WAV holds the cassette signal. Handle it before the full-name
    // fallback for БК files, even with an old ini that lacks this entry.
    if (fmt.empty() && m_tape_enc == TapeEnc::BK && str_tolower(ext) == "wav") fmt = bk_tape::WAV_FORMAT;
    // БК tapes have no file types, so any extension can be part of the
    // name. Let load_file() check the header for unlisted extensions.
    if (fmt.empty() && m_tape_enc == TapeEnc::BK) fmt = bk_tape::NAMED_FORMAT;
    return fmt;
}

// Whether a recorded file keeps the synchronisation byte. The formats of one
// and the same signal disagree about it: everything the [TapeFiles] entry
// lists in front of "data" is added on playback and therefore does not belong
// in the file, so a .rk drops the $E6 and a .rko, whose entry adds none, keeps
// it. Getting this wrong gives a file the machine that wrote it cannot read.
bool TapeRecorder::record_keeps_sync()
{
    const std::string ext = first_file_extension(files);
    if (ext.empty()) return false;
    const std::string fmt = format_for_extension(ext.substr(1));
    if (fmt.empty()) return false;

    std::vector<std::string> parts = split_string(fmt, ';', true);
    for (size_t i = 1; i < parts.size(); i++) {
        if (parts[i] == "data") break;
        std::vector<std::string> bytes = split_string(parts[i], ':', true);
        //The description comes from the ini file, where the bytes of a header
        //carry a prefix of their own
        if (!bytes.empty() && parse_numeric_value(bytes[0], 10) == rk86_tape::SYNC)
            return false;
    }
    return true;
}

// The name and, more importantly, the extension the recorded data has to be
// saved under to be readable back. Empty when there is nothing to suggest.
std::string TapeRecorder::get_record_name()
{
    if (medium == TapeMedium::Bytes) return loaded_name.empty()?std::string("tape.bt"):loaded_name;
    if (medium == TapeMedium::Pulses)
    {
        // Always suggest .tap for a recording, even if the original tape
        // was a .tzx. Keeping the old extension would produce a .tzx file
        // without the required signature.
        if (loaded_name.empty()) return "tape.tap";
        const size_t dot = loaded_name.rfind('.');
        return (dot == std::string::npos)?(loaded_name + ".tap")
                                         :(loaded_name.substr(0, dot) + ".tap");
    }
    if (m_tape_enc == TapeEnc::BK) return bk_decoder.name();
    if (m_tape_enc == TapeEnc::RK86 || m_tape_enc == TapeEnc::UKNC || m_tape_enc == TapeEnc::IBMPC
        || m_tape_enc == TapeEnc::APPLE || m_tape_enc == TapeEnc::ORIC) {
        // A Радио-86РК tape carries no name, only the addresses, but the
        // extension still decides how the file goes back on the tape, and the
        // one the machine loads from is the one it has just written
        const std::string ext = first_file_extension(files);
        if (ext.empty()) return "";
        // An УК-НЦ file carries the name the program gave it
        std::string name;
        if (m_tape_enc == TapeEnc::UKNC) name = uknc_tape::file_name(*uknc_decoder.file());
        return (name.empty()? std::string("tape") : name) + ext;
    }
    return "";
}

std::vector<uint8_t> * TapeRecorder::get_record_data()
{
    if (medium != TapeMedium::Levels) return &m_write_buf;
    if (m_tape_enc == TapeEnc::BK) {
        recorded_bytes = *bk_decoder.file();
        return &recorded_bytes;
    }
    if (m_tape_enc == TapeEnc::UKNC) {
        recorded_bytes = *uknc_decoder.file();
        return &recorded_bytes;
    }
    if (m_tape_enc == TapeEnc::IBMPC) {
        recorded_bytes = *ibmpc_decoder.file();
        return &recorded_bytes;
    }
    if (m_tape_enc == TapeEnc::APPLE) {
        recorded_bytes = *apple_decoder.file();
        return &recorded_bytes;
    }
    if (m_tape_enc == TapeEnc::ORIC) {
        recorded_bytes = *oric_decoder.file();
        return &recorded_bytes;
    }
    if (m_tape_enc == TapeEnc::RK86) {
        const std::vector<uint8_t> * f = rk86_decoder.file();
        const size_t skip = (!f->empty() && !record_keeps_sync())? 1 : 0;
        recorded_bytes.assign(f->begin() + skip, f->end());
        return &recorded_bytes;
    }
    return &recorded_bytes;
}

// Route all tape mode changes through here to notify the window,
// whether they come from a button, a script or the machine itself.
void TapeRecorder::set_tape_mode(unsigned int new_mode)
{
    if (tape_mode == new_mode) return;
    tape_mode = new_mode;
    notify_state();
}

void TapeRecorder::notify_state()
{
    if (on_mode_changed) on_mode_changed(tape_mode);
}

void TapeRecorder::play()
{
    if (medium != TapeMedium::Levels) { if (!m_records.empty()) set_transport(T_PLAY); return; }
    if (data_size > 0) set_tape_mode(TAPE_READ);
}

void TapeRecorder::stop()
{
    if (medium != TapeMedium::Levels) { set_transport(T_STOP); return; }
    set_tape_mode(TAPE_STOPPED);
}

void TapeRecorder::rewind()
{
    if (medium != TapeMedium::Levels)
    {
        // Rewinding to the start stops the transport. A real deck has
        // separate buttons for rewind and playback.
        set_transport(T_STOP);
        m_pos = 0;
        m_ticks = 0;
        if (medium == TapeMedium::Pulses) zx_locate(0); else locate(0);
        notify_state();
        return;
    }
    data_position = 0;
    bit_shift = 7;
    ticks_counter = 0;
    // The head moved without a mode change. Refresh the window counter.
    notify_state();
}

// The other winding button moves the head past the last record so
// the machine can append data after everything already on the tape.
void TapeRecorder::wind_to_end()
{
    if (medium != TapeMedium::Levels)
    {
        set_transport(T_STOP);
        m_pos = m_total_units;
        m_ticks = 0;
        if (medium == TapeMedium::Pulses) zx_locate(m_pos); else locate(m_pos);
        notify_state();
        return;
    }
    set_tape_mode(TAPE_STOPPED);
    data_position = data_size;
    bit_shift = 7;
    ticks_counter = 0;
    notify_state();
}

void TapeRecorder::mute(bool muted)
{
    speaker->set_muted(muted);
}

void TapeRecorder::volume(unsigned int volume)
{
    speaker->set_volume(volume);

}

void TapeRecorder::set_baud_rate(unsigned int baud)
{
    baud_rate = baud;
    ticks_per_bit = m_system_clock / baud_rate;
}

void TapeRecorder::set_data(const std::vector<uint8_t> &new_data){
    data = new_data;
    //A new tape plays the usual way unless its format says otherwise
    m_exact_steps = false;
    set_tape_mode(TAPE_STOPPED);
    data_size = data.size();
    data_position = 0;
    bit_shift = 7;
    total_seconds = (data_size * 8) / baud_rate;
    ticks_counter = 0;
}

void TapeRecorder::encode_msx(const std::vector<uint8_t> &buffer, std::vector<uint8_t> &buffer_encoded)
{
    size_t buf_size = buffer.size();
    // 11 nibbles per byte: 1 start + 8 data + 2 stop
    buffer_encoded.reserve(buffer_encoded.size() + (buf_size * 11 + 1) / 2);

    std::vector<uint8_t> nibbles;
    nibbles.reserve(buf_size * 11);

    for (size_t i = 0; i < buf_size; i++) {
        uint8_t b = buffer[i];
        nibbles.push_back(0xC);  // Start bit: 0 -> 1100
        for (int j = 0; j < 8; j++) {
            int bit = (b >> j) & 1;
            nibbles.push_back(bit ? 0xA : 0xC);
        }
        nibbles.push_back(0xA);  // Stop bit 1: 1 -> 1010
        nibbles.push_back(0xA);  // Stop bit 2: 1 -> 1010
    }

    // Pack nibble pairs into bytes (MSB first)
    for (size_t i = 0; i < nibbles.size(); i += 2) {
        uint8_t hi = nibbles[i];
        uint8_t lo = (i + 1 < nibbles.size()) ? nibbles[i + 1] : 0xA;
        buffer_encoded.push_back((hi << 4) | lo);
    }
}

emulator::Result TapeRecorder::load_file(const std::string &file_name, const std::string &fmt)
{
    std::vector<std::string> parts = split_string(fmt, ';', true);
    if (parts.empty())
        return emulator::Result::error(emulator::ErrorCode::BadParameters,
            "{TapeRecorder|" + std::string(QT_TRANSLATE_NOOP("TapeRecorder", "Tape file format is not defined")) + "}");

    // Keep the cassette name in the device so the window shows the loaded
    // tape whether the user or a script inserted it.
    loaded_name = dsk_tools::get_filename(file_name);

    std::vector<std::string> first = split_string(parts[0], ':', true);
    if (first.size() < 2)
        return emulator::Result::error(emulator::ErrorCode::BadParameters,
            "{TapeRecorder|" + std::string(QT_TRANSLATE_NOOP("TapeRecorder", "Incorrect tape file format")) + "} " + fmt);

    std::string tape_format = first[0];

    // Self-describing containers have their own readers. The second field
    // can identify the format (tap or tzx for zx) in place of a baud rate.
    if (tape_format == "unior") return bytes_load_file(file_name);
    if (tape_format == "zx")    return zx_load_file(file_name, first[1] == "tzx");

    //The description comes from the ini file, where numbers are plain decimal
    //and the bytes of a header carry a prefix of their own
    int baud = parse_numeric_value(first[1], 10);

    std::vector<uint8_t> buffer;

    for (size_t i=1; i< parts.size(); i++ ) {
        if (parts[i] == "data") {
            long long fsize = dsk_tools::utf8_file_size(file_name);
            if (fsize > 0) {
                dsk_tools::UTF8_ifstream file(file_name, std::ios::binary);
                if (file.is_open()) {
                    size_t old_size = buffer.size();
                    buffer.resize(old_size + static_cast<size_t>(fsize));
                    file.read(reinterpret_cast<char*>(buffer.data() + old_size), fsize);
                    file.close();
                }
            }
        } else {
            std::vector<std::string> bytes = split_string(parts[i], ':', true);
            uint8_t b = parse_numeric_value(bytes[0], 10);
            unsigned int count = parse_numeric_value(bytes[1], 10);

            for (unsigned int j = 0; j < count; j++) {
                buffer.push_back(b);
            }
        }
    }

    unsigned int buf_size = buffer.size();

    std::vector<uint8_t> buffer_encoded;

    if (tape_format == "rk86") {
        buffer_encoded.reserve(buf_size*2);
        set_baud_rate(baud*2);
        for (unsigned int i=0; i < buf_size; i++) {
            PartsRecLE T;
            T.w = 0;
            uint8_t b = buffer[i];
            for (int j=0; j<8; j++)
                T.w += (b & (1 << j)) << j;
            T.w |= ~(T.w << 1) & 0xAAAA;
            buffer_encoded.push_back(T.b.H);
            buffer_encoded.push_back(T.b.L);
        }
        set_data(buffer_encoded);
    } else
    if (tape_format == "msx") {
        set_baud_rate(baud*4);
        buffer_encoded.resize(256 * 4, 0xAA);
        encode_msx(buffer, buffer_encoded);
        set_data(buffer_encoded);
    } else
    if (tape_format == "uknc") {
        // Every bit of the УК-НЦ signal is four short half periods long, so
        // the stream runs at four times the rate the format string names
        set_baud_rate(baud * 4);
        uknc_tape::encode(buffer, buffer_encoded);
        set_data(buffer_encoded);
    } else
    if (tape_format == "ibmpc") {
        // The rate is the steps of the signal, one step being the half period
        // of a bit 0: 4223 at the 1.25 MHz timer of the Поиск-1
        set_baud_rate(baud);
        if (!ibmpc_tape::is_recording(buffer)) {
            //Not a recording but the file itself: it gets the header the BIOS
            //menu looks for, named after the file. The BIOS compares the name
            //as typed, capitals included, so it is left as the file has it
            if (buffer.size() > 0xFFFF)
                return emulator::Result::error(emulator::ErrorCode::BadParameters,
                    "{TapeRecorder|" + std::string(QT_TRANSLATE_NOOP("TapeRecorder", "The file is too large for a cassette record")) + "} " + file_name);
            const std::string name = loaded_name.substr(0, loaded_name.find('.'));
            std::vector<uint8_t> cas;
            ibmpc_tape::wrap_file(name, buffer, cas);
            buffer.swap(cas);
        }
        ibmpc_tape::encode(buffer, buffer_encoded);
        set_data(buffer_encoded);
    } else
    if (tape_format == "oric") {
        // A .tap file: the bytes of the tape. The rate is the steps of 52 us
        set_baud_rate(baud);
        oric_tape::encode(buffer, buffer_encoded);
        set_data(buffer_encoded);
    } else
    if (tape_format == "apple-wav" || tape_format == "oric-wav" || tape_format == "bk-wav") {
        // A cassette as it was digitised: the levels come from the sound, on
        // a grid of as many steps a second as the rate says
        if (baud <= 0 || !wav_tape::wav_to_steps(buffer, buffer_encoded, (unsigned)baud))
            return emulator::Result::error(emulator::ErrorCode::BadParameters,
                "{TapeRecorder|" + std::string(QT_TRANSLATE_NOOP("TapeRecorder", "Incorrect tape file format")) + "} " + file_name);
        set_baud_rate(baud);
        set_data(buffer_encoded);
        //The step of the БК grid is shorter than an instruction of the
        //processor: a call may pass several of them
        m_exact_steps = tape_format == "bk-wav";
    } else
    if (tape_format == "apple" || tape_format == "apple-raw") {
        // A PTP file holds its records; a bare file is one record, the one
        // the Monitor reads with "start.endR". The rate is the steps of 50 us
        set_baud_rate(baud);
        if (tape_format == "apple" && !apple_tape::is_ptp(buffer))
            return emulator::Result::error(emulator::ErrorCode::BadParameters,
                "{TapeRecorder|" + std::string(QT_TRANSLATE_NOOP("TapeRecorder", "Incorrect tape file format")) + "} " + file_name);
        if (buffer.size() > 0xFFFF)
            return emulator::Result::error(emulator::ErrorCode::BadParameters,
                "{TapeRecorder|" + std::string(QT_TRANSLATE_NOOP("TapeRecorder", "The file is too large for a cassette record")) + "} " + file_name);
        apple_tape::encode(buffer, tape_format == "apple", buffer_encoded);
        set_data(buffer_encoded);
    } else
    if (tape_format == "bk" || tape_format == "bk-name" || tape_format == "bk-ascii") {
        // For the БК the rate is given directly in units, one unit being the
        // half period of a synchronisation pulse
        set_baud_rate(baud);
        // The extensions of the [TapeFiles] section are wrappers of the host
        // and stay off the tape. Any other one is a part of the name: a tape
        // name is a flat field of sixteen bytes with no extension of its own,
        // and a program that loads its parts asks for the field as a whole
        // (Десантник: "DESAN2.OVL", found by EMT 36). With nothing but the
        // header to go by, a file that is not a БК one is turned down here
        const bool whole_name = tape_format == "bk-name";
        if (whole_name && !bk_tape::is_file(buffer))
            return emulator::Result::error(emulator::ErrorCode::BadParameters,
                "{TapeRecorder|" + std::string(QT_TRANSLATE_NOOP("TapeRecorder", "Incorrect tape file format")) + "} " + file_name);
        // The name is typed on the БК in capitals, as its keyboard starts, and
        // the monitor and БЕЙСИК compare it byte for byte, so a file named in
        // small letters on the host could never be found
        std::string tape_name = whole_name? loaded_name : dsk_tools::get_file_basename(file_name);
        // A .cod is a program saved by CSAVE, and CLOAD looks for it under
        // its name with .COD (bk_tape::name_field)
        if (!whole_name && dsk_tools::get_file_ext(file_name) == ".cod"
            && str_tolower(dsk_tools::get_file_ext(tape_name)) != ".cod")
            tape_name += ".COD";
        for (size_t i = 0; i < tape_name.size(); i++)
            if (tape_name[i] >= 'a' && tape_name[i] <= 'z') tape_name[i] = (char)(tape_name[i] - 'a' + 'A');
        if (tape_format == "bk-ascii")
            // A БЕЙСИК program in text form goes to the tape as a series of
            // numbered files, not as a single one
            bk_tape::encode_ascii(buffer, tape_name, buffer_encoded);
        else
            bk_tape::encode(buffer, tape_name, buffer_encoded);
        set_data(buffer_encoded);
    } else {
        return emulator::Result::error(emulator::ErrorCode::ConfigError,
            "{TapeRecorder|" + std::string(QT_TRANSLATE_NOOP("TapeRecorder", "Unknown tape format!")) + "} " + tape_format);
    }

    notify_state();
    return emulator::Result::ok();
}

void TapeRecorder::clock(unsigned int counter)
{
    if (medium == TapeMedium::Bytes)  { bytes_clock(counter); return; }
    if (medium == TapeMedium::Pulses) { zx_clock(counter); return; }
    cycle_counter += counter;
    if (tape_mode != TAPE_STOPPED && m_exact_steps && m_system_clock > 0) {
        // A single instruction can span several tape steps. Emit every step
        // due and carry the remainder in cycles multiplied by the sample
        // rate to keep timing exact at any CPU frequency. At 100,000 steps
        // per second, call change() only on edges because it does not check
        // whether the level changed.
        uint64_t acc = (uint64_t)ticks_counter + (uint64_t)counter * baud_rate;
        while (acc >= m_system_clock && data_position < data_size) {
            acc -= m_system_clock;
            if (tape_mode == TAPE_READ) {
                const unsigned int v = (data[data_position] >> bit_shift) & 1;
                if (i_output.value != v) i_output.change(v);
                if (i_speaker.value != v) i_speaker.change(v);
            }
            if (--bit_shift < 0) {
                bit_shift = 7;
                data_position++;
            }
        }
        if (data_position < data_size) ticks_counter = (unsigned int)acc;
        else { ticks_counter = 0; stop(); }
    } else
    if (tape_mode != TAPE_STOPPED) {
        if (ticks_counter < ticks_per_bit) {
            ticks_counter += counter;
        } else {
            ticks_counter -= ticks_per_bit;
            if (data_position < data_size) {
                if (tape_mode == TAPE_READ) {
                    unsigned int v = (data[data_position] >> bit_shift) & 1;
                    i_output.change(v);
                    i_speaker.change(v);
                } else {
                    //TODO: write
                }
                if (--bit_shift < 0) {
                    bit_shift = 7;
                    data_position++;
                }
            } else {
                stop();
            }
        }
    }
    speaker->clock(counter);
}

int TapeRecorder::get_position()
{
    // Position in seconds is the number of tape units traversed divided
    // by the unit rate. Spectrum tapes count CPU cycles, byte-oriented
    // tapes count bit intervals and level tapes count samples.
    if (medium == TapeMedium::Pulses)
        return (m_system_clock > 0)?(int)(m_pos / m_system_clock):0;
    if (medium == TapeMedium::Bytes)
        return (baud_rate > 0)?(int)(m_pos / baud_rate):0;
    return (data_position * 8) / baud_rate;;
}

int TapeRecorder::get_total()
{
    if (medium == TapeMedium::Pulses)
        return (m_system_clock > 0)?(int)(m_total_units / m_system_clock):0;
    if (medium == TapeMedium::Bytes)
        return (baud_rate > 0)?(int)(m_total_units / baud_rate):0;
    return total_seconds;
}

int TapeRecorder::get_mode()
{
    if (medium != TapeMedium::Levels) return tape_mode_of(m_transport);
    return tape_mode;
}

//------------------- Introspection and control ----------------------------//

void TapeRecorder::save_state(StateWriter &w)
{
    ComputerDevice::save_state(w);

    w.n("mode", tape_mode);
    w.n("position", data_position);
    w.n("ticks_counter", ticks_counter);
    w.n("bit_shift", static_cast<uint32_t>(bit_shift));
    w.n("baud_rate", baud_rate);
    // Save the stepping mode because the snapshot omits the format that selected it.
    if (m_exact_steps) w.b("exact", m_exact_steps);
    w.b("recording", is_recording);
    // The recorder window shows the counter only for a named tape.
    // When closed, it stops the transport unless the machine controls it.
    if (!loaded_name.empty()) w.s("tape_name", loaded_name);
    w.b("motor", motor_on);

    //The writer side: where an edge was last seen, and the bit being measured
    w.n64("cycle_counter", cycle_counter);
    w.n64("last_edge_cycles", last_edge_cycles);
    w.b("has_last_edge", has_last_edge);
    w.u("last_level", last_level, 8);
    w.n("writer_state", static_cast<uint32_t>(writer_state));
    w.n("measured_counter", measured_counter);
    w.n64("measured_time", measured_time);
    w.n64("measured_time_x2", measured_time_x2);
    w.n64("max_delta", max_delta);
    w.n("byte_counter", byte_counter);
    w.n("short_counter", short_counter);
    w.u("current_byte", current_byte, 8);

    //The tape itself, and what has been recorded onto it. A recording exists
    //nowhere but here until somebody saves it, so a path would lose it.
    // For Spectrum tapes, store the image bytes. The expanded waveform
    // would take megabytes and is cheap to regenerate.
    if (!data.empty() && medium == TapeMedium::Levels)
        w.blob("data", name + ".tape", data.data(), data.size());
    if (!recorded_bytes.empty())
        w.blob("recorded", name + "-rec.tape", recorded_bytes.data(), recorded_bytes.size());

    if (medium != TapeMedium::Levels)
    {
        if (medium == TapeMedium::Bytes)
        {
            // Save the entire cassette, including data that exists only here.
            std::vector<uint8_t> image;
            build_bt(image);
            if (!image.empty()) w.blob("tape", name + ".bt", image.data(), image.size());
        }
        else
        {
            // Preserve the original TZX timings and metadata until the guest writes.
            if (!m_source.empty())
                w.blob("zx", name + ".tap", m_source.data(), m_source.size());
            else
            {
                std::vector<uint8_t> image;
                zx_tape::build_tap(m_records, image);
                if (!image.empty()) w.blob("zx", name + ".tap", image.data(), image.size());
            }
        }

        // Save the medium selected by the loaded file. Арго defaults to
        // encoding = unior. Without this key, restoring a Spectrum tape
        // would use the byte-oriented reader, skip the .tap blob and lose
        // the entire cassette.
        w.n("medium", (unsigned int)medium);
        w.b("blank", m_blank);
        w.b("dirty", m_dirty);
        w.n("transport", (unsigned int)m_transport);
        w.n64("pos", m_pos);
        w.n64("ticks", m_ticks);
        w.b("half", m_half);
        w.n64("sound", m_sound_edges);
        w.u("write_byte", m_write_byte, 8);
        w.n("write_bits", m_write_bits);
        w.n64("writes", m_writes);
        w.n64("bytes_read", m_bytes_read);

        // Save the unfinished record too. A snapshot halfway through a
        // sector would otherwise lose its first bytes and leave the rest
        // as a separate record starting at the restored head position.
        if (!m_write_buf.empty())
            w.blob("write", name + "-wr.bin", m_write_buf.data(), m_write_buf.size());
        w.n64("write_start", m_write_start);
        w.n64("write_last", m_write_last);

        if (medium == TapeMedium::Pulses)
        {
            // Save the Spectrum decoder state as well. Restoring in the
            // middle of SAVE would otherwise lose the whole block because
            // the decoder would wait for the next pilot tone.
            w.n("dec_phase", (unsigned int)m_zx_dec.phase);
            w.n("dec_lock", m_zx_dec.lock);
            w.n64("dec_sum", m_zx_dec.sum);
            w.n("dec_unit", m_zx_dec.unit);
            w.u("dec_cur", m_zx_dec.cur, 8);
            w.n("dec_bits", m_zx_dec.bits);
            w.b("dec_half", m_zx_dec.half);
            w.n("dec_first", m_zx_dec.first);
            if (!m_zx_dec.bytes.empty())
                w.blob("dec_bytes", name + "-dec.bin",
                       m_zx_dec.bytes.data(), m_zx_dec.bytes.size());
            w.n64("block_pos", m_zx_block_pos);
            w.b("erased", m_zx_erased);
        }
    }
}

emulator::Result TapeRecorder::load_state(const StateReader &r)
{
    emulator::Result res = ComputerDevice::load_state(r);
    if (!res) return res;

    r.u("mode", tape_mode);
    r.u("position", data_position);
    r.u("ticks_counter", ticks_counter);
    r.u("bit_shift", bit_shift);
    // Validate the bit index from the file before using it as a shift count.
    if (bit_shift < 0 || bit_shift > 7) bit_shift = 7;
    uint32_t baud = baud_rate;
    // The baud rate is used as a divisor.
    if (r.u("baud_rate", baud) && baud != 0) set_baud_rate(baud);
    m_exact_steps = false;
    r.b("exact", m_exact_steps);
    r.b("recording", is_recording);
    //The decoder's thresholds come with the start of a recording, which a
    //restored one never sees; without them every half period ends a record.
    //What it had decoded before the snapshot is not in it - as with the БК
    //and the УК-НЦ, the file starts from here
    if (is_recording && m_tape_enc == TapeEnc::IBMPC) start_ibmpc_decoder();
    if (is_recording && m_tape_enc == TapeEnc::APPLE) apple_decoder.reset(m_system_clock);
    if (is_recording && m_tape_enc == TapeEnc::ORIC) oric_decoder.reset(m_system_clock);
    loaded_name.clear();
    r.s("tape_name", loaded_name);
    r.b("motor", motor_on);

    r.n64("cycle_counter", cycle_counter);
    r.n64("last_edge_cycles", last_edge_cycles);
    r.b("has_last_edge", has_last_edge);
    r.u("last_level", last_level);
    uint32_t state = static_cast<uint32_t>(writer_state);
    if (r.u("writer_state", state)) writer_state = static_cast<TapeWriterState>(state);
    r.u("measured_counter", measured_counter);
    r.n64("measured_time", measured_time);
    r.n64("measured_time_x2", measured_time_x2);
    r.n64("max_delta", max_delta);
    r.u("byte_counter", byte_counter);
    r.u("short_counter", short_counter);
    r.u("current_byte", current_byte);

    std::vector<uint8_t> tape;
    if (r.blob("data", tape)) { data.swap(tape); data_size = static_cast<unsigned int>(data.size()); }
    // Derive tape length from the data and rate on restore.
    total_seconds = (baud_rate > 0)?(data_size * 8) / baud_rate:0;
    recorded_bytes.clear();
    r.blob("recorded", recorded_bytes);

    // Use the medium saved in the snapshot. Арго defaults to a byte-oriented
    // drive but may have a Spectrum tape loaded. Older snapshots omit this
    // key and retain the configured medium.
    if (medium != TapeMedium::Levels)
    {
        unsigned int med = (unsigned int)medium;
        r.u("medium", med);
        if (med == (unsigned int)TapeMedium::Pulses)
        {
            medium = TapeMedium::Pulses;
            m_tape_enc = TapeEnc::ZX;
            // One tape unit equals one CPU cycle.
            ticks_per_bit = 1;
        }

        std::vector<uint8_t> image;
        if (medium == TapeMedium::Bytes)
        {
            if (r.blob("tape", image) && !image.empty())
            {
                emulator::Result res2 = parse_bt(image.data(), image.size(), name);
                if (!res2) return res2;
            }
        }
        else
        {
            // Rebuild the waveform from the saved bytes.
            m_records.clear();
            m_source.clear();
            if (r.blob("zx", image) && !image.empty())
            {
                std::vector<TapeRecord> recs;
                std::string err;
                const bool tzx = image.size() > 7 && std::string((const char*)image.data(), 7) == "ZXTape!";
                const bool ok = tzx?zx_tape::parse_tzx(image.data(), image.size(), m_system_clock, recs, err)
                                   :zx_tape::parse_tap(image.data(), image.size(), m_system_clock, recs, err);
                if (!ok)
                    return emulator::Result::error(emulator::ErrorCode::FileError,
                        "{TapeRecorder|" + std::string(QT_TRANSLATE_NOOP("TapeRecorder", "Unable to read tape image")) + "} " + err);
                m_source.swap(image);
                m_records.swap(recs);
            }
        }
        r.b("blank", m_blank);
        // Always compute the length. Even a blank cassette with no records
        // has a finite playing time.
        rebuild_timeline();
        r.b("dirty", m_dirty);

        unsigned int tr = 0;
        if (r.u("transport", tr)) m_transport = (TapeTransport)tr;
        r.n64("pos", m_pos);
        r.n64("ticks", m_ticks);
        r.b("half", m_half);
        r.n64("sound", m_sound_edges);
        r.u("write_byte", m_write_byte);
        r.u("write_bits", m_write_bits);
        r.n64("writes", m_writes);
        r.n64("bytes_read", m_bytes_read);

        m_write_buf.clear();
        r.blob("write", m_write_buf);
        r.n64("write_start", m_write_start);
        r.n64("write_last", m_write_last);

        if (medium == TapeMedium::Pulses)
        {
            unsigned int ph = (unsigned int)m_zx_dec.phase;
            r.u("dec_phase", ph);
            m_zx_dec.phase = (zx_tape::Decoder::Phase)ph;
            r.u("dec_lock", m_zx_dec.lock);
            r.n64("dec_sum", m_zx_dec.sum);
            r.u("dec_unit", m_zx_dec.unit);
            unsigned int cur = m_zx_dec.cur;
            r.u("dec_cur", cur);
            m_zx_dec.cur = (uint8_t)cur;
            r.u("dec_bits", m_zx_dec.bits);
            r.b("dec_half", m_zx_dec.half);
            r.u("dec_first", m_zx_dec.first);
            m_zx_dec.bytes.clear();
            r.blob("dec_bytes", m_zx_dec.bytes);
            r.n64("block_pos", m_zx_block_pos);
            r.b("erased", m_zx_erased);
        }
        if (medium == TapeMedium::Pulses)
        {
            zx_locate(m_pos);
            // zx_locate() leaves only the remaining half-period in m_zx_pulse.
            // The saved m_ticks counts time already elapsed. Counting it again
            // could halve the pulse and corrupt the bit in progress.
            m_ticks = 0;
            // zx_locate() tracks edge parity within one record. Use the line
            // level restored by the base class, which reflects the entire tape.
            // If the two disagree, the next toggle would repeat the current
            // level and the loader would miss an edge.
            if (i_output.value != _FFFF) m_zx_level = i_output.value & 1;
        }
        else locate(m_pos);

        // Infer the carrier from the restored line. Driving it in load_state()
        // would propagate the change to the ВВ51 before it finishes restoring
        // and could overwrite the saved value.
        m_carrier = (i_ready.value != _FFFF) && ((i_ready.value & 1) == 0);
    }
    return emulator::Result::ok();
}

std::vector<DeviceFieldInfo> TapeRecorder::get_device_fields()
{
    std::vector<DeviceFieldInfo> r = ComputerDevice::get_device_fields();
    r.push_back({"mode",        "0 - stopped, 1 - playing",         false});
    r.push_back({"position",    "Current position, seconds",        false});
    r.push_back({"total",       "Total length, seconds",            false});
    r.push_back({"size",        "Size of the loaded data, bytes",   false});
    r.push_back({"baudrate",    "Current baud rate",                false});
    r.push_back({"recording",   "1 if recording is on",             false});
    r.push_back({"recorded",    "Size of the recorded data, bytes", false});
    // All media share a timeline of records, so expose these fields
    // on every machine.
    r.push_back({"transport", "Transport state: 0 stop, 1 play, 2 record, 3 back, 4 forward", false});
    r.push_back({"records",   "Records on the tape",                                          false});
    r.push_back({"record",    "Record the head is at, and the byte inside it",                false});
    r.push_back({"bytes",     "Bytes handed to the machine since reset",                      false});
    r.push_back({"writes",    "Records written by the machine",                               false});
    r.push_back({"sound",     "Edges the tape has sent to the speaker",                       false});
    r.push_back({"pulses",    "Half period lengths of the loaded waveform, in machine cycles", true});
    r.push_back({"pilot",     "Pilot half period measured while recording, in machine cycles",  false});
    return r;
}

void TapeRecorder::get_save_data(std::vector<uint8_t> &out)
{
    if (medium == TapeMedium::Bytes)
    {
        build_bt(out);
        return;
    }
    if (medium == TapeMedium::Pulses)
    {
        // TAP represents everything captured in the signal. TZX would
        // require gap lengths and rates we did not measure.
        zx_tape::build_tap(m_records, out);
        return;
    }
    const std::vector<uint8_t> * data = get_record_data();
    out = (data != nullptr)?*data:std::vector<uint8_t>();
}

void TapeRecorder::get_save_data_for(const std::string &file_name, std::vector<uint8_t> &out)
{
    get_save_data(out);
    if (m_tape_enc == TapeEnc::APPLE && !out.empty()
        && str_tolower(dsk_tools::get_file_ext(file_name)) == ".wav") {
        std::vector<uint8_t> wav;
        apple_tape::ptp_to_wav(out, wav);
        out.swap(wav);
    }
}

emulator::Result TapeRecorder::save_file(const std::string &file)
{
    std::vector<uint8_t> image;
    get_save_data_for(file, image);
    if (image.empty())
        return emulator::Result::error(emulator::ErrorCode::BadParameters,
            "{TapeRecorder|" + std::string(QT_TRANSLATE_NOOP("TapeRecorder", "Nothing has been recorded")) + "}");

    if (write_file_checked(file, image.data(), image.size()) != WriteResult::Ok)
        return emulator::Result::error(emulator::ErrorCode::FileError,
            "{TapeRecorder|" + std::string(QT_TRANSLATE_NOOP("TapeRecorder", "Unable to save file!")) + "} " + file);

    m_dirty = false;
    return emulator::Result::ok();
}

std::vector<DeviceCommandInfo> TapeRecorder::get_device_commands()
{
    std::vector<DeviceCommandInfo> r = ComputerDevice::get_device_commands();
    r.push_back({"load",    "\"file\" [, \"format\"]",  "Loads a tape image, the format defaults to the [TapeFiles] ini entry"});
    r.push_back({"play",    "",                         "Starts playback"});
    r.push_back({"stop",    "",                         "Stops playback"});
    r.push_back({"rewind",  "",                         "Rewinds to the beginning"});
    r.push_back({"forward", "",                         "Winds to the end"});
    r.push_back({"record",  "[0|1]",                    "Switches recording on or off"});
    r.push_back({"save",    "[\"file\"]",                 "Writes the recorded data out, by default under the name the machine used"});
    r.push_back({"seek",    "<record>",                 "Moves the head to a record by its number"});
    return r;
}

bool TapeRecorder::get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out)
{
    out.numeric = true;
    if (field == "mode")        { out.values.push_back(get_mode());                 return true; }
    if (field == "recording")   { out.values.push_back(is_recording?1:0);           return true; }

    if (field == "transport") { out.width = 8;  out.values.push_back((unsigned int)m_transport); return true; }
    if (field == "records")   { out.width = 16; out.values.push_back((unsigned int)m_records.size()); return true; }
    if (field == "record")
    {
        out.width = 16;
        out.values.push_back((unsigned int)m_rec);
        out.values.push_back((unsigned int)m_byte);
        return true;
    }
    if (field == "bytes")     { out.width = 32; out.values.push_back((unsigned int)m_bytes_read); return true; }
    if (field == "writes")    { out.width = 32; out.values.push_back((unsigned int)m_writes); return true; }
    if (field == "sound")     { out.width = 32; out.values.push_back((unsigned int)m_sound_edges); return true; }
    // Start at the first record so scripts can check the waveform
    // independently of the head position at the time of the query.
    if (field == "pulses")
    {
        out.width = 16;
        if (medium != TapeMedium::Pulses || m_records.empty()) return true;
        zx_tape::Pulser pp;
        pp.start(m_records[0].data.data(), m_records[0].data.size());
        for (unsigned int i = 0; i <= to; i++)
        {
            const unsigned int v = pp.next();
            if (v == 0) break;
            if (i >= from) out.values.push_back(v);
        }
        return true;
    }

    //Counters and sizes are not byte sized, LOGDEFS must not truncate them
    out.width = 32;
    if (field == "position")    { out.values.push_back(get_position());             return true; }
    if (field == "total")       { out.values.push_back(get_total());                return true; }
    if (field == "size")        { out.values.push_back(data_size);                  return true; }
    if (field == "baudrate")    { out.values.push_back(baud_rate);                  return true; }
    if (field == "recorded")    { out.values.push_back(get_record_size());          return true; }
    // Timing reference for decoding a recording. Display DMA on Арго
    // can stretch pulses beyond the standard Spectrum timings.
    if (field == "pilot")       { out.values.push_back(m_zx_dec.unit); out.width = 16; return true; }
    out.width = 0;

    out.numeric = false;
    return ComputerDevice::get_field(field, from, to, out);
}

emulator::Result TapeRecorder::send_command(const std::string &command, const std::string &parameters)
{
    std::vector<std::string> p = split_params(parameters);

    if (command == "seek")
    {
        if (p.empty())
            return emulator::Result::error(emulator::ErrorCode::BadParameters,
                "{TapeRecorder|" + std::string(QT_TRANSLATE_NOOP("TapeRecorder", "Command 'seek' expects a record number")) + "}");
        const unsigned int n = parse_numeric_value(p[0]);
        if (n >= m_records.size())
            return emulator::Result::error(emulator::ErrorCode::BadParameters,
                "{TapeRecorder|" + std::string(QT_TRANSLATE_NOOP("TapeRecorder", "No such record on the tape")) + "} " + p[0]);
        set_transport(T_STOP);
        m_pos = record_start(n);
        m_ticks = 0;
        if (medium == TapeMedium::Pulses) zx_locate(m_pos); else locate(m_pos);
        notify_state();
        return emulator::Result::ok();
    }

    if (command == "load")
    {
        if (p.empty() || p[0].empty())
            return emulator::Result::error(emulator::ErrorCode::BadParameters,
                "{TapeRecorder|" + std::string(QT_TRANSLATE_NOOP("TapeRecorder", "Command 'load' expects a file name")) + "}");

        std::string file = find_file_location(sd, p[0]);
        if (file.empty()) file = p[0];

        //The format may be given explicitly, otherwise it is taken from the ini
        //by the file extension, exactly as the tape recorder window does it
        std::string fmt = (p.size() > 1)?p[1]:std::string("");
        if (fmt.empty())
        {
            std::string ext = str_tolower(dsk_tools::get_file_ext(file));
            if (!ext.empty() && ext[0] == '.') ext = ext.substr(1);
            fmt = format_for_extension(ext);
        }
        if (fmt.empty())
            return emulator::Result::error(emulator::ErrorCode::BadParameters,
                "{TapeRecorder|" + std::string(QT_TRANSLATE_NOOP("TapeRecorder", "Unknown tape file format for")) + " " + p[0] + "}");

        return load_file(file, fmt);
    }

    if (command == "play")   { play();   return emulator::Result::ok(); }
    if (command == "stop")   { stop();   return emulator::Result::ok(); }
    if (command == "rewind") { rewind(); return emulator::Result::ok(); }
    if (command == "forward") { wind_to_end(); return emulator::Result::ok(); }

    if (command == "record") {
        bool on = p.empty() || p[0].empty() || parse_numeric_value(p[0]) != 0;
        set_recording(on);
        return emulator::Result::ok();
    }

    if (command == "save") {
        //Writes out what has been recorded, so that a script can check that a
        //tape written by the machine reads back into it
        std::string file = (p.empty() || p[0].empty())?get_record_name():p[0];
        if (file.empty()) file = "tape.bin";
        return save_file(resolve_output_path(sd, file));
    }

    return ComputerDevice::send_command(command, parameters);
}

// The tape is one stream of gaps alternating with preambles and data.
// Recompute record offsets and total length without moving the head.
void TapeRecorder::rebuild_timeline()
{
    m_total_units = 0;
    m_rec_starts.resize(m_records.size());
    for (size_t i = 0; i < m_records.size(); i++)
    {
        m_rec_starts[i] = m_total_units + m_records[i].gap;
        m_total_units += m_records[i].gap + m_records[i].units;
    }
    m_records_end = m_total_units;

    // Leave a trailer after the final record. The machine reads the last
    // byte after it passes the head. Stopping the tape at that byte would
    // always lose the checksum of a block written at the very end.
    if (medium == TapeMedium::Bytes) m_total_units += (uint64_t)baud_rate * 2;
    // The Spectrum ROM also finishes reading after the last edge passes
    // the head. Allow one second of silence in CPU cycles. Without it the
    // largest game block ends prematurely and the ROM reports
    // "R Tape loading error".
    else if (medium == TapeMedium::Pulses) m_total_units += m_system_clock;

    // A blank cassette keeps its own length as data is added. Otherwise
    // formatting would hit the end of the tape at the first sector.
    if (m_blank && medium == TapeMedium::Bytes && m_total_units < m_blank_units)
        m_total_units = m_blank_units;
    // A blank Spectrum tape has the same duration, measured in CPU
    // cycles instead of bit intervals.
    if (m_blank && medium == TapeMedium::Pulses)
    {
        const uint64_t len = (uint64_t)m_blank_seconds * m_system_clock;
        if (m_total_units < len) m_total_units = len;
    }
}

uint64_t TapeRecorder::record_start(size_t index) const
{
    if (m_rec_starts.size() == m_records.size())
        return (index < m_rec_starts.size()) ? m_rec_starts[index] : m_records_end;

    //Records changed and the timeline not rebuilt yet: counted the long way
    uint64_t p = 0;
    for (size_t i = 0; i < index && i < m_records.size(); i++)
        p += m_records[i].gap + m_records[i].units;
    if (index < m_records.size()) p += m_records[index].gap;
    return p;
}

// Locate the head after winding, either in a gap or inside a record.
void TapeRecorder::locate(uint64_t pos)
{
    uint64_t p = 0;
    for (size_t i = 0; i < m_records.size(); i++)
    {
        const uint64_t gap_end = p + m_records[i].gap;
        const uint64_t rec_end = gap_end + m_records[i].units;
        if (pos < gap_end) { m_rec = i; m_in_gap = true;  m_byte = 0; return; }
        if (pos < rec_end) { m_rec = i; m_in_gap = false; m_byte = (size_t)((pos - gap_end) / 8); return; }
        p = rec_end;
    }
    m_rec = m_records.size();
    m_in_gap = true;
    m_byte = 0;
}

void TapeRecorder::set_transport(TapeTransport t)
{
    if (m_transport == t) return;

    if (m_transport == T_RECORD && t != T_RECORD) commit_write();

    m_transport = t;
    m_ticks = 0;
    // Winding updates only the head position. Locate the record again
    // or playback after a rewind will stay silent until the previously
    // selected record. The machine would miss the sync character.
    //
    // Spectrum tapes also need the pulse generator repositioned. The byte
    // reader's locate() can mark the head as inside a record without
    // starting Pulser. After a tape change its pointer would still refer
    // to the old record, so the first pulse would read freed memory.
    if (medium == TapeMedium::Pulses) zx_locate(m_pos); else locate(m_pos);
    if (t == T_RECORD)
    {
        m_write_buf.clear();
        m_write_start = m_pos;
        // Erase the tail once per recording session. Reset the flag here
        // because remote recording can bypass set_recording().
        m_zx_erased = false;
    }

    // Drop the carrier immediately in a gap or when the tape stops.
    if (t != T_RECORD) set_carrier(false);
    else set_carrier(true);

    // Silence the speaker when stopped so it does not hold the last level.
    m_bit_out = -1;
    m_write_bits = 0;
    if (t == T_STOP) sound_level(0);

    // The recorder window tracks motion and recording separately.
    // motor_on tells it to leave a machine-controlled tape running on
    // close. Set it here for a drive with transport controls. For tapes
    // started by the user, the ~motor line supplies the motor state.
    if (i_control.linked != 0)
    {
        is_recording = (t == T_RECORD);
        motor_on = (t != T_STOP);
    }
    set_tape_mode(tape_mode_of(t));
    notify_state();
}

// Translate the transport state into the mode shown in the recorder window.
unsigned int TapeRecorder::tape_mode_of(TapeTransport t)
{
    switch (t)
    {
        case T_FORWARD: return TAPE_FORWARD;
        case T_BACK:    return TAPE_BACK;
        case T_STOP:    return TAPE_STOPPED;
        default:        return TAPE_READ;
    }
}

// The ВВ51 DSR input indicates carrier presence. FC04 in the ROM returns
// with carry set when the signal is absent. The TCP/M loader reads until
// the carrier drops, without a byte count. Driving DSR from motor motion
// would make it read straight through the entire tape.
void TapeRecorder::set_carrier(bool on)
{
    if (m_carrier == on) return;
    m_carrier = on;
    i_ready.change(on?0:1);
}

void TapeRecorder::advance_unit()
{
    if (m_transport == T_BACK) {
        if (m_pos > 0) m_pos--;
        return;
    }

    if (m_pos < m_total_units) m_pos++;

    if (m_transport != T_PLAY) return;

    // Deliver each byte at its boundary within the record. The ВВ51
    // discards the preamble while hunting for the sync character.
    if (m_rec >= m_records.size()) { set_carrier(false); return; }
    const TapeRecord &r = m_records[m_rec];
    const uint64_t gap_end = record_start(m_rec);
    set_carrier(m_pos > gap_end && m_pos <= gap_end + r.units);
    if (m_pos <= gap_end) return;

    const uint64_t in_rec = m_pos - gap_end;
    if (in_rec % 8 != 0) return;
    const size_t index = (size_t)(in_rec / 8) - 1;
    if (index < r.data.size())
    {
        i_data_out.change(r.data[index]);
        m_bytes_read++;
        m_byte = index;
        m_in_gap = false;
    }
    if (in_rec >= r.units)
    {
        m_rec++;
        m_in_gap = true;
        m_byte = 0;
    }
}

// Count speaker transitions so a script can distinguish an audible tape
// from a silent one without listening to the output.
void TapeRecorder::sound_level(unsigned int level)
{
    if (level == m_sound_level) return;
    m_sound_level = level;
    m_sound_edges++;
    tape_sound(level);
}

// The machine receives whole bytes, but the speaker follows the individual
// bits passing under the head.
int TapeRecorder::current_bit() const
{
    if (m_transport != T_PLAY || !m_carrier) return -1;
    if (m_rec >= m_records.size()) return -1;
    const TapeRecord &r = m_records[m_rec];
    const uint64_t gap_end = record_start(m_rec);
    if (m_pos <= gap_end) return -1;
    const uint64_t in_rec = m_pos - gap_end;
    const size_t index = (size_t)((in_rec - 1) / 8);
    if (index >= r.data.size()) return -1;
    return (r.data[index] >> ((in_rec - 1) % 8)) & 1;
}

// To monitor recording through the speaker, take the bits in the order
// the ВВ51 transmitter sends them, least significant bit first.
int TapeRecorder::next_write_bit()
{
    if (m_write_bits == 0) return -1;
    const int bit = (m_write_byte >> (8 - m_write_bits)) & 1;
    m_write_bits--;
    return bit;
}

// Commit the buffered bytes as one record, replacing records whose starts
// the head passed while writing. Keep the preceding record. It holds the
// marker the machine just read before it started writing, and without that
// marker the machine could no longer find the block.
void TapeRecorder::commit_write()
{
    // The Spectrum decoder assembles blocks directly from the waveform.
    if (medium == TapeMedium::Pulses) { zx_end_block(); return; }
    if (m_write_buf.size() < 5) { m_write_buf.clear(); return; }

    std::vector<uint64_t> starts(m_records.size(), 0);
    {
        uint64_t p = 0;
        for (size_t i = 0; i < m_records.size(); i++)
        {
            p += m_records[i].gap;
            starts[i] = p;
            p += m_records[i].units;
        }
    }

    const uint64_t ws = m_write_start;
    const uint64_t we = ws + (uint64_t)m_write_buf.size() * 8;
    // Allow for transport timing error. The machine aims for the gap
    // before the block, but its exact position depends on when it stopped.
    const uint64_t slack = (baud_rate > 16)?(baud_rate / 16):1;

    size_t first = m_records.size();
    size_t last = m_records.size();
    for (size_t i = 0; i < m_records.size(); i++)
    {
        if (starts[i] + slack < ws) continue;
        if (starts[i] > we) break;
        if (first == m_records.size()) first = i;
        last = i + 1;
    }

    if (first == m_records.size())
    {
        // No record was overwritten. Insert the new one between its neighbours.
        first = 0;
        while (first < m_records.size() && starts[first] <= ws) first++;
        last = first;
    }

    const uint64_t prev_end = (first == 0)?0
        :(starts[first - 1] + m_records[first - 1].units);
    const bool has_next = last < m_records.size();
    const uint64_t next_start = has_next?starts[last]:0;

    TapeRecord r;
    r.gap = (ws > prev_end)?(ws - prev_end):0;
    r.data = m_write_buf;
    r.units = (uint64_t)r.data.size() * 8;

    m_records.erase(m_records.begin() + (long)first, m_records.begin() + (long)last);
    m_records.insert(m_records.begin() + (long)first, r);

    if (has_next)
    {
        // Compute the end from the actual placement. If writing began inside
        // the preceding record, we keep that marker and place the new record
        // immediately after it with a zero gap. Using ws would overestimate
        // the next gap by the overlap and lengthen the tape on every such
        // rewrite.
        const uint64_t placed = prev_end + m_records[first].gap;
        const uint64_t new_end = placed + m_records[first].units;
        m_records[first + 1].gap = (next_start > new_end)?(next_start - new_end):(baud_rate / 4);
        // The next gap has changed, so its original file timing is stale.
        m_records[first + 1].from_file = false;
    }

    m_writes++;
    m_dirty = true;
    m_write_buf.clear();
    rebuild_timeline();
    locate(m_pos);
}

void TapeRecorder::bytes_clock(unsigned int counter)
{
    if (m_transport != T_STOP && ticks_per_bit > 0)
    {
        // Use the deck's winding speed multiplier in both directions.
        const unsigned int speed = (m_transport == T_BACK || m_transport == T_FORWARD)?m_fast_speed:1;
        // Advance in half-bit steps. The machine transfers bytes, but the
        // speaker follows the Manchester signal recorded on tape, which
        // changes level in the middle of every bit. This gives the familiar
        // crackle during data and silence in the gaps.
        m_ticks += (uint64_t)counter * speed * 2;
        while (m_ticks >= ticks_per_bit)
        {
            m_ticks -= ticks_per_bit;
            m_half = !m_half;
            if (!m_half)
            {
                advance_unit();
                m_bit_out = (m_transport == T_RECORD)?next_write_bit():current_bit();
            }
            sound_level((m_bit_out < 0)?0:((unsigned int)m_bit_out ^ (m_half?1u:0u)));
        }
        // If bytes stop arriving while the tape moves, the gap ends the
        // record. COPY relies on this. The user starts recording once and
        // COPY sends successive blocks with gaps between them. Ignoring
        // the gaps would merge the entire cassette into a single record.
        if (m_transport == T_RECORD && !m_write_buf.empty()
            && m_pos > m_write_last + SILENCE_BITS) commit_write();

        if ((m_transport == T_PLAY || m_transport == T_FORWARD) && m_pos >= m_total_units) set_transport(T_STOP);
        if (m_transport == T_BACK && m_pos == 0) set_transport(T_STOP);
    }
    clock_sound(counter);
}

void TapeRecorder::reset(bool cold)
{
    ComputerDevice::reset(cold);
    if (medium == TapeMedium::Levels) return;
    m_transport = T_STOP;
    m_ticks = 0;
    // Clear both flags or the window would keep Record pressed and
    // leave the tape running on close as if the machine controlled it.
    is_recording = false;
    motor_on = false;
    set_tape_mode(TAPE_STOPPED);
    m_write_buf.clear();
    m_zx_dec.clear();
    m_zx_erased = false;
    has_last_edge = false;
    m_carrier = false;
    i_ready.change(1);
    if (medium == TapeMedium::Pulses) zx_locate(m_pos); else locate(m_pos);
}

// tape_bt.h parses and builds .bt images. Keep messages here because
// translations belong to the device.
emulator::Result TapeRecorder::parse_bt(const uint8_t * raw, size_t size, const std::string &where)
{
    std::vector<TapeRecord> recs;
    std::string err;
    if (!bt_tape::parse(raw, size, baud_rate, recs, m_unit_per_bit, m_blank, err))
    {
        if (err == "preamble")
            return emulator::Result::error(emulator::ErrorCode::FileError,
                "{TapeRecorder|" + std::string(QT_TRANSLATE_NOOP("TapeRecorder", "Not a Unior tape image")) + "} " + where);
        if (err == "empty")
            return emulator::Result::error(emulator::ErrorCode::FileError,
                "{TapeRecorder|" + std::string(QT_TRANSLATE_NOOP("TapeRecorder", "Tape image holds no records")) + "} " + where);
        return emulator::Result::error(emulator::ErrorCode::FileError,
            "{TapeRecorder|" + std::string(QT_TRANSLATE_NOOP("TapeRecorder", "Unable to read tape image")) + "} " + where);
    }
    m_records.swap(recs);
    rebuild_timeline();
    return emulator::Result::ok();
}

void TapeRecorder::build_bt(std::vector<uint8_t> &out) const
{
    bt_tape::build(m_records, m_unit_per_bit, baud_rate, out);
}

emulator::Result TapeRecorder::bytes_load_file(const std::string &file_name)
{
    // A four-byte blank .bt image lets the machine format a cassette from scratch.
    const long long fsize = dsk_tools::utf8_file_size(file_name);
    if (fsize < 4)
        return emulator::Result::error(emulator::ErrorCode::FileError,
            "{TapeRecorder|" + std::string(QT_TRANSLATE_NOOP("TapeRecorder", "Unable to read tape image")) + "} " + file_name);

    std::vector<uint8_t> image((size_t)fsize);
    {
        dsk_tools::UTF8_ifstream file(file_name, std::ios::binary);
        if (!file.is_open())
            return emulator::Result::error(emulator::ErrorCode::FileError,
                "{TapeRecorder|" + std::string(QT_TRANSLATE_NOOP("TapeRecorder", "Unable to read tape image")) + "} " + file_name);
        file.read(reinterpret_cast<char*>(image.data()), fsize);
        file.close();
    }

    medium = TapeMedium::Bytes;
    m_tape_enc = TapeEnc::UNIOR;
    // A previously loaded Spectrum tape uses one CPU cycle per unit.
    // Leaving that value in place would advance one bit per CPU cycle.
    ticks_per_bit = (baud_rate > 0)?(m_system_clock / baud_rate):1;
    if (ticks_per_bit < 1) ticks_per_bit = 1;
    emulator::Result res = parse_bt(image.data(), image.size(), file_name);
    if (!res) return res;

    m_dirty = false;
    m_pos = 0;
    m_ticks = 0;
    m_write_buf.clear();
    locate(0);
    set_transport(T_STOP);
    loaded_name = dsk_tools::get_filename(file_name);
    notify_state();

    return emulator::Result::ok();
}

//--------------------------- ZX Spectrum tape -----------------------------//

emulator::Result TapeRecorder::zx_load_file(const std::string &file_name, bool tzx)
{
    const long long fsize = dsk_tools::utf8_file_size(file_name);
    // An empty image represents a blank cassette for recording.
    // An empty .tap has no other use.
    const bool blank = (fsize == 0);
    if (fsize < 0 || (!blank && fsize < 2))
        return emulator::Result::error(emulator::ErrorCode::FileError,
            "{TapeRecorder|" + std::string(QT_TRANSLATE_NOOP("TapeRecorder", "Unable to read tape image")) + "} " + file_name);

    std::vector<uint8_t> image((size_t)(blank?0:fsize));
    if (!blank)
    {
        dsk_tools::UTF8_ifstream file(file_name, std::ios::binary);
        if (!file.is_open())
            return emulator::Result::error(emulator::ErrorCode::FileError,
                "{TapeRecorder|" + std::string(QT_TRANSLATE_NOOP("TapeRecorder", "Unable to read tape image")) + "} " + file_name);
        file.read(reinterpret_cast<char*>(image.data()), fsize);
        file.close();
    }

    std::vector<TapeRecord> recs;
    std::string err;
    const bool ok = blank?true
                  :(tzx?zx_tape::parse_tzx(image.data(), image.size(), m_system_clock, recs, err)
                       :zx_tape::parse_tap(image.data(), image.size(), m_system_clock, recs, err));
    if (!ok)
        return emulator::Result::error(emulator::ErrorCode::FileError,
            "{TapeRecorder|" + std::string(QT_TRANSLATE_NOOP("TapeRecorder", "Unable to read tape image")) + "} " + err);

    medium = TapeMedium::Pulses;
    m_tape_enc = TapeEnc::ZX;
    // Count CPU cycles because the different Spectrum pulse lengths
    // do not fit a common bit interval.
    ticks_per_bit = 1;
    m_source.swap(image);
    m_records.swap(recs);
    m_blank = blank;
    m_dirty = false;
    m_zx_dec.clear();
    m_zx_erased = false;
    rebuild_timeline();
    m_pos = 0;
    m_ticks = 0;
    zx_locate(0);
    set_transport(T_STOP);
    loaded_name = dsk_tools::get_filename(file_name);
    notify_state();

    return emulator::Result::ok();
}

// Locate the head and the current half-period. Seeking is rare, so replay
// the pulse generator from the start of the record instead of storing
// its state for every pulse.
void TapeRecorder::zx_locate(uint64_t pos)
{
    m_zx_level = 0;
    uint64_t p = 0;
    for (size_t i = 0; i < m_records.size(); i++)
    {
        const uint64_t gap_end = p + m_records[i].gap;
        const uint64_t rec_end = gap_end + m_records[i].units;
        if (pos < gap_end)
        {
            // Hold the level through the gap. The line has only two states,
            // and the first edge of the pilot tone marks the end of the gap.
            m_rec = i; m_in_gap = true; m_byte = 0;
            m_zx_pulse = gap_end - pos;
            return;
        }
        if (pos < rec_end)
        {
            m_rec = i; m_in_gap = false; m_byte = 0;
            m_zx.start(m_records[i].data.data(), m_records[i].data.size());
            uint64_t q = gap_end;
            unsigned int v = m_zx.next();
            while (v != 0 && q + v <= pos) { q += v; m_zx_level ^= 1; v = m_zx.next(); }
            m_zx_pulse = (v != 0)?(q + v - pos):0;
            return;
        }
        p = rec_end;
    }
    m_rec = m_records.size(); m_in_gap = true; m_byte = 0; m_zx_pulse = 0;
}

// Duration of the next half-period, or zero at the end of the tape.
uint64_t TapeRecorder::zx_next_pulse()
{
    while (m_rec < m_records.size())
    {
        if (m_in_gap)
        {
            m_in_gap = false;
            m_zx.start(m_records[m_rec].data.data(), m_records[m_rec].data.size());
        }
        const unsigned int v = m_zx.next();
        if (v != 0) return v;
        m_rec++;
        if (m_rec < m_records.size())
        {
            m_in_gap = true;
            // A zero gap in a .tzx puts the blocks back to back. Returning
            // zero would signal the end of the tape and leave the transport
            // in PLAY without further edges. Continue straight to the first
            // half-period of the next block.
            if (m_records[m_rec].gap != 0) return m_records[m_rec].gap;
        }
    }
    return 0;
}

void TapeRecorder::zx_clock(unsigned int counter)
{
    // Measure recorded half-periods against this counter. The common
    // clock() path returns early for this medium.
    cycle_counter += counter;

    if (m_transport != T_STOP)
    {
        const unsigned int speed = (m_transport == T_BACK || m_transport == T_FORWARD)?m_fast_speed:1;
        const uint64_t step = (uint64_t)counter * speed;
        if (m_transport == T_BACK)
        {
            // Reposition the generator once when the transport changes mode.
            // Within a record, zx_locate() replays Pulser from the start.
            // Doing that on every CPU instruction can take nearly a million
            // steps per call for a 40 KB game block and stall emulation.
            m_pos = (m_pos > step)?(m_pos - step):0;
            if (m_pos == 0) set_transport(T_STOP);
        }
        else
        {
            m_pos += step;
            // Recording continues onto blank tape beyond the last block
            // until the user stops it.
            if (m_pos >= m_total_units && m_transport != T_RECORD)
            { m_pos = m_total_units; set_transport(T_STOP); }
            else if (m_transport == T_PLAY)
            {
                // A half-period lasts at least 667 cycles and a typical call
                // covers about ten, so at most one normally ends per call.
                // Loop in case the machine skipped an entire long gap.
                m_ticks += step;
                while (m_zx_pulse != 0 && m_ticks >= m_zx_pulse)
                {
                    m_ticks -= m_zx_pulse;
                    m_zx_level ^= 1;
                    i_output.change(m_zx_level);
                    sound_level(m_zx_level);
                    m_zx_pulse = zx_next_pulse();
                }
            }
            // T_FORWARD also repositions the generator only on a mode change.
        }

        // Silence ends a block. The pilot tone has the longest half-period
        // in the signal, so there is no need to wait for a later edge.
        if (m_transport == T_RECORD && has_last_edge && m_zx_dec.active()
            && cycle_counter > last_edge_cycles + zx_tape::SILENCE)
            zx_end_block();
    }
    clock_sound(counter);
}

// The interval between successive recording edges is one half-period.
void TapeRecorder::zx_write_edge(unsigned int len)
{
    // Measure the preceding gap up to the first pilot pulse. The decoder
    // recognises the tone several pulses later.
    if (!m_zx_dec.active()) m_zx_block_pos = (m_pos > len)?(m_pos - len):0;
    if (m_zx_dec.add(len)) zx_end_block();
}

// Place the block where the head wrote it and erase the tape beyond
// that point. Recording in the middle of a cassette overwrites existing
// material.
void TapeRecorder::zx_end_block()
{
    // The decoder may already have closed the block, keeping the bytes
    // and resetting its phase. If the signal fell silent, close it here.
    if (m_zx_dec.phase != zx_tape::Decoder::D_IDLE) m_zx_dec.close();
    std::vector<uint8_t> block;
    block.swap(m_zx_dec.bytes);
    if (block.empty()) return;

    if (!m_zx_erased)
    {
        uint64_t p = 0;
        size_t keep = 0;
        while (keep < m_records.size())
        {
            const uint64_t end = p + m_records[keep].gap + m_records[keep].units;
            if (end > m_zx_block_pos) break;
            p = end;
            keep++;
        }
        m_records.resize(keep);
        m_zx_erased = true;
    }

    uint64_t tail = 0;
    for (size_t i = 0; i < m_records.size(); i++) tail += m_records[i].gap + m_records[i].units;

    TapeRecord r;
    r.gap = (m_zx_block_pos > tail)?(m_zx_block_pos - tail):0;
    r.data.swap(block);
    // Use standard ROM pulse timings for playback. A .tap stores bytes
    // without the measured durations.
    r.units = zx_tape::block_cycles(r.data.data(), r.data.size());
    m_records.push_back(r);
    m_source.clear();

    m_writes++;
    m_dirty = true;
    rebuild_timeline();
}


ComputerDevice * create_tape_recorder(InterfaceManager *im, EmulatorConfigDevice *cd)
{
    return new TapeRecorder(im, cd);
}
