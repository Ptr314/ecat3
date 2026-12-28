// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: bus cycle timing of the К1801ВМ1 and К1801ВМ2 (timing = vm1, vm2)

#pragma once

#include <cstdint>

struct BusReply;
class WaitSource;

// The 1801VM1 runs one bus cycle at a time, and what it does between two of
// them is fixed by its microprogram: the next SYNC comes a fixed number of half
// clocks after the previous strobe was released, whatever the memory. A
// simulation of the reverse engineered chip (github 1801BM1/cpu11) gives these
// gaps for every instruction form, tools/bk-timing turns them into
// vm1_timing_table.inc. What the memory adds is the moment it replies: a
// static memory at once, the dynamic RAM of a БК only at the next point of the
// 1801ВП1-037 cycle it was asked early enough for (BusReply).
//
// A template covers everything after the instruction's own opcode fetch up to
// and including the prefetch of the next opcode. Some forms keep the
// microprogram busy after that prefetch: the next instruction starts that many
// half clocks (the form's tail) after the prefetch is released. It is added,
// not overlapped - a prefetch that waited for the 037 does not hide it, which
// is what makes a register instruction three windows long on a БК0011М.
//
// The 1801VM2 (timing = vm2, tools/vm2-timing, vm2_timing_table.inc) is timed
// the same way, with three differences. It fetches the word after its opcode
// first and only then goes for its data, so a template runs from that fetch up
// to the same fetch of the next instruction, and the fetches beyond the
// instruction's own words (the next opcode, a speculative one, a jump target)
// are steps of their own role, R_PREFETCH, wherever they fall. It divides CLC
// by two, so its table is in CLC clocks and it notices RPLY only on every
// other one, the edges its strobes come on. And a memory may reply through a
// WaitSource (the КЦГД video memory) instead of a BusReply.
//
// Time is absolute, in twelfths of a processor clock, so that the 037 cycle is
// a whole number of ticks at 3, 4 and 6 MHz (48, 64, 96).
class Vm1BusTiming
{
public:
    enum Chip : uint8_t { CHIP_VM1 = 0, CHIP_VM2 = 1 };
    enum Kind : uint8_t { K_READ = 0, K_WRITE = 1, K_RMW = 2 };
    // R_NONE: a cycle the emulator performs without a memory access (IAKO);
    // R_PREFETCH: ВМ2, a fetch beyond the instruction's own words
    enum Role : uint8_t { R_DATA = 0, R_STREAM = 1, R_NONE = 2, R_PREFETCH = 3 };
    struct Step {
        uint8_t kind;       // Kind
        uint8_t role;       // Role
        uint8_t gap;        // table units from the previous release to SYNC
        uint8_t strobe;     // table units from SYNC to DIN or DOUT
        uint8_t r2w;        // K_RMW: table units from the read release to DOUT;
                            // ВМ2 K_WRITE: DOUT anchor from s0; R_NONE: DIN to release
    };

    // Special forms, after the ones decoded from an opcode (see form_of())
    enum {
        F_DOUBLE = 0,                       // 12 operations x 16 x 16 operand kinds
        F_SINGLE = F_DOUBLE + 12 * 256,     // 28 operations x 16
        F_XOR    = F_SINGLE + 28 * 16,
        F_JMP    = F_XOR + 16,
        F_JSR    = F_JMP + 16,
        F_RTS    = F_JSR + 16,
        F_RTI, F_RTT, F_TRAP, F_MARK,
        F_CC_CLEAR,                         // NOP and CLx
        F_CC_SET,                           // SEx: the microprogram runs on after the prefetch
        F_BR_TAKEN, F_BR_NOT, F_SOB_TAKEN, F_SOB_NOT,
        F_INTERRUPT,                        // IRQ2, IRQ3, a trap to a fixed vector
        F_INTERRUPT_VIRQ,                   // with the IAKO cycle for the vector
        F_WAIT, F_RESET,
        F_COUNT
    };
    // The forms of the ВМ2 (form2_of()): the same, with MUL, DIV, ASH, ASHC
    // and a DIV that overflowed or divided by zero, 16 operand kinds each
    enum {
        F2_DOUBLE = 0,
        F2_SINGLE = F2_DOUBLE + 12 * 256,
        F2_EIS    = F2_SINGLE + 28 * 16,
        F2_XOR    = F2_EIS + 5 * 16,
        F2_JMP    = F2_XOR + 16,
        F2_JSR    = F2_JMP + 16,
        F2_RTS    = F2_JSR + 16,
        F2_RTI, F2_RTT, F2_TRAP, F2_MARK, F2_CC_CLEAR, F2_CC_SET,
        F2_BR_TAKEN, F2_BR_NOT, F2_SOB_TAKEN, F2_SOB_NOT,
        F2_INTERRUPT, F2_INTERRUPT_VIRQ, F2_WAIT, F2_RESET,
        F2_COUNT
    };
    // ВМ2: CLC clocks each step of an ASH or ASHC shift adds to the tail
    static const int VM2_SHIFT_CLOCKS = 4;
    // ВМ2: CLC clocks a bus timeout waits for RPLY before the trap through 004
    // (Alex_K's BR tests: TR4+RTI against BPT+RTI, 116-125 on both УК-НЦ
    // processors and both machines, in the clocks of each processor)
    static const int VM2_BUS_TIMEOUT = 118;
    // Batch VM2 model: the entire unanswered IAKO window, in CLC clocks.
    // 64 f1 periods; independent of the ordinary bus-error template's extra.
    static const int VM2_IAKO_TIMEOUT = 128;

    static const int TICKS_PER_CLOCK = 12;
    static const int TICKS_PER_HALF = 6;

    // One answered VM2 strobe. All four offsets are in ticks from m_start,
    // including the memory's data/RPLY point before CPU polling. A WaitSource
    // supplies that point only to whole CLC precision. Query it just once.
    struct Vm2Cycle {
        uint32_t strobe, data, poll, release;
    };
    Vm2Cycle cycle_vm2(uint32_t strobe, uint8_t kind, const BusReply *reply, WaitSource *wait,
                       unsigned int address, unsigned int flags = 0, unsigned int clocked = 0)
    {
        const uint32_t data = wait ? wait_vm2(strobe, kind, wait, address, flags, clocked)
                            : reply ? reply_vm2(strobe, kind, reply) : strobe;
        // The next polling edge of the strobe's own parity.
        const uint32_t edge = 2 * TICKS_PER_CLOCK;
        const uint32_t poll = strobe + (data - strobe + edge - 1) / edge * edge;
        return {strobe, data, poll, poll + (kind == K_READ ? VM2_RELEASE_READ : VM2_RELEASE_WRITE) * TICKS_PER_CLOCK};
    }

    // One resumable walk over a VM2 form. The batch path and the live bus
    // use exactly the same queue constraints and tail. Offsets from m_start.
    struct Vm2Plan {
        unsigned form = F2_COUNT, i = 0, n = 0;
        const Step *steps = nullptr;
        int64_t s0 = 0;
        uint32_t t = 0, sync = 0, strobe = 0, src_release = 0, reread_from = 0;
        bool data_read = false, data_free = true, prefetched = false;
        bool refetch = false, reread = false, after_src = false;
        bool pc_dest = false, pc_src = false, pc_dread = false;
        bool live_jump = false, live_overlap = false, after_write = false;
        uint8_t pc_restart = 0; // source data step after -(PC) or @-(PC)
        unsigned last_read = 0;
        // Only the role can differ from the immutable table entry.
        uint8_t role() const {
            if (pc_restart && !i) return R_PREFETCH; // discarded A+2
            if (form == F2_MARK && i == 1) return R_DATA;
            return steps[i].role;
        }
        Step step() const {
            Step s = steps[i];
            s.role = role();
            return s;
        }
        // prepare() depends only on the instruction form. start() binds
        // a fresh copy to the preceding release and microprogram tail.
        unsigned first_setup = 0;
        void prepare(unsigned f);
        void start(const Vm1BusTiming &bus, bool live) {
            if (!n) return;
            // A final DOUT or a still busy (PC) DIN can overlap decode.
            // A late write refetch consumes the overlap.
            after_write = live && ((bus.m_kind2 != K_READ && !(bus.m_flags2 & F2_REFETCH)) ||
                                   (bus.m_flags2 & F2_DECODED));
            const bool early = live ? after_write : (bus.m_flags2 & F2_PREV_DATA_FREE) != 0;
            // Microprogram readiness can precede the last release.
            s0 = (int64_t)bus.m_s0 - (int64_t)bus.m_start + (early ? 0 : first_setup);
        }
        void begin(const Vm1BusTiming &bus, unsigned f, bool live = false) {
            prepare(f);
            start(bus, live);
        }
        int64_t first_sync(const Vm1BusTiming &bus, const Step &s) const {
            const int64_t ready = s0 + (int64_t)s.gap * TICKS_PER_CLOCK;
            const int64_t free = bus.gap_vm2() * TICKS_PER_CLOCK;
            return ready > free ? ready : free;
        }
        void issue(const Vm1BusTiming &bus);
        void issue_fetch(const Vm1BusTiming &bus, const Step &s) {
            // Later plain reads use just the table gap. Leave any
            // overlap or special target timing to the full issue().
            if (after_src || s.kind != K_READ) return issue(bus);
            if (!i) sync = (uint32_t)first_sync(bus, s);
            else if (!live_jump && !live_overlap && form != F2_SOB_TAKEN && form != F2_MARK)
                sync = t + s.gap * TICKS_PER_CLOCK;
            else return issue(bus);
            strobe = sync + s.strobe * TICKS_PER_CLOCK;
        }
        void retire_fetch(unsigned role) {
            if (role == R_PREFETCH) prefetched = true;
            ++i;
        }
        // Caller sets t to the actual release (both halves for DATIO).
        // Returns the gap to a compulsory extra read, or zero.
        unsigned retire(unsigned address, unsigned prefetch_address);
        void internal(bool iako_timeout);
        int finish(Vm1BusTiming &bus, unsigned extra_tail);
    };
    static const unsigned VM2_REFETCH_GAP = 17, VM2_REFETCH_GAP2 = 3;
    // First SYNC offset for a pipeline refill or an untemplated transfer.
    uint32_t serial_sync_vm2() const;

    explicit Vm1BusTiming(unsigned int clock_hz, Chip chip = CHIP_VM1);

    // One bus access as the emulator performed it. Whether a read and the
    // write after it are one read-modify-write cycle is the template's to say:
    // MOV (R1),@0(R1) reads a pointer from where it then writes, in two cycles
    // byte: a byte write, which a WaitSource may time apart (wait_cycle)
    void record(unsigned int address, bool write, bool stream, const BusReply * reply, WaitSource * wait = nullptr,
                bool byte = false)
    {
        if (m_count < MAX_ACCESSES) {
            Access & a = m_acc[m_count++];
            a.address = address;
            a.kind = write ? K_WRITE : K_READ;
            a.role = stream ? R_STREAM : R_DATA;
            a.byte = byte;
            a.reply = reply;
            a.wait = wait;
        }
    }
    // The release finish() left belongs to an instruction before this one:
    // a WAIT after an untimed instruction must not poll from it
    void discard() { m_count = 0; m_write_at = -1; m_release = 0; m_release_tail = 0; m_poll_age = 0; }
    // An instruction that ended in a trap is timed by the trap template: its
    // own data cycles are dropped and only the last n, the trap's pushes and
    // vector reads, are kept (the opcode stays, finish() skips it)
    void keep_last_data(unsigned int n)
    {
        unsigned int data = 0;
        for (unsigned int i = 0; i < m_count; i++)
            if (m_acc[i].role == R_DATA) data++;
        unsigned int skip = (data > n) ? data - n : 0;
        unsigned int out = 0;
        for (unsigned int i = 0; i < m_count; i++) {
            if (m_acc[i].role == R_DATA && skip != 0) { skip--; continue; }
            m_acc[out++] = m_acc[i];
        }
        m_count = out;
    }
    // A form without a template ran instead of the one a refetch was due
    // for: the refetch must not fall on whatever timed form comes next
    void drop_refetch() { m_flags2 &= (uint8_t)~F2_REFETCH; }

    // Times an executed form: the accesses recorded since the last finish(),
    // and the memory the next opcode will be prefetched from (at
    // prefetch_address). skip_opcode drops the first instruction stream
    // access, the opcode fetch, which the previous template already placed as
    // its prefetch. extra_tail: table units the form runs on beyond its
    // template (the steps of an ASH). Returns the processor clocks elapsed,
    // or -1 when the table has no template for the form (the caller falls
    // back to its own count)
    int finish(unsigned int form, const BusReply * prefetch_reply, bool skip_opcode,
               WaitSource * prefetch_wait = nullptr, unsigned int prefetch_address = 0,
               unsigned int extra_tail = 0, bool iako_timeout = false);

    // Time that passes without the bus: WAIT, a DMA hold, a processor held in
    // reset. Moves the chain along so no step is placed in the past
    void idle(unsigned int clocks);

    // taken: the condition of a branch or SOB held. The chip spends the same
    // on a branch taken and not taken, and on SOB looping and falling out:
    // the table has one template for both, and taken changes nothing today
    static unsigned int form_of(uint16_t command, bool taken);
    // The ВМ2 form; div_v: a DIV that ended with V set
    static unsigned int form2_of(uint16_t command, bool taken, bool div_v);

    // The template of a form, for the self test: its steps, 0 when the table
    // has none
    static unsigned int steps_of(unsigned int form, const Step ** steps);
    static unsigned int steps2_of(unsigned int form, const Step ** steps);
    static unsigned int tail2_of(unsigned int form);

    // Clocks from the start of the instruction finish() timed last (the point
    // the devices were clocked to) to the DOUT of its last data write, -1 when
    // it wrote nothing or went by the legacy count: when a register it wrote,
    // such as the palette of the БК0011М, changed on the bus
    int m_write_at = -1;
    unsigned m_poll_age = 0; // clocks between the interrupt sample and instruction end

    // WAIT as the chip runs it (tb_bab.v of tools/bk-timing, interrupt swept
    // over 12 clocks after JMP, BR, MTPS, CLR, INC, SWAB, SEC and NOP): it
    // polls its interrupt inputs every 3 clocks, the first poll 3 half clocks
    // after the release of the WAIT fetch, 5 when the instruction before had a
    // tail. A request is seen by a poll at least half a clock after it, and
    // the first DOUT of the entry comes 7 clocks after that poll.
    // wait_begun() anchors the polls when WAIT runs, wait_interrupted() starts
    // the interrupt entry that ends it there
    void wait_begun();
    void wait_interrupted();
    uint64_t m_wait_poll = 0;   // saved: the first poll of the WAIT idling now, 0 none

    // A discarded pipeline has no pending refetch or inter-form overlap.
    void restart_vm2(uint64_t release) {
        m_s0 = m_start = release;
        m_flags2 = F2_PREV_DATA_FREE;
        m_kind2 = K_READ;
        m_phase_window = 0;
    }

    // After m_start was set from outside (a restored snapshot)
    void state_restored() { m_phase_window = 0; m_count = 0; }

    // Saved state: the phase of the chain against the 037 cycle
    uint64_t m_now = 0;         // ticks already returned as clocks
    uint64_t m_start = 0;       // when the next instruction may start (ВМ2: the last release)
    uint64_t m_s0 = 0;          // ВМ2: where the next instruction's microprogram starts
    uint8_t m_kind2 = 0;        // ВМ2: the kind of the last cycle released
    uint8_t m_flags2 = 0;       // ВМ2: F2_* of the last form
    // F2_REFETCH: the last form wrote the word it had already fetched as the
    // next opcode, and the next instruction fetches it again
    enum { F2_LAST_DATA_READ = 1, F2_PREV_DATA_FREE = 2, F2_REFETCH = 4,
           F2_DECODED = 8, F2_BUFFER_FULL = 16 };

private:
    enum { MAX_ACCESSES = 16 };
    struct Access {
        unsigned int address;
        uint8_t kind;
        uint8_t role;
        bool byte;
        const BusReply * reply;
        WaitSource * wait;
    };
    Access m_acc[MAX_ACCESSES];
    unsigned int m_count = 0;

    Chip m_chip;

    // BusReply in ticks of this processor, converted on first use
    struct ReplyTicks {
        const BusReply * reply = nullptr;
        uint32_t window, setup_read, setup_write, setup_rmw, delay, rmw_extra, read_extra;
        uint32_t shift;     // window less the phase of the points, mod window
        unsigned int phase_ns;  // the BusReply::phase_ns shift was worked out for
    };
    ReplyTicks m_conv[4];
    unsigned int m_clock_hz;
    ReplyTicks * ticks_of(const BusReply * reply);

    // Moment the processor sees RPLY for a strobe at t, both counted from
    // m_start: a whole instruction fits 32 bits easily
    uint32_t reply_time(uint32_t strobe, uint8_t kind, bool rmw_write, const BusReply * reply);
    // Minimum from release to the next SYNC, in CLC. A final data
    // read needs extra time to pass the operand to the microprogram.
    enum { VM2_READ_GAP = 3, VM2_WRITE_GAP = 4, VM2_GAP_AFTER_DATA = 7 };
    int gap_vm2() const {
        return (m_flags2 & F2_LAST_DATA_READ) ? VM2_GAP_AFTER_DATA :
               m_kind2 == K_READ ? VM2_READ_GAP : VM2_WRITE_GAP;
    }
    // VM2: from the poll to the release, CLC.
    static const int VM2_RELEASE_READ = 4;
    static const int VM2_RELEASE_WRITE = 3;
    uint32_t reply_vm2(uint32_t strobe, uint8_t kind, const BusReply *reply);
    uint32_t wait_vm2(uint32_t strobe, uint8_t kind, WaitSource *wait,
                      unsigned int address, unsigned int flags, unsigned int clocked);
    uint32_t release_vm2(uint32_t strobe, uint8_t kind, const BusReply * reply, WaitSource * wait,
                         unsigned int address, unsigned int flags = 0)
        { return cycle_vm2(strobe, kind, reply, wait, address, flags).release; }
    // ВМ2: m_start on the edges the chip releases its strobes on
    void align_vm2();

    // m_start modulo the window of the memory that answered last: the one
    // 64-bit division an instruction would otherwise need per slow cycle
    uint32_t m_phase_window = 0;    // 0: not known, work it out
    uint32_t m_phase = 0;
    uint32_t phase_of_start(uint32_t window);

public:
    // Saved state: the release of the last prefetch finish() placed, and the
    // tail of its form: where a WAIT fetched by it begins to poll. 0 when the
    // last instruction went by the legacy count (discard())
    uint64_t m_release = 0;
    uint8_t m_release_tail = 0;
};
