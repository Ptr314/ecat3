// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2025 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: Tape recorder device

#pragma once

#include <functional>

#include "emulator/core.h"
#include "emulator/devices/common/speaker.h"
#include "emulator/devices/common/tape_bk.h"
#include "emulator/devices/common/tape_bt.h"
#include "emulator/devices/common/tape_ibmpc.h"
#include "emulator/devices/common/tape_apple.h"
#include "emulator/devices/common/tape_oric.h"
#include "emulator/devices/common/tape_record.h"
#include "emulator/devices/common/tape_rk86.h"
#include "emulator/devices/common/tape_uknc.h"
#include "emulator/devices/common/tape_wav.h"
#include "emulator/devices/common/tape_zx.h"

#define TAPE_STOPPED 0
#define TAPE_READ    1
#define TAPE_WRITE   0
// For machine-controlled transport, the window must show the rewind or
// fast-forward button pressed during winding, leaving Play released.
#define TAPE_FORWARD 2
#define TAPE_BACK    3

enum class TapeEnc {
    MSX,
    RK86,
    UKNC,
    BK,
    // Юниор handles modulation in hardware. The tape carries bytes,
    // so the half-period encoders do not apply.
    UNIOR,
    ZX,
    // IBM PC cassette format used by the Поиск-1 BIOS (*.cas)
    IBMPC,
    // Apple ][ cassette format for Правец-82 and 8М (*.ptp)
    APPLE,
    // Oric cassette format for Правец-8Д (*.tap)
    ORIC
};

// All machines share the transport, the timeline of records and gaps,
// winding and blank tapes. The medium determines what a record holds
// and how the recorder delivers it to the machine.
enum class TapeMedium {
    Levels,     // Line levels, one sample per interval. The machine counts edges.
    Bytes,      // Hardware modulation. Bytes pass through the ВВ51.
    Pulses      // Spectrum half-periods generated on demand from the source file.
};

enum TapeTransport { T_STOP, T_PLAY, T_RECORD, T_BACK, T_FORWARD };

enum class TapeWriterState {
    Measuring,
    Preamble,
    Data,
    Stops
};

class TapeRecorder: public ComputerDevice
{
private:
    Interface i_input;
    Interface i_output;
    Interface i_speaker;
    Interface i_motor;

    // On a byte-oriented drive the machine controls the transport and
    // transfers bytes through the ВВ51. All recorders have these lines
    // because unconnected lines cost nothing.
    Interface i_control;
    Interface i_data_out;
    Interface i_data_in;
    Interface i_ready;

    Speaker * speaker;
    EmulatorConfigDevice * speaker_config;  //The speaker reads it in load_config(), so it lives as long

protected:
    unsigned int baud_rate;
    unsigned int ticks_per_bit;
    unsigned int ticks_counter;
    unsigned int tape_mode;
    std::vector<uint8_t> data;
    unsigned int data_size;
    unsigned int data_position;
    int bit_shift;
    unsigned int total_seconds;
    void set_baud_rate(unsigned int baud);
    void set_data(const std::vector<uint8_t> &new_data);
    bool is_recording = false;
    // While the machine controls the transport, the window only displays
    // its state and leaves the tape running when the window closes.
    bool motor_on = false;
    std::string loaded_name;
    // All mode changes go through here so the window gets a notification.
    void set_tape_mode(unsigned int new_mode);
    // The byte-oriented drive bypasses the level playback loop in clock().
    // To make the tape audible it must drive the speaker input and advance
    // the speaker clock itself.
    void tape_sound(unsigned int level) { i_speaker.change(level); }
    void clock_sound(unsigned int counter) { speaker->clock(counter); }
    void notify_state();
    // A БК cassette recording (bk-wav) has a sample interval shorter than
    // a CPU instruction. Emit every sample due in each call. Other level
    // formats retain the original limit of one sample per call, the timing
    // used to produce their regression references.
    bool m_exact_steps = false;
    TapeEnc m_tape_enc = TapeEnc::MSX;
    TapeMedium medium = TapeMedium::Levels;
    uint64_t cycle_counter = 0;
    uint64_t last_edge_cycles = 0;
    bool has_last_edge = false;
    uint8_t last_level = 0;
    TapeWriterState writer_state = TapeWriterState::Measuring;
    void write_edge(uint64_t counter);
    void store_bit(unsigned bit);
    bool record_keeps_sync();
    static void encode_msx(const std::vector<uint8_t> &buffer, std::vector<uint8_t> &buffer_encoded);
    unsigned measured_counter = 0;
    uint64_t measured_time = 0;
    uint64_t measured_time_x2 = 0;
    uint64_t max_delta = 0;
    unsigned byte_counter = 0;
    unsigned short_counter = 0;
    uint8_t current_byte = 0;
    std::vector<uint8_t> recorded_bytes{};
    bk_tape::Decoder bk_decoder;
    rk86_tape::Decoder rk86_decoder;
    uknc_tape::Decoder uknc_decoder;
    ibmpc_tape::Decoder ibmpc_decoder;
    apple_tape::Decoder apple_decoder;
    oric_tape::Decoder oric_decoder;
    //Sets the decoder's thresholds from the machine clock and empties it
    void start_ibmpc_decoder();

    //-------------------------- Tape timeline ------------------------------//
    // Records, gaps and head position are common to all media.
    // See tape_record.h for the units each medium uses.
    std::vector<TapeRecord> m_records;
    uint64_t m_total_units = 0;
    // .bt time units per bit interval
    double   m_unit_per_bit = 0.0;
    // A blank cassette has a length even before the first record.
    bool     m_blank = false;
    uint64_t m_blank_units = 0;
    // Duration in seconds. Spectrum tapes count CPU cycles instead of bit intervals.
    unsigned int m_blank_seconds = 1800;
    bool     m_dirty = false;   // Guest writes pending export to a file

    TapeTransport m_transport = T_STOP;
    uint64_t  m_pos = 0;        // Head position in tape units
    uint64_t  m_ticks = 0;      // Timing remainder carried into the next step
    unsigned int m_fast_speed = 15;

    // Record and byte under the head
    size_t   m_rec = 0;
    size_t   m_byte = 0;
    bool     m_in_gap = true;

    // Buffer bytes until the transport stops or a gap ends the record.
    std::vector<uint8_t> m_write_buf;
    uint64_t m_write_start = 0;
    uint64_t m_write_last = 0;
    uint64_t m_writes = 0;
    uint64_t m_bytes_read = 0;

    bool     m_carrier = false; // Head inside a record. Drives DSR on the ВВ51.
    bool     m_half = false;    // Second half of the bit interval
    int      m_bit_out = -1;    // Bit on the line, or -1 for silence
    uint8_t  m_write_byte = 0;
    unsigned int m_write_bits = 0;
    unsigned int m_sound_level = 0;
    uint64_t m_sound_edges = 0; // Number of transitions at the speaker input

    static unsigned int tape_mode_of(TapeTransport t);
    void set_carrier(bool on);
    emulator::Result parse_bt(const uint8_t * raw, size_t size, const std::string &where);
    void build_bt(std::vector<uint8_t> &out) const;
    int  current_bit() const;
    int  next_write_bit();
    void sound_level(unsigned int level);
    void locate(uint64_t pos);
    uint64_t record_start(size_t index) const;
    //Where the data of every record begins, and where the last one ends:
    //built by rebuild_timeline(), which every change of m_records is followed
    //by. record_start() is asked twice for every bit interval of the tape,
    //and summing the records from the first each time cost a pass over the
    //whole tape per bit
    std::vector<uint64_t> m_rec_starts;
    uint64_t m_records_end = 0;
    void advance_unit();
    void set_transport(TapeTransport t);
    void commit_write();
    void rebuild_timeline();

    // The byte-oriented drive loops over half-bit intervals. The original
    // level playback loop emits at most one sample per call. Combining
    // the loops would shift the output timing in seven regression tests.
    emulator::Result bytes_load_file(const std::string &file_name);
    void bytes_clock(unsigned int counter);

    //-------------------------- Spectrum tape ------------------------------//
    // Keep the original blocks in m_records. The state machine generates
    // half-periods on demand without expanding the waveform. See tape_zx.h.
    zx_tape::Pulser m_zx;
    // Length of the current half-period in CPU cycles. Gaps count as
    // half-periods too, so this needs 64 bits. A blank half-hour tape
    // at 3.4 MHz spans about six billion cycles.
    uint64_t m_zx_pulse = 0;
    unsigned int m_zx_level = 0;
    std::vector<uint8_t> m_source;  // Original TAP/TZX bytes while they still match m_records

    // Spectrum SAVE reverses the playback process. The decoder turns
    // measured half-periods back into blocks.
    zx_tape::Decoder m_zx_dec;
    uint64_t m_zx_block_pos = 0;    // Tape position where the current block began
    bool     m_zx_erased = false;   // Tape tail already erased in this session

    emulator::Result zx_load_file(const std::string &file_name, bool tzx);
    void zx_clock(unsigned int counter);
    void zx_locate(uint64_t pos);
    uint64_t zx_next_pulse();
    void zx_write_edge(unsigned int len);
    void zx_end_block();

public:
    std::string files;

    TapeRecorder(InterfaceManager *im, EmulatorConfigDevice *cd);
    virtual ~TapeRecorder();

    //The speaker the tape is heard through: an audio output of its own, which
    //is no device of the machine and so is not found by its class
    GenericSound * own_sound() { return speaker; }

    void save_state(StateWriter &w) override;
    emulator::Result load_state(const StateReader &r) override;
    // Refresh any recorder window that was open before the restore.
    void state_restored() override { notify_state(); }
    //The tape in the machine is the drive's own business, the same way a
    //floppy is: a recording exists nowhere else until it is saved
    bool state_owns_file(const std::string &parameter) const override
        { return parameter == "image" || parameter == "file"; }

    void interface_callback(unsigned int callback_id, unsigned int new_value, unsigned int old_value) override;

    emulator::Result load_config(SystemData *sd) override;
    void reset(bool cold) override;
    void clock(unsigned int counter) override;

    // Look up the extension in [TapeFiles]. The window uses the same
    // lookup so a new extension cannot put the two out of sync.
    std::string format_for_extension(const std::string &ext);

    virtual emulator::Result load_file(const std::string &file_name, const std::string &fmt);
    virtual void play();
    virtual void stop();
    virtual void rewind();
    virtual void wind_to_end();
    virtual void mute(bool muted);
    virtual void volume(unsigned int volume);
    virtual int get_position();
    virtual int get_total();
    virtual int get_mode();
    virtual void set_recording(bool recording);
    // The window reads the current state from the device on demand.
    bool get_recording() const { return is_recording; }
    bool is_machine_driven() const { return motor_on; }
    const std::string & get_loaded_name() const { return loaded_name; }
    virtual unsigned get_record_size();
    // By default, export what the machine recorded. The byte-oriented
    // drive exports the entire tape image because a single sector
    // cannot represent the cassette.
    virtual void get_save_data(std::vector<uint8_t> &out);
    //The same in the form the name asks for: the Apple ][ tape goes to a
    //.wav as sound, to anything else as its records
    void get_save_data_for(const std::string &file_name, std::vector<uint8_t> &out);
    // Only a completed file write acknowledges pending changes to the tape.
    emulator::Result save_file(const std::string &file);
    //Whether a recording can go to a .wav: only the Apple ][ one is turned
    //back into sound, the others read *.wav and save their own files
    bool saves_wav() const { return m_tape_enc == TapeEnc::APPLE; }
    virtual std::string get_record_name();
    virtual std::vector<uint8_t> * get_record_data();

    std::function<void(unsigned int)> on_mode_changed;

    std::vector<DeviceFieldInfo> get_device_fields() override;
    std::vector<DeviceCommandInfo> get_device_commands() override;
    bool get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out) override;
    emulator::Result send_command(const std::string &command, const std::string &parameters) override;
};

ComputerDevice * create_tape_recorder(InterfaceManager *im, EmulatorConfigDevice *cd);
