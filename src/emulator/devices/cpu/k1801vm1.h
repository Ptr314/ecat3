// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2025 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: К1801ВМ1 / К1801ВМ2 / КМ1801ВМ3 emulator interface class

#pragma once

#include "emulator/core.h"
#include "pdp11core.h"
#include "vm1_timing.h"

class k1801vm1;

// Library wrapper
class K1801VM1Core: public pdp11core
{
private:
    k1801vm1 * emulator_device;

    // Под старыми формулами (timing = legacy) каждый цикл шины стоит tn =
    // reply_delay. Память, которая отвечает в своё время (параметр wait,
    // WaitSource), называет время ответа сама; разница с tn копится здесь.
    // Где в команде идёт цикл, формулы не знают: место считается сложением
    // циклов шины, внутренняя работа процессора в него не входит
    void bus_cycle(uint32_t address, bool write);

public:
    unsigned int bus_offset = 0;    // тактов от начала команды до текущего цикла
    int bus_extra = 0;              // сколько память добавила к tn за команду

    K1801VM1Core(k1801vm1 * emulator_device, int family_type);
    unsigned legacy_fetch_clocks() const { return C_DATI; }
    virtual uint16_t read_word(uint32_t address) override;
    virtual void write_word(uint32_t address, uint16_t value) override;
    virtual uint8_t read_byte(uint32_t address) override;
    virtual void write_byte(uint32_t address, uint8_t value) override;
    // Ядро сообщает о входе в пультовый режим и выходе из него, устройство
    // поднимает линию наружу
    virtual void on_halt_mode(bool state) override;
    virtual void on_virq_ack(uint16_t vector) override;
    virtual void on_bus_init() override;
    void on_fis_entry() override;
    bool trace_jsr_link() const override;
    bool accept_reset();
    unsigned evnt() const { return is_irq2 ? 1 : 0; }
    bool waiting_request() const {
        return ((m_bus_poll & 8) && !context.halt_mode) ||
               ((m_bus_poll & 7) && !(context.PSW & PDP11::F_MASK));
    }
    bool sampled_request() const {
        if (m_no_poll || m_step_pending) return false;
        return ((m_bus_poll & 8) && vm2_sel() && !context.halt_mode) ||
               ((m_bus_poll & 7) && !(context.PSW & PDP11::F_MASK));
    }
    uint8_t pins(unsigned event) const {
        return 16 | (halt_pin ? 8 : 0) | (is_virq ? 4 : 0) | (is_irq3 ? 2 : 0) | event;
    }
    void sample_pins(unsigned event) { m_bus_poll = pins(event); }
    void clear_evnt() { is_irq2 = false; }
    void cancel_reset() { m_no_poll = false; }
    virtual void on_trap(unsigned int vector, uint16_t pc) override;
};

// Emulator device
class k1801vm1 : public CPU
{
private:
    // The last bus timeout, for scripts hunting holes in a memory map
    unsigned int m_timeouts = 0;
    int m_family = 0;
    unsigned int m_timeout_address = 0;
    unsigned int m_timeout_pc = 0;
    // Запросы на ~irq2 (EVNT), взятые или нет: проверка, что сетевой таймер
    // доходит до процессора
    unsigned int m_irq2_edges = 0;
    // Фронты ~aclo: сколько раз линию прижали и отпустили
    unsigned int m_aclo_asserts = 0;
    unsigned int m_aclo_releases = 0;

    Interface i_virq;               // vectored interrupt request
    Interface i_vector;             // vector supplied by the requesting device
    Interface i_irq2;               // request with the fixed vector 0100
    Interface i_irq3;               // request with the fixed vector 0270
    Interface i_halt;               // console (halt mode) request
    // Power-fail line. While it is asserted the processor is held in reset and
    // executes nothing; releasing it (with ~aclo inactive, otherwise when
    // ~aclo goes too) starts the processor over. On the УК-НЦ the peripheral processor drives this line (bit 5 of
    // its register 177716), which is how the machine brings the central
    // processor up - the ROM it boots from is on the peripheral side.
    Interface i_dclo;

    // Линия аварии сети. Её появление при работающем процессоре - прерывание
    // по вектору 024, и оно старше всех остальных; снятие - пуск после сброса.
    // У УК-НЦ линией управляет периферийный процессор разрядом 15 регистра
    // 177716: ноль прижимает линию, единица отпускает. Резидент винчестера так
    // и сообщает центральному процессору об окончании переноса - подставляет
    // свой адрес в вектор 024 и прижимает линию на мгновение
    Interface i_aclo;

    // Процессор в пультовом режиме. У машин, где от режима зависит карта
    // памяти (УК-НЦ: в пультовом все 64 КБ - ОЗУ, в обычном верхние 8 КБ -
    // страница ввода-вывода), эта линия заводится на ~config диспетчера
    Interface i_halt_mode;

    // Подтверждение векторного прерывания (IAKO): на мгновение показывает
    // взятый вектор и возвращается в ноль. Устройство, чей это вектор, снимает
    // свой запрос. Не подключённая линия ничего не стоит
    Interface i_iako;

    // INIT на магистрали: импульс 1-0 по команде RESET. Устройства, которые
    // к нему подключены (~init), сбрасывают свои регистры
    Interface i_init;

    // True while ~dclo holds the processor down
    bool m_held_in_reset = false;
    bool m_dclo_active = false;     // линия ~dclo сейчас активна

    // True while ~aclo is asserted; the interrupt comes when it is asserted,
    // its release starts a processor held after ~dclo
    bool m_aclo_active = false;

    friend class K1801VM1Core;
    K1801VM1Core * core;
    static const unsigned VM2_HALT_ENTRY = 90, VM2_FIS_ENTRY = 110;
    bool m_bus_sync = false;
    bool m_evnt_armed = true;
    struct Fetch {
        bool hold_cpc = false;
        uint8_t early_poll = 0; // next decode overlaps DOUT
        unsigned address = 0, word = 0, buffered = 0; // bit 16 marks a second ready word
        bool valid = false, halt = false, timeout = false, abort_sel = false;
        uint8_t init_delay = 0; // CLC from delayed (PC) reread release to pending INIT
    } m_opcode;
    uint64_t m_reset_fall = 0; // absolute INIT release when RESET overlaps the preceding transfer
    // Transient between execute() and finish_live(). No callbacks or pointers
    // survive an instruction boundary.
    struct Live {
        Vm1BusTiming::Vm2Plan plan;
        Fetch stream[4];
        unsigned count = 0, next = 0, pc = 0, clocked = 0;
        unsigned buffered = 0, evnt = 0;
        unsigned sel_ready = 0;
        bool abort_sel = false, hold_cpc = false;
        bool evnt_sampled = false;
        unsigned repeat = 0; // stream positions that read the same literal again
        uint64_t origin = 0;
        unsigned init_edge = 0, init_width = 0, poll_at = 0;
        bool decoded = false, fault = false, standalone = false;
        bool console_entry = false, reset_fault = false;
    } live;
    unsigned m_bus_reads = 0, m_bus_writes = 0;
    unsigned live_access(unsigned address, unsigned width, bool write, unsigned value,
                         bool stream, bool continuation);
    // The key is the fetched opcode after console translation, never
    // its address. No memory contents or bus state survive in a plan.
    struct LiveForm {
        Vm1BusTiming::Vm2Plan plan;
        unsigned repeat = 0;
        unsigned opcode = 0x10000;
        void prepare(unsigned form);
    };
    static const unsigned LIVE_FORMS = 512;
    std::vector<LiveForm> m_live_forms;
    void live_begin(const LiveForm &form);
    void live_begin(unsigned form);
    void live_refetch();
    void live_clock_to(unsigned clocks);
    void live_stream(const Fetch &f);
    void live_trap(unsigned vector);
    void live_irq_sel();
    void live_read_sel(unsigned gap, unsigned width);
    void live_discard_fetch();
    void live_init_to(unsigned offset);
    void live_trace_sel(unsigned gap, unsigned width);
    void live_console_entry(bool fis);
    void live_prefix(bool finish, bool one_word = false);
    void live_repeat_fetch();
    void live_retire(unsigned address);
    void live_internal();
    void live_fault();
    void live_advance(unsigned offset);
    void live_clock(unsigned offset);
    template<bool write, bool from_plan = false>
    unsigned live_cycle(unsigned address, unsigned width, unsigned value,
                        bool continuation, unsigned role, bool speculative = false);
    template<bool from_plan>
    void live_fetch_into(Fetch &dest, unsigned address, unsigned role);
    Fetch live_fetch(unsigned address, unsigned role);
    bool live_trace_transfer();
    bool live_tail();
    unsigned finish_live(unsigned legacy);
    static uint16_t vm2_console_form(uint16_t w);
    BusObserver *m_bus_observer = nullptr;

    // timing = vm1: bus cycles timed from a simulation of the chip, see
    // vm1_timing.h. Null for the old formulas (timing = legacy), which the
    // УК-НЦ keeps, and for timing = vm3
    Vm1BusTiming * m_timing = nullptr;
    bool m_timing_vm2 = false;      // timing = vm2: the tables of the КМ1801ВМ2
    unsigned int timed_cycles(unsigned int legacy);
    unsigned int timed_cycles_vm2(unsigned int legacy, uint16_t pc);
    // timing = vm3: КМ1801ВМ3, время команды по её форме при ответе памяти
    // через reply_clocks тактов (vm3_timing_table.inc, tools/vm3-timing). Цепочки циклов,
    // как у ВМ1 и ВМ2, нет: вся память ДВК-4 - одна динамическая память
    // КР1801ВП1-119, и одной задержки ответа на всё хватает
    bool m_timing_vm3 = false;
    unsigned int m_reply_clocks = 4;
    unsigned int vm3_cycles(unsigned int legacy);

    virtual void interface_callback(unsigned int callback_id, unsigned int new_value, unsigned int old_value) override;

public:
    k1801vm1(InterfaceManager *im, EmulatorConfigDevice *cd, int family_type);
    virtual ~k1801vm1();

    virtual emulator::Result load_config(SystemData *sd) override;
    virtual void reset(bool cold) override;
    virtual unsigned int execute() override;
    // execute() lets the cycles of a processor held by ~dclo go before it
    // looks at the debugger's stop
    bool frozen() const override { return !m_held_in_reset && m_debug == DEBUG_STOPPED; }

    void save_state(StateWriter &w) override;
    emulator::Result load_state(const StateReader &r) override;

    // Byte access, used by the debugger and the disassembler
    virtual unsigned int read_mem(unsigned int address) override;
    virtual void write_mem(unsigned int address, unsigned int data) override;

    // Word access, the native width of the bus
    unsigned int read_mem_word(unsigned int address);
    void write_mem_word(unsigned int address, unsigned int data);

    // True when nothing answered the last access. On the МПИ bus that is a
    // timeout, and the processor turns it into a trap through vector 4.
    bool bus_timeout();
    void bus_address(unsigned int address, bool write, unsigned int width, bool continuation);
    void bus_complete(unsigned int address, bool write, unsigned int width, unsigned int data);
    // What answered the last access, for the timing model
    Vm1BusTiming * timing() { return m_timing; }
    const BusReply * last_reply() { return (mm->last_device != nullptr) ? mm->last_device->bus_reply : nullptr; }
    // A device without a wait of its own answers with the mapper's: on the
    // УК-НЦ every register and the ROM of the peripheral processor reply
    // through the video controller, while the channels it shares with the
    // central processor answer that one at once
    WaitSource * wait_of(AddressableDevice * d)
    {
        if (d == nullptr || d->wait_source != nullptr) return (d != nullptr) ? d->wait_source : nullptr;
        //A bus-timing device keeps its own reply
        return (d->bus_reply != nullptr) ? nullptr : mm->wait_source;
    }
    WaitSource * last_wait() { return wait_of(mm->last_device); }
    // The console mode before the last instruction: a bus timeout in it goes
    // to SEL+004 without a trap frame, whatever mode the vector then sets
    bool m_halt_before = false;
    void note_timeout(unsigned int address);
    //Memory management of the ВМ3 and the F-11 in the debugger's register list
    std::vector<std::string> mmu_register_names() const;
    int mmu_word(const std::string &name, bool &is_current) const;
    void set_mmu_register(const std::string &name, unsigned int value);
    void set_halt_mode(bool state);
    void virq_acknowledged(unsigned int vector);
    void bus_init();

    std::vector<DeviceFieldInfo> get_device_fields() override;
    bool get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out) override;

    virtual std::vector<std::pair<std::string, std::string>> get_registers() override;
    virtual std::vector<std::pair<std::string, std::string>> get_flags() override;
    virtual unsigned int get_pc() override;
    int last_write_clocks() const override { return (m_timing != nullptr) ? m_timing->m_write_at : -1; }
    virtual unsigned int get_command() override;
    unsigned int debug_space() const override { return 0x10000; }
    MemoryMapper * direct_mapper() const override { return core->is_vm3() ? nullptr : mm; }
    unsigned int peek_mem(unsigned int address) override;
    bool poke_mem(unsigned int address, unsigned int value) override;
    bool mem_writable(unsigned int address) override;
    virtual DisAsm * create_disasm(const std::string &data_path, emulator::Result &res) override;

    virtual void set_context_value(const std::string &name, unsigned int value) override;
    std::vector<std::string> get_context_names() override;
    std::vector<CpuRegister> get_register_values() override;
    bool set_flag(const std::string &name, bool value) override;
    bool get_sp(unsigned int &sp) override;
    bool stack_address(int i, unsigned int &address) override;
    bool waiting() override;
    unsigned int register_radix() const override { return 8; }
    bool reports_traps() const override { return true; }
    std::vector<unsigned int> get_history() override;
};

ComputerDevice * create_k1801vm1(InterfaceManager *im, EmulatorConfigDevice *cd);
ComputerDevice * create_k1801vm2(InterfaceManager *im, EmulatorConfigDevice *cd);
ComputerDevice * create_k1801vm3(InterfaceManager *im, EmulatorConfigDevice *cd);
ComputerDevice * create_km1811vm1(InterfaceManager *im, EmulatorConfigDevice *cd);
