# Processor and bus timing

<!-- Moved out of CLAUDE.md; CLAUDE.md keeps the short rules and links here. Keep facts in one place: update this file, not a copy in CLAUDE.md. -->

## К1801ВМ1 bus timing (`timing = vm1`)

The БК machines time every bus cycle of the processor; the ДВК-3 keeps the old formulas (`timing = legacy`, `reply_delay`), and nothing of the new path runs for it - `k1801vm1::m_timing` is null. `tools/bk-timing/README.md` has how the numbers were obtained and how to rebuild them.

- **The microprogram fixes the gaps, the memory fixes the replies.** The next SYNC comes a fixed number of half clocks after the previous strobe was released, whatever the memory; the strobe is released 3 half clocks after RPLY. `vm1_timing_table.inc` holds these gaps for every form (operation x source x destination addressing, PC modes apart, interrupt entries), taken from a simulation of the reverse engineered chip. It is generated - edit `tools/bk-timing`, not the file.
- **A template runs from the release of the instruction's own opcode fetch to the prefetch of the next opcode**, which is its last step. The emulator does not perform that prefetch: `MemoryMapper::peek_read_device()` answers which memory it would reach, without side effects. The tail of a form (the microprogram still busy after the prefetch) is generally added to the prefetch release. For the condition-code instructions with synchronised RPLY, a stalled prefetch overlaps one clock of the two-clock tail (PHASE probe 48).
- **Accesses are matched to steps by role, in order**: the instruction stream (opcode, index, `#n`, `@#a` - `pdp11core::m_stream`, set by `read_stream()`) and data separately; the chip and the emulator agree on the order within each, not on how they interleave. Whether a read and the following write of one address are one read-modify-write cycle is the template's call, not the address's: `MOV (R1),@0(R1)` reads its pointer from where it then writes, in two cycles.
- **A memory without windows answers as fast as the chip allows**; `rmw_extra` and `read_extra` add half clocks to the write half of a read-modify-write and to a read (the AZBK's SDRAM behind its FPGA: a read is a clock late, a write is posted).
- **A memory answers through a `bus-timing` device** its `bus_timing` parameter names; one per controller, and every device the processor can see answering must name it - on the БК0011М that includes the `page-mapper` windows, since `MemoryMapper::last_device` is the window, not the page behind it. The parameter is not called `bus`: `ay8910` already has one.
- **Time is absolute, in 1/12 of a clock** (so the 037 period is 48/64/96 ticks at 3/4/6 MHz), and the phase against the 037 is part of the saved state (`timing_now/start/release`). On the БК0011М the same instruction takes different times by phase, and the measured averages are fractional; a per-form average would lose exactly that.
- **PC as a register operand throws a prefetch away**: OP1 PC, OP2 Rs,Rd and ss,PC with PC among the registers read the word after the instruction (`R_PREFETCH`, answered by the memory the instruction lies in) and then fetch the next opcode anew; OP2 PC,memory does not. These forms are simulated (`gen_all.py`, every copy writes the next address into PC) - borrowed from the Rn form, MOV (SP)+,PC ran a quarter faster than RTS PC, while on the machine the two are equal (`timing-bk0011m-smk-pc`, the POP_vs_RET test). The ВМ2 pays the extra fetch only for a write into PC (MOV (R)+,PC = RTS PC there), not for reading it (`tools/vm2-timing/README.md`)
- **The processor's own registers (0177700-0177717: 177714 and 177716 of the БК too) answer a write at once**: the chip raises RPLY in the half clock of DOUT and releases the strobe 3 half clocks later, a clock earlier than a static memory does (`vm1_qbus.v`, `pin_rply_out = sel_in | sel_out`); reads take the same time as from a static memory. With the code in the 037 RAM that clock decides whether the next fetch catches the same window: MOV #n,(R0); MOVB (R1)+,(R0); SOB with R0 = 177714 is 18 windows, not 20 (`timing-bk0011m-own-regs`). Taken as a static memory, a music handler with 26 writes into the AY port ran 140 clocks (half a line) long, and the palette changes of the demo after it landed mid line (`docs-external/BK/BK-0011M-smk512-2026-10-18-22-48-14.ecats.zip`). Found by running the demo's own handler on the bench (VM1 + gate 037, IRQ2 from the raster): elsewhere along its 40000 clocks the emulator stays within a few clocks of it
- **Anything without a template** - an instruction that ended in a trap, JMP/JSR to a register, WAIT, RESET - keeps the legacy count and only moves the chain along (`Vm1BusTiming::idle()`), as does time without the bus (`hold()`, a processor held by `~dclo`).
- **The Verilog bench is exact on static memory only.** With the ВП1-037 it needs the flip-flop both БК put on the RPLY input (`RSYNC = 1` in `tools/bk-timing/tb_bk.v`), and even then it stays 1-3 windows fast on part of the forms at 3 and 4 MHz. That is why the `bus-timing` numbers are fitted to the measurements of real machines, not taken from the bench: they are a chain-model equivalent that includes the flip-flop, not a description of the chip.
- **WAIT polls like the chip** (tb_bab.v, interrupt swept over 12 clocks after JMP, BR, MTPS, CLR, INC, SWAB, SEC, NOP): every 3 clocks, the first poll 3 half clocks after the release of the WAIT fetch, 5 after an instruction with a tail; a request is seen by a poll at least half a clock after it, and the entry's first DOUT is 7 clocks after that poll (`Vm1BusTiming::wait_begun()`/`wait_interrupted()`, the anchor saved as `timing_wait_poll`). The idle steps of 8 clocks end on the next device event (`ComputerDevice::clocks_to_event()`, RasterDisplay's line start, sampling point and sync end), so a frame interrupt is not seen up to a step late. Before, Babylona's calibration and picture, the same code entering WAIT at different moments, drew the palette up to 10 clocks apart. On RAM the entry's pushes wait for a 037 window, so the 1-2 clocks of the poll rarely move anything after.
- **The power-on phase is `phase_offset` + `phase` × `phase_step` ns of `bus-timing`**: it moves the 037 points against the processor's time 0 (`ReplyTicks::shift`). Neither the CPU clock divider nor the 037 window counter has a reset, so a real machine draws the phase at power-on. БК0010: CPU ТИ/4 and the 037 counter on the same 6 MHz edge, two classes on hardware (prcoder-1/bk0010-emulator, both XOP2 tables of one БК0010-01). The chain model rounds RPLY to half clocks, so a shift by a 6 MHz period (6 ticks) changes nothing; the classes come out at shifts 2 and 3-4 ticks (64/64 each), and shifts 5, 0, 1 are Manwe's machine the numbers were fitted to (`phase_step = _28`, one tick). That БК0010-01 also has a read-modify-write no dearer than a write: with `setup_rmw = _400` and `phase = 3` its 45com-lo photo matches 45/45 (`timing-bk0010-phase`). БК0011М: CPU ТИ/3 and 037 ТИ/2, three variants a ТИ (4 ticks, `phase_step = _83`) apart, from 28 ticks (`phase_offset = _583`: by the RTL RASEL rises in the middle of PC=4, 750 ns into the word; the 037 raster and the emulator's beam both start at 0). The 64-tick window is not a multiple of a clock. Its three alignments give the same steady-state instruction timings and different times against the beam. The frame interrupt itself (BKDisplay, sheet 1 of docs-external/BK/Bk-0011m-sch.pdf): a detector of missing WTI strobes, D28 (К555ИЕ5) cleared by WTI with CLC, its first stage set and copied into D3:B (К555ТМ2) on the rising edge of SYNCO, the 037's composite sync, which ends the horizontal pulse 68 CLKIN into the line (va_037.v), so the request rises on the first service line; then through D21 to the register D11 (К555ТМ9) that the processor's clock latches for every interrupt input, and the ВМ1 samples it on the next edge (on the RTL bench an input that changes 15 ns after the edge is a clock late). That is 47 clocks into line 257, 3 more than the 44 used before (67 CLKIN, no latch). On the БК0011М, phase 1 is the default for both Babylona and ray-auto. `phase = random` draws one of `phases` at every cold reset (`BusTiming::reset`), keeps it over a soft one and saves it in the state; `Vm1BusTiming::reply_time()` re-derives `ReplyTicks::shift` when `BusReply::phase_ns` changes. A test cannot use it: the draw comes from `getRandomNumber()`.
- **БК0011М, синхронизация RPLY и IRQ2**. В конфигурации `sync_reply = 1` триггер даёт один фронт за такт. При запасе DOUT 333 нс сохраняются замеры одиночных форм, а пары DEC R0 / BNE и INC R0 / BR идут по 32 такта. БОС и 177660–177664 имеют `read_extra = 1`. При прохождении кадрового импульса через мультиплексор `InterfaceManager::event_age` хранит число тактов от фронта до конца шага. Если опрос уже прошёл, процессор принимает запрос после следующей команды. Защёлка `irq2_late` входит в снимок. Для WAIT по-прежнему используется точка события. Оценки опроса, данные замеров и оставшееся отклонение в фазе 2 описаны в [tools/bk-timing](../../tools/bk-timing/README.md).
- `tests/scripts/timing-bk0010.ecat` / `timing-bk0011m.ecat` run Manwe's speed tests (`tests/files/bk-timing`) and must show the numbers of the real machines; `tests/check_tables.py` checks every generated template, including the final prefetch. `tests/check_headless.py` measures three zero-wait forms by subtracting the two `timing_now` snapshot values (12 ticks per clock). `eCat3-selftest` calls the compiled form decoder for every opcode.

## КМ1801ВМ2 bus timing (`timing = vm2`)

The КЦГД processor and both УК-НЦ processors are timed like the БК (`Vm1BusTiming` with `CHIP_VM2`, table `vm2_timing_table.inc` from `tools/vm2-timing`, whose README has the method and the numbers). The ДВК-3 stays `legacy`: its memory needs a reply model of its own first.

- **The ВМ2 halves CLC** (`vm2/hdl/org`: `f1 <= ~f2` on the falling CLC); the synchronous model is clocked by f1 itself, so its half clock is one CLC and the table is in CLC clocks. CLCO is `~f1`. A bench fed CLC instead of f1 runs twice too fast - that is how the first measurement went wrong.
- **It fetches the word after its opcode before its data**: a template runs from the fetch of A+2 to the same fetch of the next executed instruction, and fetches beyond the instruction's own words are steps of role `R_PREFETCH`, placed wherever the chip puts them (device by `peek_read_device(pc)`). An interrupt entry replaces the next-opcode fetch instead of following it; the model does not tell, ~8 clocks per interrupt.
- **RPLY is noticed only on the edges the strobes come on** (every other CLC): a memory answering on the others (the КЦГД window) releases a clock later. `m_start` stays on an odd clock (`align_vm2()`), the КЦГД slot ends are even.
- **Two queues, bus and microprogram**: the tables are measured where the bus waits for nothing (after SEC, static memory); three rules take the rest - the instruction starts (s0) at the previous tail's end, counted from the previous release, or for a form without data cycles (SEC, MUL R, branches) from where a static memory would have released it; the first SYNC is not before the bus allows (3 after a read, 4 after a write); a write before any data read is not before s0 + its anchor (`r2w` of a write step). Validated against the chip on all forms: 3986/3986 in КЦГД video memory, 3976 with only the data there (firmware in ROM), 3968 on static memory, 3946 with only the code slow - the misses are 2 clocks an instruction where the microprogram starts during the previous instruction's last cycle, which templates taken after SEC cannot show
- **The 12-clock window of the КЦГД hides 2-clock errors**: validate a ВМ2 rule with mixed memories (`WINDOW=2/3` of `tb_vm2.v`), not only with everything slow
- **Validate on random mixes, not only on the forms**: repeats and "form; SEC" pairs never put a form that starts early after one that ends with a data read, and the model was right on all of them while 65 clocks off per 300-instruction mix (`gen_mix.py`). Two boundary rules came out of the mixes and are in `vm1_timing.cpp`: 7 clocks after a data read that ended the previous instruction, and a form with a first gap under 3 gets it only after a form without data cycles (else the whole instruction moves). With them: 16 clocks off on average. A per-step reference model (`fit.py`) fits the forms but does not generalise better: the instruction boundary carries hidden microprogram state - the exact way is the chip's own microprogram
- **RPLY on the bench comes 2 ns after the edge that made it**, as on the board (D30 and D19 after the slot end): a reply exactly on the f1 edge is taken a clock earlier and made the KC.SAV loop 96 clocks instead of 132
- **A request that comes up during an instruction is taken after the next one** (`pdp11core::m_irq_seen`, ВМ2 only, IRQ2/IRQ3/VIRQ): on the chip model a write that raises VIRQ or EVNT lets exactly one more instruction run before the entry. Patron's JSR test switches the channel transmitter interrupt on and expects the SOB after that write to run; taking it at once made the loop nest into itself with no count («Overrun», on the old timing as well) - now 797 loops a field against 853 and 848 on two boards
- **SOB that loops fetches its target 15 clocks after the DIN of its prefetch** (`VM2_SOB_TARGET`), not the table's 11 after its release: the microprogram decrements and works out the target while the prefetch waits. On static memory the two are the same; with the УК-НЦ ЦП memory the chip runs SOB R3,. in 28.5 clocks and the gap after the release gave 34 (the machines: 30-31.5). Found by putting the chip and `emu_model.py` side by side on the same memory: every TSSPD form, BR, Bxx and SEC agree within a clock, SOB was the one form that did not. **MARK reads its stack by the same rule** (SP = PC + 2n is worked out while the prefetch waits): 8 clocks slower than RTS R5 on static memory, as fast on the УК-НЦ (the chip on `tb_uknc.v` and Alex_K's CBR/PBR on both machines); the table's 11 after the release made it 7-8 clocks too slow. The table also has that read as a prefetch (MARK 0 reads the word right after it, the prefetch address), so `finish()` treats it as data
- **RESET takes about 1042 CLC between opcode fetches on the ВМ2** (chip model, IRQ.SAV on the УК-НЦ gives 153 RESETs in 20 ms, about 1060 clocks, UKNCBTL 1073). The batch path uses `C_RESET_VM2`. The synchronous path times INIT separately (104 CLC, 102 when overlapping a final DOUT).
- MUL and DIV take constant time (DIV with V set is its own form, `m_last_div_v`), ASH/ASHC 4 clocks a shift step on top (`m_last_shift`: left n - n, right n - n-1). `timing-vm2-static.ecat` checks five loops on static memory. `eCat3-selftest` exercises all opcode/branch/overflow combinations. In `tests/check_headless.py`, `test_vm2_iako_timing` varies the initial phase in temporary snapshots. At each of the 16 phases an unanswered IAKO takes 121 clocks longer than an answered one. `timing-dvk4-kcgd.ecat` runs them from the КЦГД video RAM and measures each batch of 24 iterations.

On the UKNC the batch path calls `Vm1BusTiming::finish` on both CPUs.
In speed optimised GNU builds the `flatten` attribute lets the compiler
inline the steps of `Vm2Plan` within that function. The live bus keeps
the same plan with separate calls around the actual transfer. Both
paths still use the generated step table and the selected wait source.

### Экспериментальный профиль Н1806ВМ2 (`timing = vm1806`)

Профиль доступен только у `1801vm2` с `bus_sync = 1`. Его выбирает
[тестовое расширение](../../tests/files/pk11-vm1806.ext) поверх `pk11-start.ext`.
В поставке ПК-11/16 остаётся `timing = vm2`. Для проверки выбора в сценарии
используйте `LOG cpu.vm1806` (1 у Н1806ВМ2, 0 у остальных профилей этого CPU).

В `k1801vm1::load_config` признак `core->vm1806` задаёт вариант кристалла.
Общий `m_timing_vm2` включает механизм шины ВМ2 для обоих профилей.
Оба профиля используют один интерпретатор, опрос прерываний в `vm2_bus.cpp`
и `Vm2Plan` с шаблонами КМ1801ВМ2 (`CHIP_VM2`, `vm2_timing_table.inc`).
Для [коротких команд](#vm1806-fetch),
[обращений к операндам](#vm1806-operands) и [переходов](#vm1806-control)
шаблон задаёт роли и порядок обменов. Время рассчитывается отдельно.
Порядок исполнения различается при [автодекременте PC](#pk11-bri-3f),
при записи в PC у [ASH](#vm1806-ash) и [MUL, DIV, ASHC](#vm1806-eis-pair)
и при записи в предвыбранную команду [без прерывания](#vm1806-refetch)
и [с прерыванием](#vm1806-pfi), а также при [входе в пульт и обработке прерываний](#vm1806-console).
Параметры ответчиков и SEL по-прежнему задаёт плата.

DCLO сбрасывает предвыборку и перезапускает расчёт фазы через `restart_vm2`.
Выбор кристалла сохраняется. При открытии снимка он заново определяется
из `@config`. Фаза и буфер восстанавливаются из обычных полей ВМ2 в `@state`.
Переход из HALT в USER с нулевым SEL проверяет `pk11-vm1806.ecat`,
продолжение без SEL на обоих профилях — `test_vm1806_profile` в `check_headless.py`.

<a id="vm1806-fetch"></a>
### Н1806ВМ2. Перекрытие выборки и исполнения

В `vm2_bus.cpp` функция `register_pace_1806` выделяет формы с одной
последовательной выборкой без обращений к операндам на шине. В трассах
`vm1806.v` с `tbw.cpp` у MOV R0,R0 и DEC R0 один шаг `go` в 4 CLC.
У команд изменения флагов, включая NOP, два шага (72 и 30 восьмеричные).
Второе слово может прийти до окончания этих шагов.

Для ряда таких команд обозначим приём текущего опкода через A, начало
команды через D (фронт `ir_stb` минус 1 CLC). На входе в ряд с пустым
буфером D = A. Время ниже дано в CLC.

* Запрос Wishbone следующего слова возникает в max(A + 3, D + 2).
  Первое ограничение даёт `since`. Второе учитывает уже выданный адрес
  предвыборки. В `live_prefix` для обращения к ответчику используется
  строб на 1 CLC позже запроса. Это соответствует варианту q = 1 T
  [стенда платы](#стенд-платы-н1806вм2-board1806py-и-tbboardcpp) с первым
  подшагом на p1. Электрическая задержка отдельно не установлена.
* В `live_cycle` ответчик выбирается обычным путём. Момент данных
  округляется вверх до CLC для приёма A′. При новой выборке опкода
  с пустым буфером и на последнем DIN у JMP действует то же правило.
  Расчёт запроса цели описан в разделе [переходов](#vm1806-control).
* В `live_tail` следующая граница D′ = max(A′, D + число шагов × 4).
  После команды `m_start` хранит A′, `m_now` и `m_s0` — D′. Разность
  D′ − A′ показывает, сколько времени слово уже готово. Эти поля и само
  слово входят в снимок. `live.fetch_ack` нужен только внутри команды.
  Это обычная предвыборка одного слова. Второе слово `fetch_buffered`
  при перезапуске чтения по PC учитывается отдельно.

В штатной DRAM после приёма на p6 новый DIN в ряду идёт на p14 и успевает
к ближайшему p3. Все три ряда дают 8 CLC на команду. При немедленном
ответе MOV и DEC дают 4 CLC, NOP — 8. В [регрессии](../../tests/scripts/timing-pk11-vm1806-fetch.ecat)
на границе ПЗУ и ОЗУ пары `m_now/m_start` после NOP, MOV, DEC равны
9/5, 13/12 и 19/19. За четыре последующих NOP проходит 32 CLC.
Начало отсчёта в eCat3 привязано к первой выборке, длительность
последовательности пуска до неё здесь не проверяется. Для EIS
и прерываний остаются шаблоны ВМ2. При входе из них
в короткий ряд исходная граница зависит от последнего обмена шаблона.

<a id="vm1806-operands"></a>
### Н1806ВМ2. Чтение, чистая запись и DATIO

`Operand1806` в `vm2_bus.cpp` рассчитывает время по ходу исполнения.
Момент `go` микрокоманды зависит от предыдущего шага (4 CLC), занятости
адресного регистра и готовности данных в Q. IA60 и IA15 вычисляют источник,
IA74 передаёт его при работе с приёмником в памяти. Для источника в регистре
вместо них используется IA24. IA50 и IA35 работают с адресом приёмника.
Первое чтение A+2 идёт параллельно. После слова расширения источника
IA55 или IA74 запрашивает следующее слово. Если у приёмника есть расширение,
последняя выборка опкода проходит через IA36 и IA76.

Пусть G — `go` адресной микрокоманды, A — приём предыдущего ответа.
По трассам `vm1806.v` и `tbw.cpp` запрос Wishbone возникает в более поздний
из двух моментов в таблице. Время в CLC. Для адреса из регистра `adr_x`
выдаётся на G+1, из АЛУ `adr_alu` на G+2. В задержку включён такт загрузки
счётчика `x_dly`.

| Обмен | По готовности адреса | По занятости шины |
|---|---|---|
| Чтение | G+4 из регистра, G+6 из АЛУ, G+8 из АЛУ при `imm_dst` | A+3 |
| Чистая запись | G+9 из регистра или при одновременной записи адреса в ACC, G+11 из АЛУ без ACC | A+9 |
| Запись DATIO | Данные готовы, адрес сохранён от DIN | A+5 |

Счётчик `since` уже равен 1 в строке ACK, а `gap` загружается числом 9.
Отсюда пороги 4 и 6 у `since` и девять полных интервалов до нуля у `gap`.
В расчёте для ответчика DIN и DOUT на 1 CLC позже запроса. Это допущение
совместимо с [моделью платы](#стенд-платы-н1806вм2-board1806py-и-tbboardcpp).
Сигналы на выводах кристалла этим способом не измерены.

Выбор устройства на SYNC, обращение на `cycle.data` и уведомление наблюдателя
остаются в общем `live_cycle`. Приём ответа округляется вверх до CLC.
MOV слова и CLR пишут без чтения приёмника. MOVB в память, CLRB и ADD
выполняют DATIO. Вторая половина не выдаёт нового адреса. При байтовом
источнике #X идут два DIN по адресу литерала.

На границе шага `m_start` хранит последний ACK, `m_s0` — готовность
следующей команды, `m_now` — большее из этих значений. После чтения данных
IA14 или IA54 заканчивается через 2 CLC от последнего `go`. После ранней
предвыборки декодирование может начаться до завершения DOUT. Запись
доводится до ответа в текущем шаге. В снимке достаточно прежних полей
времени, вида обмена и буфера. Сам `Operand1806` живёт внутри шага.

Установившееся время в ОЗУ для CMP R0,(R1) равно 16 CLC, для MOV R0,(R1),
CLR (R1) и ADD R0,(R1) — 24. Во всех 704 строках MOV, MOVB, ADD, CMP,
CMPB, TST, CLR, INC и INCB из первых 715 программ архива совпало время
середины ряда. В [регрессии](../../tests/scripts/timing-pk11-vm1806-operands.ecat)
четыре CMP после первой выборки занимают 66 CLC, включая хвост 2 CLC.
Четыре MOV сразу после них занимают 94 CLC. Для форм с перезапуском потока
через источник (PC), -(PC), @-(PC), чтение с повтором через приёмник (PC),
записи в PC и MTPS остаются ограничения шаблонов ВМ2.

<a id="vm1806-control"></a>
### Н1806ВМ2. Переходы и стек

У BR, Bxx, SOB, JMP, JSR и RTS порядок обменов по-прежнему задаёт F2.
В `Operand1806::issue_control` время считается от приёма данных в CLC.
Первая выборка A+2 успевает начаться до решения о переходе. Взятый BR +0
читает один и тот же адрес дважды. Первый ответ занимает шину, второй
заменяет буфер. Невзятый переход оставляет первое слово. У JMP и JSR
с индексом A+2 даёт смещение. Приём цели завершает шаг без ожидания
освобождения DIN по правилам КМ1801ВМ2.

В обозначениях [выборки](#vm1806-fetch) первый `go` обычно приходится на D+2.
Если предыдущая запись перекрыла декодирование, надо дождаться её ACK.
Запрос цели Wishbone идёт в max(последний ACK + 3, go IA36 + 4).
Строб ответчику в модели платы приходит ещё на 1 CLC позже.

* У взятого перехода от IA73 до IA36 проходит 6 CLC после записи признаков
  на последнем шаге или при прямой выборке самой команды перехода.
  В остальных случаях проходит 8 CLC. Это правило `fl_last | direct1`
  внешней модели, подобранное по смесям. MOV R0,R0 пишет признаки даже
  при прежнем NZVC. У NOP, SEC и ASH последний шаг их не пишет.
  В DRAM запрос цели на D+12 успевает в окно, на D+14 опаздывает.
  Ряд BR даёт 16, MOV R0,R0 с BR — 24, NOP с BR — 32 CLC.
* У невзятого Bxx декодирование возможно через 2 CLC после IA73.
  До следующего `go` может оставаться часть шага. В снимке вместе
  с готовым словом сохраняются `fetch_slow_branch` и `fetch_go_delay`
  (до 4 дополнительных CLC сверх обычных двух). При пустом буфере
  оба признака теряют силу. Старые снимки без полей дают нули.
* У SOB сумма IA62 и IA30 равна 13 CLC. Дополнительные 5 CLC отнесены
  к IA62 по RTL. Замер суммы не устанавливает место задержки.
  В DRAM взятый SOB даёт 24 CLC. При выходе до следующего D проходит
  13 CLC, затем NOP занимает 11. Для такого продолжения это те же
  24 CLC, что в разбиении 16 + 8 из `timing-1806.md`. Граница внутри
  пары проверена только по RTL.
* У JMP и JSR смещение нужно IA50, указатель — IA35, у простого адреса
  IA14 ждёт завершения A+2. IA07/47 у JSR вычисляет SP−2. Запрос записи
  связи следует через 11 CLC от этого шага с обычным минимумом 9 от ACK.
  IA61, IA62 и IA26 могут выполняться до ответа на запись. У RTS после
  чтения стека до IA36 остаётся IA40. В DRAM JSR PC,X даёт 40, RTS PC
  и RTS R4 — 32 CLC. В ряду MOV (R5)+,R0, JSR PC,X, TST (SP)+ выходит
  16 + 38 + 18 = 72 CLC. После RTT с T=1 вместо выборки цели идёт
  вход по 014. В проверенных трассах Н1806 в кадре JSR остаётся цель
  при всех задержках записи связи. Особый ответ за 5 CLC относится к
  КМ1801ВМ2. Длительность SEL и точка опроса IRQ пока оценочные.

[Сценарий](../../tests/scripts/timing-pk11-vm1806-control.ecat) проверяет
оба пути Bxx и SOB, смену темпа, чтение ссылки, возврат, пропуск команды
и кадр JSR. В 17 синтетических рядах JSRTST V1 с полными Block и Tail
показание ВИ53 превышает Times на 7 тиков в точном режиме и на 9 в быстром.
Добавка относится ко всему ряду, включая запуск и защёлку таймера.
Время самой ASH пока рассчитывает шаблон ВМ2. В паре ASH R1,R0 с BR
при R1=1 в штатной DRAM сумма совпадает с RTL, но граница в eCat3
приходится на 28 вместо 24 CLC.

<a id="vm1806-console"></a>
### Н1806ВМ2. Пульт, приоритеты и кадры

В экспериментальном профиле с SEL (включая нулевой) действуют следующие
правила. Основание — матрица `vm1806_pli`, сигналы `cpc_we` и `cpsw_we`
ядра `vm1806.v` из архива vm1806-emulation, опыты с RTL и `tirq.mac`.
Положение опроса в CLC этим сравнением не установлено.

* Обычный вектор выбирает USER до записи CPSW по SP−2 и CPC по SP−4.
  Из вектора загружается младший байт PSW даже при высоком PC.
  В HALT запрещённые JMP/JSR с регистром и ответ IAKO со значением 004
  дают такой же кадр по вектору 004. Тайм-аут в HALT ведёт через SEL+004
  без кадра. Двойной тайм-аут ведёт через SEL+174. При безответном IAKO
  к моменту входа через SEL+274 кадр уже записан в USER.
* При H=P=1 обе копии заблокированы. При H=1, P=0 продвижение PC меняет
  CPC. WCPS оставляет в CPSW девять бит до записи PSW или флагов. BR
  сохраняет их, NOP (очистка нулевой маски) обновляет CPSW. При RTI/RTT
  PC записывается раньше PSW. Если возврат блокирует открытые копии,
  в CPC уже новый адрес, в CPSW ещё прежнее слово.
* Среди подключаемых запросов после команды сначала проверяется T,
  затем ACLO, HALT, EVNT, VIRQ. ACLO закрыт при H=P=1. В пульте уровень
  HALT блокирует EVNT и VIRQ даже при P=0, повторного входа по HALT нет.
  После снятия HALT сохранённый EVNT или активный VIRQ снова доступен.
  При одновременных ACLO и HALT в USER сначала записывается кадр 024.
  Затем HALT может прервать обработчик до первой команды, с его адресом в CPC.
* START и RTI проверяют T сразу, в том числе при возврате в HALT.
  T в новом векторе также вызывает 014 до исполнения обработчика.
  STEP всегда пропускает опрос. RTT откладывает его, только если T был
  установлен до или после возврата. При T=0 ждущий EVNT может войти
  до первой команды. В снимке отсрочка RTT хранится в `no_trace`,
  отдельно от `no_poll` после STEP. Признак записи флагов нужен только
  при исполнении текущей команды.

У платы ПК-11/16 по списку соединений Mdesk от 06.08.2018 EVNT (D1.47)
и WIR (D1.48) соединены с +5 В. В RTL WIR запоминается по активному
фронту, имеет приоритет выше T и выбирает вектор 250. Аппаратной проверки
WIR из пульта и FIS на ПК-11 нет. Источник WIR в машину не добавлен.
[Постоянный тест](../../tests/scripts/pk11-vm1806-console.ecat) использует
PC3 для VIRQ и IR6 ВН59 для HALT.

### ВМ2: SEL=0 и отсутствие ответа IAKO

`pdp11core::vm2_sel()` различает наличие `sel` и его значение: явный ноль
включает пульт и вектор пуска 000000. Без `sel` ненулевой legacy `halt_sel`
работает как прежде; нулевой оставляет прежний стековый HALT стендов.

На ВМ2 с SEL карта входа определяется типом прерывания. До первого
обращения к стеку или вектору микропрограмма загружает в PSW константу
000000 для USER или 000757 для HALT. Обе загрузки сохраняют КРСК и КРСП.
В USER процессор кладёт в стек КРСП, затем КРСК и читает вектор в той же
карте. В HALT он сразу читает вектор по SEL с нужным смещением. Режим
самого обработчика в `vm2` определяет бит 8 полученного PSW.
В `vm1806` этот бит загружают только пультовые векторы.

При обычной записи PSW обновляются обе копии, если в новом слове сброшен
хотя бы один из битов 7 и 8 (модель cpu11, `vm2_wb.v`, `cpsw_stb` и `pc_wr`). Например,
после MTPS #1 в пульте КРСП равен 000401, а КРСК указывает за операндом.
Проверки в `pk11-vm2-evnt` охватывают EVNT, BPT с заблокированными копиями
и VIRQ без ответа. В `cpu-dvk3-fis-evnt` таймер прерывает FADD внутри
монитора 055. В пультовой карте ДВК-3 нет ни стека по 007774, ни вектора
0100. Обработчик отмечает возврат в HALT по биту 8 сохранённого слова,
а программа проверяет завершение FADD после RTI.

Архитектурное правило
RTI/RTT (бит режима загружается только при новом PC >= 160000) не зависит
от SEL; START/STEP восстанавливают его также для низких адресов.
MFUS/MTUS выбирают USER только на
цикл данных, а при тайм-ауте MFUS сохраняет R0 и увеличивает R5.

`virq_no_reply = 1` (только ВМ2 с SEL, по умолчанию выключено) означает
физическое отсутствие ответчика IAKO. Это не значение вектора: отвеченный 0
допустим. Сначала два слова КРСП/КРСК пишутся в USER, затем безответный IAKO
уводит в пульт через 274/276 с тенями и без второго кадра. Линия запроса
остаётся уровнем; `m_irq_seen` сохраняет задержку первого опроса и запрос под
маской. Выход `iako` подтверждает только отвеченный вектор прежним устройствам.
Поля CPU `sel`, `sel_present`, `psw`, `cpc`, `cpsw`, `halt_mode`, `iako_count`,
`iako_timeouts` позволяют проверить это без чтений шины. Счётчик IAKO и
тайм-аутов сохраняется вместе с запросами и защёлкой двойного зависания.
`timeouts` по-прежнему считает адресные обращения без ответа отдельно.

В пакетном режиме окно без ответа по-прежнему занимает 128 CLC (64 f1).
При `bus_sync = 1` по трассе cpu11 безадресный DIN начинается через 4 CLC
после отпускания второй записи в стек. От начала DIN до IAKO проходит
2 CLC, до отпускания DIN 123 CLC. После этого до SYNC 274 проходит
13 CLC. Итого от конца записи PC до вектора 140 CLC. В `timing-pk11-bus`
конец входа приходится на 13186 CLC. Для обоих режимов задержка
обычной ошибки 004 сюда не входит. Физический Н1806ВМ2 не измерялся.

В синхронном режиме у регистровых команд и простых обращений к памяти
опрос идёт во время исполнения. Результат хранится в `bus_poll` (биты
0…3 для IRQ2, IRQ3, VIRQ, HALT, бит 4 означает действительную выборку,
бит 5 отмечает свободную шину перед повторной выборкой после RESET).
Для остальных форм без известной точки опроса остаётся прежняя оценка
по межкомандным границам. Снятие VIRQ или HALT после опроса не отменяет
принятое решение. При NOP импульс PC3 с +1 до +9 CLC даёт SEL на +19,
снятие на +8 пропускает следующую команду. Маска, STEP, RTT и T сохраняют
свой приоритет. При MTPS, загрузке PSW из вектора, RTI и RTT новый опрос
может заменить ещё не начатую выборку цели. Уже начатый DIN завершается.
Уже принятый RESET не отменяется запросом от самого INIT. Перед
выходом из RESET процессор снова опрашивает входы за 4 CLC до конца
микропрограммы. В опыте MOV R0,(R1) и RESET при замаскированном IR0
сигнал VIRQ на +1050 CLC ещё заменяет повторную выборку на SEL
(+1056…1060), в стеке PC=002022. При +1051 проходит NOP и сохраняется
002024. Без маски на IR0 сам INIT может вызвать вход через 170.

В `sampled_requests` после RTT в USER от отпускания NOP при T510
VIRQ или HALT на +8 CLC ещё останавливает MOV R0,(R1), на +9 запись
успевает пройти. В первом случае SEL занимает +19…22 CLC, при VIRQ
пишутся PSW и PC=002020 на SYNC +31/+51. При HALT два слова вектора
и первый опкод имеют SYNC +35/+49/+69. Во втором случае запись видна
на +44, SEL занимает +51…54. Поздний запрос во время DOUT уже не может
отменить выбранный RESET. Границы проверены для удерживаемых уровней
с изменением между фронтами CLC.

В `sampled_requests` проверены обе стороны границы для VIRQ и IR4.
Начало отсчёта то же, отпускание DIN опкода 002016 после RTT в USER,
T510. Последний принимаемый фронт в CLC по синхронной модели cpu11

| Команда | Опрос | Начало SEL при принятом запросе |
|---|---:|---:|
| MOV R0,R2, CLR R2, взятый BR | +4 | +19 |
| CLR (R1) | +10 | +35 |
| MOV R0,(R1) | +12 | +35 |
| MOV R0,240(R1) | +20 | +35 |
| INC 240(R1) | +20 | +51 |
| MOV #240,(R1) | +30 | +51 |
| ADD #240,(R1) | +30 | +67 |
| MOV (R0),(R1) | +40 | +59 |
| MOVB #240,(R1) | +46 | +83 |

Это интервалы конкретной программы с DRAM. При нулевом хвосте
регистровой команды опрос совпадает с DIN A+2. Литерал сдвигает DIN
следующего слова, байтовый литерал читается дважды. Для MOV (R0),(R1)
отсчёт идёт от отпускания данных источника, для индексной записи
от отпускания смещения. Если R1=177320, на +21 SYNC 177560 поднимает
EF уже после опроса. На +35 читается 002022, на +51 идёт SYNC 002024,
запись следующей команды видна на +76. Вектор 170 начинается на +99.
При раннем IR4 вместо чтения 002022 идёт SEL, вектор начинается на +51.
Так же отменяется выборка цели BR, причём PC уже указывает на цель.
Решение о входе остаётся за ядром на следующем шаге. Через снимок
передаются `bus_poll`, PC и обе очереди.

В `pk11-reg-priority` выход канала 0 ВИ53 в режиме 4 подключён к IRQ3.
На стенде с обычным ОЗУ при счёте 15 опрос во время NOP принимает
запрос, при 16 проходит ещё MOV R0,(R1). Сценарий сравнивает `bus_poll`,
слово назначения и PC в стеке. Для проверки буфера `pk11-reg-prefetch`
заменяет следующий опкод записью из ВМ2 и сравнивает BR и NOP по
157776 перед адресом без ответа.

Прежние измерения окна приоритета сопоставляли опрос с cpu11 вокруг
границ в той же фазе DRAM. У MOV R0,@#040500 запрос на +20 даёт SEL
на +35 вместо выборки 002022, при +21 проходит ещё одна запись.
У JMP (R1) на +20 SEL начинается на +26, у SOB на +12 — на +19.
После MTPS #0 с исходной маской 0200 последний принимаемый фронт +40,
SEL на +46. У BPT после вектора 014 это +104 и +110, у RTI и RTT
после чтения стека +64 и +70. У TST 240(R1) между отпусканием данных
и SEL проходят 6 CLC. Это границы программ в тесте, на плате их не измеряли.

Если декодирование следующей команды перекрывает DOUT, результат опроса
сохраняется с опкодом в `fetch_poll`. В паре MOV R0,(R1) и MOV R0,R2
запросы на +26 и +27 дают разный PC в стеке. При замене уже выбранного
опкода есть повторный опрос через 6 CLC после отброшенного A+2. Он может
отменить перечитывание до входа в декодер. В USER видимые КРСК и КРСП
следуют за PC1 и PSW. При входе в HALT они фиксируются для возврата.

В `priority_windows` после MOV (R0),R2 у взятого SOB DIN слова A+2
начинается на +40. Данные готовы на +44, опрос приходится на отпускание
+48. Запрос с +13 даёт SEL на +54 вместо SYNC на +55. У MARK опрос
на IA46 сдвинут относительно SOB на 8 CLC. После MOV #161000,R5
это +52. Чтение стека заканчивается на +64. При VIRQ с +52 на +70
идёт SEL, а с +53 начинается выборка цели на +71 и расходуется Poll.
Ожидающий опрос до SYNC нужно выполнить до решения о выдаче адреса.

При длительности DOUT связи 5 CLC у cpu11 прерывание JSR может
сохранить адрес возврата вместо цели. Для асинхронного входа через
стек и для внешнего HALT сохраняем цель независимо от регистра связи.
Иначе START или RTI пропускает уже начатый вызов, RTS не снимает
слово со стека. При HALT это нарушало загрузку ВПО. В `write_completion`
гость сам опускает PC3 перед JSR PC,@#040500. Адрес связи 002030
пишется в 040202 на +98, цель 040500 в 040176 на +144. После 274,
STEP, RTI и RTS PC получаем R2=1 и SP=040204. Для синхронной трассировки
через 014 сохранено отдельное правило cpu11 (см. ниже). Для выбора
между моделями нужен замер Н1806ВМ2. При ответе через
9 CLC в cpu11 блокируется копирование PC1 при чтении цели. До следующей
команды это состояние сохраняется в `fetch_hold_cpc`. Программный HALT
или FIS в самой цели тогда оставляет в КРСК адрес этой команды.

S05 добавляет необязательный `bus_observer` для функциональной адресной
фазы и DIN/DOUT. Исходный A0 сохраняется даже у нечётного слова; признак
продолжения DATIO хранится у операнда, а не угадывается по равенству адресов.
По `pk11-halt` внешняя EF/INT/PC2 HALT-линия проверяется на следующей
межкомандной границе без второго кадра и без подтверждения PIC. STEP
пропускает первый опрос. Маскированный C3 VIRQ остаётся уровнем: после
снятия маски и двух RTI получаются ровно два входа через 274 без нового фронта.
В синхронном режиме передача управления также идёт на границе команд.
Момент опроса внутри команды определяет, будет ли исполнено уже выбранное слово.

Ошибка шины в USER идёт через 004 со стеком, в HALT — через SEL+004 без него.
У ВМ2 с любым SEL и без SEL тайм-аут при чтении смещения или указателя
прерывает дальнейшие чтения операнда. Если сорван источник двухоперандной
команды, приёмник не разбирается. Для legacy ДВК-3 стоимость режима и
доступа к приёмнику остаётся в расчёте по коду команды. У КМД с
`reply_delay = 2` команда MOV (R4),(R4) занимает 39 тактов с ответом
или 82 с тайм-аутом источника и входом в 004. Во втором случае запись
по R4 отсутствует. JMP/JSR/SXT прекращаются до использования неверного
адреса. В обоих режимах ВМ2 ошибка операнда оставляет в кадре 004
исходный PSW, в том числе для MOV, CLR и SXT. Побочные эффекты
адресации сохраняются. В `write_completion` по 160000
строб на +24 отпускается на +133, на +160 в кадре 004 пишется исходный
PSW=0. При записи по 040500 обе команды устанавливают Z.
Коды 006500…006677 у ВМ2 зарезервированы и вызывают 010 без
обращения к операнду или снятия слова со стека. Декодирование MFPI/MTPI
у других процессоров не меняется. RTI/RTT проверяют каждое чтение стека до загрузки
соответствующего PC или PSW. При ошибке второго чтения успешно снятый PC
сохраняется, PSW и карта остаются прежними. Инкремент SP каждого начатого
pop сохранён как в принятой модели ВМ2, без утверждения о физическом кристалле.
Это исключает лишний автоинкремент приёмника, захват HR на SYNC и
подтверждение Poll на DIN. Состояние CPU проверяет `tests/check_headless.py`,
последствия для машины наблюдают `pk11-halt-faults` и `pk11-bus-map*`.
До удачной выборки первого opcode обработчика повторная ошибка идёт через
SEL+174. Эта защёлка сохраняется, в том числе сразу после тайм-аута IAKO.
Если не отвечает и сам вектор 174, CPU останавливается до аппаратного сброса
(ограничение модели для неисправной пультовой памяти). Сценарии `pk11-vm2-*` проверяют
карты SEL, пультовые команды, FIS, RTI/RTT и ошибки 004/174. В `pk11-cpu`
пультовая программа обрабатывает безответный IAKO на реальном mapper.
В `tests/check_headless.py` две карты разнесены по банкам RAM.
Для ошибки только при чтении служит диапазон `{mode = w, strict = 1}`.
Это даёт проверить запись кадра 004 поверх стека после неудачного RTI/RTT.
Снимок между первой ошибкой и выборкой обработчика проверяет сохранение
`vm2_timeout`, другой снимок сохраняет VIRQ под маской.
В `tests/selftest/cpu/check_vm2_console.h` остаются порядок транзакций,
число записей, переключение карты перед чтением 274 и вызовы IAKO и INIT.

### ПК-11/16 и окна DRAM

При 8 МГц 1 CLC = 2T. В `Vm1BusTiming::cycle_vm2` четыре смещения от
**одного** `m_start` в единицах 1/12 CLC. `strobe` задаёт начало DIN/DOUT,
`data` — ответ до опроса (для DRAM принят за момент данных), `poll` —
первый опрос с чётностью строба, `release` — конец через ещё 4 CLC
при чтении или 3 при записи. `release_vm2` использует этот же расчёт.
У BusReply разрешение ответа до половины CLC, у WaitSource до целого CLC.
При наличии WaitSource используется только он. Положение строба для него
отсчитывается от `m_now`, для окна BusReply учитывается `phase_of_start`.
При старте `m_now=0`, `m_start=1 CLC` (p2). После DOUT последнее освобождение
может быть на чётном CLC. После восстановления кэш фазы считается заново.
`cpu.bus_clocks` показывает `m_now` и `m_start` в CLC, каждое парой младшие,
старшие 32 бита.

Штатное окно 1000 нс с фазой 188 и задержкой 188 даёт 96, 18 и 18 единиц.
Это приём на p3, ответ на p6. В [стенде](../../tools/pk11-logic/README.md)
все 16 фаз совпали с таблицей §5.2 при нулевой добавочной задержке R25.
Обычные шаблоны с началом на нечётном CLC дают DIN и DOUT на p2,6,10,14.
Внутренний шаг R_NONE при входе по ACLO меняет чётность. С учётом обработчика
достижимы также p0,4,8,12. Нечётные T доступны только стенду. У DATIO
шаблон даёт 6 CLC от конца DIN до DOUT. При опросе на p6 или p8 второй
строб попадает на p10 или p12 следующего слота и снова ждёт p3.
Это свойство текущих шаблонов, электрическая фаза Н1806ВМ2 не измерена.

Пример `timing-pk11-bus` в HALT, адрес 040002, код из ROM.
Для MOV R0,(R1) строб/данные/опрос/освобождение в абсолютных T равны
114/118/118/124. У следующего ADD R0,(R1) это 150/166/166/174 и
186/198/198/204. Начало следующей команды по счётчику может отличаться
от освобождения на хвост микропрограммы.

#### Эффекты на шине ВМ2

`bus_sync = 1` включает `vm2_bus.cpp` на ПК-11/16. Оба пути используют
`Vm2Plan` из `vm1_timing.cpp`. В обычном режиме `finish` проходит таблицу
по записям уже выполненной инструкции. С синхронизацией процессор проходит
её по мере запроса операндов. `issue` совмещает готовность микропрограммы
и свободную шину, `retire` учитывает фактическое освобождение. У DATIO один
SYNC и два вызова `cycle_vm2`. На адресной фазе каждого обмена mapper
запоминает список получателей. Через `through` данные получает каждый
выбранный диапазон, при `or_read` биты ответов объединяются. Для расчёта
RPLY берётся первый ответчик. Время конкурирующих ответов не измерялось. `finish` берёт максимум конца хвоста и
последнего освобождения. Условные BR и SOB выбирают форму по исходу,
у DIV до решения об ошибке совпадает префикс через чтение операнда.

При `bus_sync = 1` у каждого процессора есть 512 записей кэша
`LiveForm`. Индекс смешивает код операции и способы адресации, при
попадании сверяется **всё слово** после преобразования пультовых команд.
Слово по-прежнему приходит с шины или из предвыборки. `prepare` хранит
только исходный план и маску повторных чтений литерала. Поправка к первому
интервалу берётся до подстановки чужого шаблона для PC. На каждой команде
`start` заново привязывает копию плана к освобождению шины и готовности
микропрограммы. Исход BR/SOB и флаг V после DIV уточняются в `live_tail`.
В снимок кэш не входит.

У синхронной ВМ2 чтение, запись и предвыборка из плана используют
специализации одного `live_cycle`. На SYNC `select_bus` копирует устройство
и смещения из кэша страниц. До DIN или DOUT карта может измениться. Для слова
по чётному адресу с одним получателем достаточно одного вызова
`get_value_word`. Нечётные адреса и составные ответы сохраняют разбор
по получателям. При промахе полный поиск заполняет тот же локальный
`Selection`. Для каждого обмена решение об уведомлении наблюдателя
принимается один раз и действует до конца DIN или DOUT. У ПК-11
без трассировки и ожидающего завершения цикла MMU можно пропустить
оба уведомления ниже 174000. Чтение, запись и расчёт RPLY остаются
на своих местах. На УК-НЦ и КЦГД применяется пакетный расчёт с общим маппером.

Только `live_prefix` вызывает `live_fetch_into<true>`, когда текущий шаг
уже выбран как `R_PREFETCH`. Для назначения опроса приоритетов
`priority_edge` получает проверенную роль с учётом `pc_restart` и MARK.
При заполнении пустого буфера и повторном чтении роль обмена может
отличаться от шага плана, поэтому проверка в `live_cycle` сохраняется.
Режим HALT запоминается перед обменом, буфер целиком заменяется после DIN.
Сами обращения, включая отброшенные, всегда проходят через шину.
В `pk11-reg-prefetch` у BR +0 выборки A+2 и цели дают два DIN по 040022,
а следующий MOV читает литерал по 040024 один раз.

Перед каждой командой с синхронной шиной процессор копирует исходное
состояние из неизменяемого шаблона `Live`. Так в оптимизированной сборке
MinGW отпадает создание временной копии на стеке. Время начала, план
и слова потока принадлежат конкретному процессору. Защёлка `m_opcode`
находится отдельно и сохраняется между командами.

В `live_prefix` для вида и длительности цикла достаточно ссылки на шаг
таблицы. Роль возвращает `Vm2Plan::role()` с обеими поправками для
`pc_restart` и MARK. Первый SYNC чтения определяет `first_sync`. Для
последующих обычных чтений потока `issue_fetch` прибавляет к моменту
отпускания зазор из таблицы, затем смещение строба. Повтор после источника,
перекрытие, JMP/JSR, взятый SOB и MARK остаются в `issue`. При изменении
условий в `issue` сверять обе функции.

В `cycle_vm2` первым выбирается `WaitSource`. Только этот путь передаёт
адрес, флаги и поправку на уже выданные такты в `wait_vm2`. В `reply_vm2`
для уже пересчитанных окон в 1 и 8 CLC остатки вычисляются с постоянным
делителем. Сохраняются шаг 1/12 CLC и округление RPLY до половины CLC.
При смене фазы выполняется обычный пересчёт. Если нет обоих источников,
данные готовы в момент строба. Во всех трёх случаях задержка до опроса
получается округлением разности `data − strobe` вверх до кратного 24
единицам (2 CLC). Ответ ровно на границе принимается на ней же.

При `bus_sync = 1` первый SYNC требует минимум 3 CLC от готовности
микропрограммы даже после команды без обращения к данным (CC, MTPS,
регистровая EIS). Для шаблона с первым промежутком 1 CLC сдвигается
и привязка DOUT. Исключение даёт завершающая запись, включая DATIO.
Следующая команда может совместить один период f1 (2 CLC) с записью,
хотя шина доступна только через 4 CLC после её отпускания. Перекрытие
видно на DOUT, на вычислении адреса, в хвосте команды без данных и
на втором SYNC у SOB и MARK (13 вместо 15 CLC от DIN, с тем же минимумом
3 CLC от отпускания). При позднем перечитывании опкода этот выигрыш
уже исчерпан. У пакетного расчёта осталось старое правило раннего
старта после команды без данных. В `pk11-mixes` сравниваются итоговые
регистры, память и счётчики шины после каждой из 16 последовательностей
по 320 команд. Моменты внутренних сигналов сценарий не видит.

Ещё один случай перекрытия — продолжающийся повторный DIN после
источника (PC) и приёмника Rn. При задержанном RPLY декодирование
уже началось. При немедленном ответе или после TST (PC) началом служит
отпускание повторного DIN. Тип последней передачи остаётся чтением.
В `pc_queue` MOV (PC),R2 и ASH R1,R0 в DRAM дают SYNC T656 и Poll T684,
до IR4 в T686. В ROM у MOV R0,(R1) после того же источника SYNC T280,
DOUT T294 и запись T310. Биты 3 и 4 в `timing_flags` сохраняют перекрытие
и повторную готовность буфера. При длительности третьего DIN от 10 CLC
и медленном A+2 короткая регистровая операция может снова получить
прежнее слово в IR при уже продвинутом PC. Поле и ключ `fetch_buffered`
хранят второе слово с признаком в бите 16. В прежних снимках ключ
писался только для занятого буфера и терял старший бит. При чтении
само присутствие ключа восстанавливает этот признак даже для нулевого
слова. Счётчики шинных обращений и IAKO пишутся целиком. Потерянные
в старом файле старшие разряды счётчиков восстановить нельзя.
Это модель по внутренним
сигналам cpu11 при искусственных задержках. Зависание микропрограммы
при несовпадении декодера и IR для некоторых сочетаний не воспроизводится.

Контроль по синхронной модели cpu11 при SEL=0. После RTT в USER
(`R0=040300`, `R1=161000`) от отпускания ASH R1,R0 в T510 до SYNC
по 002022 у MOVB R0,(R1) проходит 27 CLC. DIN в T566 пропускает
окно p3, ответ приходит в T582. Чтение IRR в T604 видит IR4 с T596,
запись происходит в T632. В парном опыте Poll возвращает ноль,
зафиксированный до фронта IR4. Запрос остаётся в IRR. В `timing-pk11-bus`
после двух MOV с литералом в ROM первый MOV R0,(R1) даёт DOUT через
18 CLC от отпускания опкода на 41 CLC. Запись в DRAM на 67 CLC,
отпускание на 70 CLC. В серии из 160 пар MOV (R1),(R2) и SOB R3
начальная точка 947 CLC, последнее отпускание 11175 CLC, конец
11181 CLC. До серии два отказа в HALT добавляют по 32 CLC относительно
прежней модели. После серии до IAKO добавляются ещё 8 CLC на START.
Длительность самой серии остаётся 10234 CLC.

При пустой очереди опкодов и входе в пульт без шаблона первый SYNC
после запуска вычисляет `serial_sync_vm2`. В модели берётся более поздний
из двух сроков — 3 CLC от конца работы микропрограммы (`m_s0`) и разрешённый
момент после освобождения шины (`m_start` плюс 3 CLC после чтения, 4 после
записи или 7 после завершающего чтения данных). При внешнем HALT перед вектором
идёт безадресный DIN SEL. От его отпускания до SYNC 170 проходит 13 CLC,
от отпускания первого слова до SYNC 172 ещё 9 CLC, от отпускания второго
до SYNC первого опкода 15 CLC. Отсчёт от одного
`m_start` после длинного ASH помещал передачу в уже прошедшую часть хвоста.

Отсчёт начинается с отпускания первой выборки из статического ROM на
1 CLC. Стартовый вектор читается при инициализации до этого отсчёта.
При SYNC сохраняются ответчик и его смещение. Младший бит игнорируется
у VA слова в памяти. Даже чётный VA может выбирать нечётный регистр
прибора, например 161036 выбирает PPI[3]. При `data` уже прошли все такты
устройств вплоть до этого фронта. Одновременный захват RAM видит прежнее
слово, чтение статуса видит уже изменившийся статус. В этой конфигурации
все точки данных лежат на целых CLC, тактирование приборов имеет такое же
разрешение. Порядок при совпадении фронтов принят до замеров.

Поток кода опережает декодер. До четырёх выборок слов операндов хранятся
внутри инструкции, в том числе повтор байтового литерала по тому же VA.
Следующий opcode сохраняется между командами и в снимке вместе с VA,
картой и признаком отсутствия ответа. При переходе предвыборка по A+2
и выборка цели используют собственные адреса. Отброшенная выборка за
границей не вызывает 004. Коллизия через (PC) даёт перечитывание в конце команды,
через другой регистр в профиле `vm2` следующая команда выбирает A+2, A и снова A+2.
После записи через (PC) `live_retire` оставляет повторную выборку до
решения о трассировке в `live_tail`. В опыте `collisions` после RTT
команда MOV #005037,(PC) по 002006 сначала читает 000240 по 002012,
затем пишет туда 005037. Через 4 CLC после отпускания DOUT при T=0
идёт SYNC перечитывания 002012. При T=1 вместо него идёт безадресный
DIN SEL на 3 CLC, ещё через 9 CLC начинается запись PSW по 040102.
Сохранённый PC равен 002012. Это даёт пять чтений за шаг с ловушкой,
включая два слова вектора 014 и первую команду обработчика.

В опыте `traced_operands` при T=1 безадресный DIN SEL заменяет
завершающую выборку после операнда назначения, в том числе литерала
TST #n. По cpu11 после DIN он начинается за 1 CLC до запланированного
SYNC и длится 4 CLC, после DOUT (в том числе DATIO) начинается в момент
SYNC и длится 3 CLC. Для ASH и ASHC учитывается время сдвига.
У CMP (PC),(PC) из пяти чтений по 002010 остаются четыре, у TST (PC)
из трёх остаются два. У MOV #005037,@#040106 сохраняются оба литерала
и запись, пропадает выборка по 002014.

В `traced_prefix` у двухоперандной команды с приёмником Rn остаётся
последовательная выборка после источника. Для PC отменяется только
отдельная выборка цели. Повторное чтение источника (PC) сохраняется.
После RTT с отпусканием опкода в T382 у MOV @#040120,R0 предвыборка
по 002012 занимает T460…478, SEL T484…490, SYNC стека приходится на
T508. У TST @#040120 при том же начале SEL идёт уже в T458…466.

Если слово следующей команды выбрано до данных, у обычных операндных
форм отсчитываем от отпускания последнего строба хвост шаблона ВМ2
с учётом сдвига. После DIN до SEL проходит ещё 2 CLC, после DOUT
или DATIO ещё 3 CLC. В регистровых формах хвост перекрывается с
выборкой A+2 и начинается через 4 CLC от DIN. Если к отпусканию DIN
плюс 3 CLC АЛУ уже готово к SEL, сам SEL занимает 3 CLC, иначе
ждёт готовности и занимает 4 CLC. У TST (SP) с SP=040104 после DIN
до T446 получаем SEL T458…466, SYNC стека T484, DIN по 000016 в T594
и данные в T598. Это интервалы цифровой модели cpu11 с окнами DRAM
ПК-11, физическая плата не измерялась.

В MFUS/MTUS предвыборка идёт в HALT, операнд в USER. Счётчики
`cpu.bus_accesses` включают все реальные чтения и записи приборов после
инициализации, в том числе отброшенные слова. Просмотр их не меняет.

В HALT команда RSEL (000020) после предвыборки A+2 выполняет безадресное
чтение SEL. При `bus_sync = 1` от DIN до отпускания проходит 3 CLC.
В пакетной модели остаётся форма MOV (R0),R0. Синхронная трасса
показывает SEL как `R_NONE` с нулевой шириной адресного доступа. Mapper
и счётчик чтений при этом не затрагиваются. Слово A+2 или его тайм-аут
остаётся в очереди. Ранее это проверялось одноразовым ответом Poll (RTS R0)
и восстановлением перед входом через 004. Длительность цикла SEL на плате
пока не измерена.

При отсутствии RPLY на обязательном слове синхронный ВМ2 удерживает
DIN 110 CLC или DOUT 109 CLC. Через 8 или 9 CLC соответственно идёт
безадресный SEL длиной 4 CLC. В USER первый SYNC стека следует ещё
через 9 CLC. Ошибка DOUT не фиксирует новые флаги результата.
Уже выполненные циклы сохраняются. Если тайм-аут пришёлся на запись
PSW, SP уменьшается и для PC, но второго DOUT нет. Повторная ошибка
при укладке кадра 004 ведёт через пультовый 174. Если при новом опросе
после вектора уже виден IR4, выборки цели не будет. Это проверяется
по отсутствию DIN в трассе при свободном арбитре ВН59А. Для проверки
момента чтения новых запросов используется IRR. Команда Poll фиксирует
выбор при записи OCW3, в том числе если разрешённых запросов ещё нет.
Поле `fetch_abort` хранит необходимость SEL при отложенной ошибке
выборки цели. Для последовательной выборки с отложенной проверкой
сохранено окно 118 CLC. Длительности основаны на модели cpu11.

Байтовая команда с непосредственным источником дважды читает литерал.
Первый DIN занимает шину, но слово доступно декодеру только после второго.
При поздней коллизии `live_repeat_fetch` выполняет первый из этих DIN,
а `live_prefix` завершает пару при запросе источника. Если приёмнику
нужно адресное слово, оно читается своим шагом `R_STREAM` ровно один раз.
Без ответа на обязательное слово потока (`R_STREAM`) обход формы
прерывается сразу. Так, у MOV (R0),X(R1) ошибка выборки X может
предшествовать чтению источника, даже если декодер запросил источник первым.
Для предвыбранного опкода шина также ждёт от DIN, но процессор принимает
004 только при использовании слова. Ожидание перекрывается с хвостом
предыдущей команды. К моменту входа в 004 обе очереди должны быть свободны.
Для заведомо отбрасываемой предвыборки (другая выборка впереди в той же
форме или первое A+2 при поздней коллизии) без RPLY проходит 112 CLC
от DIN до освобождения. В cpu11 счётчик qtim даёт ложный ответ, слово
отбрасывается без входа в 004. В `missing_words` BR на 157776 начинает
DIN 160000 на T246 и отпускает его на T470. На T476 идёт SEL при IR4
с T244 или SYNC цели при IR4 с T248. После самомодификации
в `refetched_branch` первый DIN длится T310…534, данные заменённого
опкода приходят на T582, второй DIN начинается на T598.
Если повторное чтение опкода дало BR, условный переход или SOB,
`live_tail` сначала выбирает форму по результату декодера. SYNC второго
A+2 по-прежнему идёт через 3 CLC после освобождения шины опкодом.
При взятом переходе второй DIN отпускается на T822, SYNC цели на T828.
При продолжении по A+2 нужны все 118 CLC. У SOB отсчёт готовности цели
идёт от второго DIN, включая время ожидания ответа.
У незаконных JMP/JSR с регистровой адресацией и резервных кодов
шаблон F2_TRAP становится известен только при вызове `live_trap`.
Пультовую форму для 000010–000037 выбирает только выборка опкода в HALT.
В USER эти коды резервные. До уведомления о ловушке 010 форма пуста,
поэтому A+2 у START и STEP в USER остаётся отбрасываемой предвыборкой.
При поздней коллизии `live_trap` сохраняет момент освобождения шины
повторно прочитанным опкодом и вызывает `live_repeat_fetch` для A+2.
Как и у BPT, до SYNC проходит 3 CLC, затем следуют записи PSW и PC.
При `bus_sync = 1` у HALT и FIS от отпускания второго слова вектора
до SYNC обработчика проходит 15 CLC. Оценки 90 и 110 CLC остаются
в пакетной модели. В пульте START и STEP начинают выборку восстановленной
цели через 15 и 11 CLC после отпускания A+2 соответственно. У MTUS
между SYNC и DOUT проходит 5 CLC. У 000030 от отпускания A+2 до SYNC
следующего слова проходит 15 + 24 × n CLC, где n — число сдвигов.
При исчерпании счётчика (0200 сдвигов) нет последней проверки,
интервал сокращается на 16 CLC до 3071. WAIT без запроса продвигает
время по 8 CLC без чтений после входа. IR0 фиксирует активный фронт
INIT во время RESET. Относительное положение фронтов на реальной плате,
точное окно отсутствующего RPLY и время входа в пульт требуют замера.

У ВМ2 с SEL команда HALT сохраняет T в КРСП. После вектора SEL+170
нет второго входа через 014 по прежнему T. При `bus_sync = 1` процессор
сначала читает A+2 в исходной карте и отбрасывает слово. Например, HALT
из IMR по 161002 подтверждает Poll по 161004 ещё в USER. Этот DIN бывает
и при T=0. Внешний запрос HALT такого чтения не вызывает.

Для RTT с последующим HALT использовался стенд
`tools/vm2-timing/tb_vm2.v` с синхронной моделью cpu11, SEL=0.
По 002000 лежат 012706 040100 000006 000000 000240, по 040100 —
002006 и 000020 либо 0. После RTT и HALT в обоих случаях от отпускания
DIN по 002010 до безадресного DIN SEL проходит 3 CLC, сам SEL занимает
3 CLC, до SYNC 170 ещё 13 CLC, от отпускания DIN 170 до SYNC 172 ещё
9 CLC. Замена HALT на NOP при T=1 даёт две записи стека и вектор 014.
Если HALT стоит на 157776 и на 160000 нет RPLY, процессор дожидается
тайм-аута и отбрасывает его без 004. Такой DIN длится 112 CLC,
в том числе у FIS, WAIT и RESET. Это сравнение моделей, измерений
на Н1806ВМ2 нет.

В том же опыте с JMP R0 (000100) или JSR R0,R0 (004000) вместо HALT
ВМ2 принимает 004, с командами 000010, 000014, 000017, 106500 и 106600
в USER — 010. У таких ловушек и BPT/IOT/EMT/TRAP после отпускания DIN
A+2 проходит 3 CLC до безадресного DIN SEL длительностью 3 CLC.
Первый SYNC стека следует через 9 CLC после него.
В стеке остаётся одна пара PC=002010, PSW=000020 либо 0.
По cpu11 от отпускания DIN второго слова вектора до SYNC обработчика
проходит 15 CLC. В `traced_exceptions` с DRAM ПК-11 это T574 и T604,
весь шаг занимает 120 CLC. При T=1 дополнительного входа через 014 нет.
В `pdp11core::execute` для ВМ2 это определяет изменение `m_trap_count`
за команду. Ошибка шины во время самого входа по-прежнему обрабатывается
внутри `do_trap`. RTI с восстановленным T вызывает 014 сразу, RTT с тем же
словом состояния и последующим NOP — после NOP. На ВМ2 сам RTT не вызывает
014 даже при T=1 на входе. Восстановленный T учитывается уже при исполнении
следующей команды. Ошибка чтения любого слова стека по-прежнему даёт 004.

При немедленной 014 после RTI (`bus_sync = 1`) остаются предвыборка
A+2 и чтения PC и PSW из стека. Вместо выборки по восстановленному PC
выполняется безадресный DIN SEL. По cpu11 от отпускания DIN слова PSW
до SEL проходит 14 CLC, сам SEL занимает 4 CLC. Дальше идёт остаток
`F2_INTERRUPT` с SYNC первой записи через 9 CLC после SEL. В `traced_rti`
на ПК-11 это T494, T522…530 и T548 соответственно. При старом или новом
T=1 возврат на 161000 оставляет Poll взведённым, а возврат на 160000
не ждёт RPLY. При обоих T=0 обычная выборка из 161000 выполняет Poll один раз.

В `traced_transfer` с T=1 безадресный DIN SEL также заменяет выборку
цели перехода. Это относится к последнему шагу шаблона. Например,
MOV #161000,PC читает и 002010, и 002012, BR читает A+2 даже при
переходе на A+2. При T=0 обычная выборка цели остаётся. У NOP есть
лишь ранняя выборка A+2, она выполняется при обоих значениях T.

На стенде ПК-11 после RTT команда по 002006 начинается на T382.
Интервалы до начала SEL и его длительность даны в CLC по cpu11,
от отпускания последнего адресного строба. До SYNC первой записи
кадра от конца SEL проходит ещё 9 CLC.

| Команда | Последний строб | До SEL | SEL |
|---|---|---:|---:|
| JMP @#161000 | DIN 002010 | 14 | 4 |
| RTS PC, MOV (SP)+,PC | DIN 040104 | 6 | 4 |
| MOV #161000,PC | DIN 002012 | 3 | 3 |
| JSR PC,@#161000 | DOUT 040102 длительностью 5 CLC | 4 | 3 |
| BR, NOP | DIN 002010 длительностью 12 CLC | 3 | 3 |

Для JMP это отпускание T414, SEL T442…450 и запись PSW с T468.
Весь шаг занимает 128 CLC как с целью 161000 (Poll остаётся взведённым),
так и с целью 160000 (нет ожидания ответа). У JSR значение PC в кадре
014 зависит от ответа на запись регистра связи. В cpu11 при длительности
DOUT 5 CLC сохраняется адрес возврата, при 3, 7, 9, 11 и 13 CLC —
цель. При 3 CLC SEL начинается через 5 CLC и длится 4 CLC, в остальных
проверенных случаях интервалы равны 4 и 3 CLC. На ПК-11 запись
T450…460 даёт 002012 в 040076. Эту зависимость применяем только
при `timing = vm2` с `bus_sync = 1`. Проверки на физическом Н1806ВМ2 нет.

При обоих значениях `bus_sync` ВМ2 для JSR SP выдаёт на DOUT значение SP после
обоих изменений — вычисления адреса цели и неявного вычитания 2
для записи в стек. Например, при SP=040104 слово 004637 с операндом
040120 пишет 040102 по адресу 040102, а 004626 (JSR SP,(SP)+)
пишет 040104 по адресу 040104. Только после успешной записи SP
получает адрес возврата. У JSR PC на DOUT сразу идёт адрес возврата.

При T=0 у JSR от отпускания DOUT до SYNC цели проходит 6 CLC при
немедленном ответе (DOUT 3 CLC) и 4 при задержанном (5…13 CLC).
Это перекрытие одного микроцикла в `Vm2Plan::issue` зависит именно
от ответа на запись. В cpu11 проверены в том числе независимые
задержки чтения A+2 и записи 0/6 и 8/0 CLC. На ПК-11 после RTT
при JSR PC,@#161000 DOUT отпущен на T460, SYNC цели на T468, DIN
на T470, данные на T476, отпускание на T486. При D35=3 CLC и
IR4 с T478 чтение IRR даёт 0, при IR4 с T476 даёт 020.
Если до фронта был выдан OCW3=014 при пустом IRR, в обоих случаях
чтение Poll даёт 0, IR4 остаётся в IRR. При T=1 вместо этой
выборки идёт SEL по таблице выше.

Для (R), (R)+ и -(R) интервал от отпускания DIN A+2 до следующего
SYNC также зависит от ожидания. У JMP до выборки цели 13 CLC при
немедленном ответе и 11 при задержанном, у JSR до записи связи
соответственно 11 и 9. У @-(R) до чтения указателя 3 CLC в обоих
случаях. Нынешние сценарии не измеряют эти отдельные интервалы.
Пакетный расчёт без `bus_sync` сохраняет исходные шаблоны.

При `timing = vm2` и `bus_sync = 1` двухоперандная команда с источником `-(PC)` или
`@-(PC)` и приёмником в памяти отбрасывает раннюю выборку A+2.
Для приёмника Rn при позднем RPLY опкод A+2 уже попал в декодер,
как у (PC),Rn. Повторный DIN происходит и в этом случае. Нулевое
ожидание позволяет заменить слово до декодирования. Через 7 CLC после отпускания
DIN операнда начинается новый SYNC по A (адресу команды). При косвенной
адресации до этого проходят два чтения данных — указатель по A и сам
операнд. Если приёмнику нужно расширение, повторный DIN по A даёт это
расширение, иначе — предвыборку кода. У CMPB с непосредственным приёмником
оба чтения литерала идут по A. У ADD после литерала по A идёт DATIO.
При T=1 повторный DIN источника сохраняется перед SEL.

По объяснению AK, при `-(PC)` и `@-(PC)` процессор начинает новое чтение
в уже занятый буферный регистр инструкций. При медленном ответе памяти
успевает исполниться прежнее слово. В eCat3 на штатной DRAM ПК-11/16
после `MOV -(PC),R1` или `MOV @-(PC),R1` четыре последовательных INC
нулевых R2…R5 дают 2, 1, 1, 1. В контрольном опыте с `MOV (PC),R1`
получается 1, 1, 1, 1. При замене `mmu:bus_timing` на `rr1` повторная
выборка успевает вернуть сам MOV, и обе формы с автодекрементом
зацикливаются. Это результаты модели. Фотография NBUG6 не позволяет
сверить число повторений на Н1806ВМ2. Для других последовательностей
есть [замеры AK и BRI2 на плате 3F](#pk11-bri-3f).

В `predecrement_cycles` после RTT при A=002006 и SP=040104 для
`MOV -(PC),(SP)` повторный SYNC/DIN/RPLY/отпускание идут на
T460/462/470/478. Запись по 040104 проходит на T484/494/502/508.
При `MOV -(PC),@#a` адрес берётся из повторно прочитанного слова
014737, SYNC записи на T488. Для регистрового источника и приёмника
`-(Rn)` или `@-(Rn)` до первого SYNC приёмника от отпускания DIN A+2
проходит 5 CLC при немедленном ответе и 3 при задержанном. Так
`MOV PC,-(R1)` при R1=161002 после отпускания DIN на T478 выдаёт
SYNC на T484 и устанавливает Poll на T500 (D35, 3 CLC).
Такое же перекрытие есть у XOR и EIS при автодекременте, а также
при приёмнике (PC)+ с регистровым источником у MOV, BIC, BIS,
ADD, SUB, XOR и байтовых операций, включая CMPB и BITB. У словных
CMP и BIT в этой форме остаётся 11 CLC. XOR запоминает регистр до
изменения адреса приёмника. В опыте `XOR SP,-(R1)` чтение IRR
завершается на T492 и видит фронт в T492, но пропускает T494.
Отдельная проба Poll фиксирует пустой ответ до обоих фронтов.

В `operand_streams` начало отсчёта — отпускание опкода после RTT.
При записи в PC сохраняется последовательная выборка, даже у BIC PC,PC.
MOVB/BICB/BISB с литералом и приёмником PC читают литерал дважды,
затем идут последовательное слово и цель. Раннюю выборку EIS при
источнике PC или (PC) либо записи в PC как вторую половину пары SP:PC
процессор отбрасывает. MTPS PC и MTPS (PC) также требуют новой
выборки после изменения PSW. У MTPS (PC) этот SYNC идёт на +47 CLC,
а при T его заменяет SEL на +46. Если у ASH/ASHC следующая выборка
идёт после операнда, к её SYNC добавляется время сдвига ровно один
раз. У ASH #120,R0 это +107 CLC, у ASHC #120,R0 +115 CLC.
При ранней выборке время сдвига остаётся в хвосте АЛУ.
Интервалы сверены с cpu11, измерений на Н1806ВМ2 нет.

В `pk11-vm2-pc` проверяются два эффекта, описанные AK и Manwe
для NBUG. У ВМ2 при байтовой записи с сохранением старшего байта
операнд читается из PC1, а старший байт берётся из PC2, который уже
продвинулся на слово при предвыборке. Поэтому ADCB PC с C=0 по 000374
даёт 000776, а BISB R0,PC при R0=0 по 003374 даёт 003776.
MOVB и MFPS в регистр записывают полное слово со знаком.

В профиле `vm2` при `bus_sync = 1` у MUL, DIV, ASH и ASHC с явным приёмником PC
и регистром источника R0…R6 предвыбранное по последовательному адресу
слово исполняется с новым PC. В тесте MUL R0,PC по 001000 при R0=2
даёт 002004. На шине видны 001002 (INC R1), затем 002006 (INC R2).
Выборки по 002004 нет. У буфера `fetch_address` хранит адрес исполнения,
а `fetch_word` — уже полученный опкод, поэтому снимку хватает прежних полей.
При переполнении DIV регистры результата остаются прежними.
Для индексного источника тест отдельно проверяет выборку за смещением
и чтение литерала следующей команды уже из нового потока.
Обе версии NBUG используют регистровый источник R0. Вариант с индексом
следует тому же правилу, отдельного замера на плате нет.

На фотографии запуска `RU FD0:NBUG6` под RT-11 на реальном ПК-11/16
все десять результатов совпадают с прогоном в eCat3. NBUG6 сообщает
«ОТСУТСТВУЕТ» для ошибки предвыборки `@PC`, записи с отличием в бите A00
и модификации CPSW в HALT при DIV. Для предвыборки `-(PC)` и `@-(PC)`,
байтовой записи в PC и исполнения команды после MUL, DIV, ASH и ASHC
с приёмником PC результат «ПРИСУТСТВУЕТ».

При сверке с NBUG.SAV и NBUG6.SAV под RT-11 нужно учитывать границы
самих проверок. После MOV -(PC),R0 и MOV @-(PC),R0 программа проверяет
только ненулевой R1. Сколько раз исполнились INC R1 и следующий BR,
по надписи «ПРИСУТСТВУЕТ» установить нельзя. В полной версии по 001362
идёт запись в адрес следующей команды 001364. Слово 005201 по 001366
служит литералом для MOV #005201,R0, но при возврате на 001366 само
исполняется как INC R1. В этом случае NBUG отмечает ошибку адреса
прерывания. Проверка зависит от момента запроса. Её нет в NBUG6.
Последняя проверка CPSW выполняет DIV R0,R0 с нулевым делителем в HALT
и читает бит V в копии PSW. Успешный DIV R0,PC проверяется отдельно.

В `traced_rtt` два RTT подряд возвращают управление на 002006 и 002010.
Для всех четырёх сочетаний T в двух кадрах второй RTT занимает 80 CLC.
После отпускания DIN 002010 на T542 следует SYNC 002012 на T548.
При T=0 после второго возврата записей нет, при T=1 NOP сохраняет
по 040106 и 040104 соответственно 000020 и 002012 перед чтением 014.
Порядок выборок сверен с cpu11 на статической памяти. Времена в T
относятся к модели DRAM ПК-11.

При программном FIS (075000–075037, SEL без бита 0200) `on_fis_entry`
вызывает тот же префикс при `bus_sync = 1` до смены карты, без события
отладчика `catch(halt)`. Для проверки в опыте с RTT выше вместо HALT
поставить 075000 или 075017. По cpu11 от отпускания DIN по A+2 до первого
DIN SEL проходит 3 CLC. Первый SEL длится 3 CLC, через 14 CLC начинается
второй на 4 CLC. Через 13 CLC после него идёт SYNC по SEL+010, через
9 CLC после отпускания этого DIN — SYNC по SEL+012. Оба SEL безадресные,
без обращения к mapper. При поздней самомодификации отсчёт до повторного
SYNC A+2 идёт от отпускания перечитанного опкода (3 CLC).

В `traced_halt` при RTT на 002006 и 157776 адресные чтения вектора
начинаются соответственно на T488 и T688 при старте команды на T382.
Разница 100 CLC складывается из замены 12 CLC занятого DIN в DRAM
на 112 CLC без ответа. До границы команды после второго слова
вектора проходит ещё 12 CLC, затем 3 CLC до первого SYNC обработчика.
При SEL с битом 0200 выполняется обычная ловушка резервной команды
через 010 в USER с двумя записями в стек.

Сверка с В1 по восьми повторам каждой формы после JMP, HALT, R0=1,
R1=040002, начальное слово 0. Ниже интервалы между границами исполнения
в CLC, первое значение и семь одинаковых следующих. Старт RAM 040400
при 71 CLC, ROM 001014 при 69 CLC. Это отдельные серии без вычитания
накладных расходов. Период установившихся выборок A+2 в каждой такой
серии тот же.

| Форма | RAM | ROM | В1 |
|---|---|---|---|
| MOV R0,(R1) | 32 / 32 | 26 / 24 | 24 |
| ADD R0,(R1) | 48 / 48 | 34 / 40 | 24 |
| CMP R0,(R1) | 36 / 32 | 22 / 24 | 16 |
| NOP | 16 / 16 | 12 / 12 | 8 |

У предвыборки в RAM запрос на p6 уже пропустил p3, и до ответа проходит
целый слот. ADD занимает ещё два раздельных обращения к данным. ПЗУ
убирает ожидание окна у предвыборки. Сходится с В1 установившийся MOV
из ROM, остальные числа отличаются. Условия исходных измерений В1 неизвестны.
При `bus_sync = 0` RESET занимает 1030 + (7 + reply_delay), WAIT при входе
8 + (7 + reply_delay), затем по 8 CLC. При 2 и 5 это 1039/1042 для RESET
(В1 даёт 528) и 17/20 для WAIT. Эти оценки не добавляются к шаблонам.

При `bus_sync = 1` WAIT и RESET выполняют реальный DIN по A+2 в исходной
карте. Слово и возможный тайм-аут отбрасываются, побочный эффект остаётся.
В опыте `idle_poll` после RTT код 000001 или 000005 берётся из IMR по
161002. Отпускание DIN на T382, SYNC 161004 на T388, DIN на T390,
Poll при ответе D35 на T396. При поздней коллизии отсчёт до SYNC
начинается от отпускания повторного DIN опкода. Для входа в WAIT
без принятого запроса сохраняется нижняя оценка в 8 CLC плюс максимум из `7 + reply_delay`
и времени до данных опкода. Шаг заканчивается не раньше отпускания A+2.

На стенде cpu11 с SEL=0 без перекрытия с предыдущей командой от раннего SYNC до активного фронта INIT
проходит 3 CLC, импульс длится 104 CLC (T394…602 в этом опыте).
Фронты проходят внутри ожидания ответа, если оно достаточно длинное.
При T=0 следующий SYNC того же A+2 идёт через 1034 CLC от раннего,
если не принят внешний запрос. За 3 CLC до него заканчивается шаг RESET.
При статическом ответе от SYNC опкода до его отпускания проходит 5 CLC,
до раннего SYNC ещё 3, итого между SYNC исполняемых опкодов 1042 CLC.
Ориентир 528 из В1 остаётся неподтверждённым. Измерений Н1806ВМ2 нет.

У двухоперандной команды с источником (PC) и приёмником R0…R6
идут три DIN по одному адресу. Первое слово уже декодируется, второе
служит операндом. Третье заменяет первое, только если RPLY принят
сразу. Это видно при замене 000005 на 000240 перед третьим DIN.
Для RESET фронт INIT приходится на 10 CLC от начала третьего DIN.
При немедленном ответе импульс длится 104 CLC. Если DIN отпущен
через 6 или 8 CLC, длительность составляет 106 CLC, а при занятой
до фронта включительно шине — 96 CLC. Это интервалы модели cpu11.
До фронта поле и ключ снимка `fetch_init_delay` хранят остаток
в 4 или 2 CLC от отпускания задержанного DIN. При уже активном INIT
действует тот же `reset_fall`, что и при записи.

В `reset_after_pc_source` после RTT при задержке D35 в 3 CLC
и отпускании опкода в T510 команда MOV (PC),R1 даёт третий DIN T574…590,
INIT T594…806, SYNC T596 и T2660, Poll T2716. IR4 в T2718 остаётся
в IRR. У TST (PC) повторно читается приёмник, INIT идёт в T602…810.

Если RESET уже выбран перед последней записью, INIT поднимается через
4 CLC от начала DOUT и держится 102 CLC. Это относится и к DATIO.
При быстром ответе фронт приходится на хвост записи, при медленном он
может опередить RPLY. Ранний SYNC A+2 ждёт освобождения шины. Повторный
SYNC после RESET идёт через 927 CLC от снятия INIT.
При перезаписи опкода, трассировке предыдущей команды или принятии
прерывания раннего INIT нет. Решение о входе в RESET принимается на
фронте INIT. Между командами снимок хранит абсолютный срок снятия
`reset_fall` в единицах очередей ВМ2, уровень линии и уже проведённый
опрос (`no_poll`). Правка PC в отладчике сбрасывает очередь и снимает INIT.

В `reset_after_write` от отпускания 002016 после RTT в T510 команда
MOV R0,(R1) даёт DOUT T558, INIT T566…770, два SYNC 002022 в T580
и T2624. При IR4 в T2700 чтение Poll в T2684 возвращает 0. После
INC (R1) или MOVB R0,(R1) INIT активен T594…798, Poll читается в T2716.
Если на DOUT по 160000 ответа нет, cpu11 всё равно выдаёт INIT.
От DOUT до отпускания проходит 109 + 1024 CLC, ещё через 9 CLC
начинается DIN SEL длиной 4 CLC. Вход через 004 сохраняет PC опкода
RESET, без выборки A+2.

На ВМ2 WAIT с установленным T остаётся в ожидании. В проверке
`traced_wait` после RTT и WAIT по 002006 процессор удерживает PC=002010
и SP=040204. После начала DIN по A+2 опросы идут с +4 CLC через каждые
4 CLC. Для EVNT учитывается дополнительная защёлка за 2 CLC до опроса.
На ПК-11 этот вход не подключён. На синтетическом стенде выборка идёт
по f1. Импульс от +1 до +2 после NOP теряется, до +3 принимается.
INIT сбрасывает запрос, удерживаемый уровень после снятия INIT снова
виден на f1. Поле `evnt_armed` хранит готовность к новому фронту.
Срок следующего опроса сохраняется в `timing_wait_poll`. При принятом
запросе шаг можно закончить раньше обычного, но только после отпускания DIN.
В стек по 040202 и 040200 попадают PSW (включая T)
и 002010, затем читается вектор 100. Промежуточного входа через 014 нет.
Порядок подтверждён на cpu11. Длительность входа в WAIT выше остаётся
оценкой.

Если RTT восстановил T и следующая команда — RESET, при `bus_sync = 1`
повторную выборку A+2 заменяет безадресный DIN SEL. В `traced_reset`
от отпускания опкода RESET до SEL проходит 1036 CLC, сам SEL занимает
4 CLC, через 9 CLC начинается запись PSW. Далее идёт вход через 014
по оставшимся шагам `F2_INTERRUPT`. При повторном тайм-ауте стека
до входа в HALT 174 учитывается только остаток времени.

Серия из RAM в HALT с 040400 после JMP, начало 95 CLC, R0=512
(десятичное), R1=041400, R2=044000. Для SOB R0,. интервал обычного
прохода и выхода 32/16 CLC, с MOV (R1)+,(R2)+ перед SOB 88/72,
с MOVB 96/80. Итого 16368, 45040 и 49136 CLC против 12280, 28664
и 32760 в В1. На 256 проходов меньше разности составляют 8192,
22528 и 24576 CLC. Последний SOB не выбирает цель. У MOVB добавляется
чтение приёмника для DATIOB. На 512 проходов реально наблюдаются
1023, 2047 и 2559 чтений соответственно.

<a id="pk11-bri-3f"></a>
### Н1806ВМ2. Предвыборка в AK и BRI2 на Союз-Неоне RDC

30.12.2026, Н1806ВМ2 3F, RT-11. По два запуска каждого SAV с HD1,
файлы сверены обратным чтением. В `docs-external/Souz-neon/bugs/BRI/`
лежат запись наблюдений `Revzin.txt` и пять кадров с видеовыхода.
`BRI2-AK.png` одновременно показывает ранее напечатанную таблицу BRI2
и второй запуск AK. Для сравнения в eCat3 4.6.1 использованы
`pk11-16.cfg`, 1 Мбайт, `timing = vm2`, DEMO на FD0 и программы на FD1.

В [последовательности AK](souz-neon-vm1806-plan.md#n09) в обоих пусках
на плате пульт V1.a показал те же регистры, что на УКНЦ с 1801ВМ2.
АР2 возвращала в RT-11. Все числа в дампах восьмеричные.

| AK после HALT | R0 | R1 | R2 | R3 | R4 | R5 | SP | PC | PSW |
|---|---|---|---|---|---|---|---|---|---|
| Н1806ВМ2 3F | 005201 | 2 | 1 | 1 | 0 | 1 | 001000 | 001022 | 000200 |
| eCat3 vm2 | 014702 | 1 | 1 | 1 | 1 | 1 | 001000 | 001022 | 000200 |

После замены `MOV (R1),(R1)` по 001012 на NOP (AKNOP) или INC R2
(AKINC) плата вернулась к приглашению RT-11 без вывода и пульта.
В eCat3 с `vm2` пульт открылся в обоих случаях. Пропуск HALT на плате остаётся
гипотезой. Кадры не показывают выборку слова 001020 и вход в HALT.

**BRI2.** Адрес A указывает на `MOV src,R1`. В каждой группе идут
`(PC)`, `-(PC)`, `@-(PC)` (011701, 014701, 015701). Ниже показаны
четыре следующих слова и напечатанные значения в порядке R2, R3, R4, R5.
Обе формы автодекремента дали одинаковые результаты внутри каждой группы
на каждой машине. Все шесть контролей `(PC)` совпали. С учётом RAM1
совпали 8 из 18 строк. Первая разница в ORD по 001160.

| Группа | A для трёх форм | Слова после MOV | (PC), обе машины | Обе формы с декрементом, 3F | Те же формы, eCat3 vm2 |
|---|---|---|---|---|---|
| ORD | 001076 001160 001242 | 005202 060204 005203 005205 | 1 1 1 1 | 0 0 3 1 | 2 1 2 1 |
| ADD | 001324 001406 001470 | 060002 060204 005203 005205 | 1 1 1 1 | 0 0 3 1 | 2 1 2 1 |
| RAM | 001552 001634 001716 | 005202 061003 005204 005205 | 1 1 1 1 | 1 2 1 1 | 2 1 1 1 |
| RAM1 | 002000 002062 002144 | 061003 005202 005204 005205 | 1 1 1 1 | 1 2 1 1 | 1 2 1 1 |
| ASH | 002226 002310 002372 | 005202 072300 005204 005205 | 1 2 1 1 | 1 4 1 1 | 2 2 1 1 |
| LIT | 002454 002536 002620 | 005202 012703 005204 005205 | 1 005204 0 1 | 1 012703 1 1 | 2 005204 0 1 |

В начале R2–R5 нулевые, кроме R3=1 в ASH. R0=1, в RAM и RAM1 он
указывает на слово 1. Перед MOV стоит NOP. В RAM и RAM1 переставлены
`INC R2` и `ADD (R0),R3`. В ASH сдвиг `ASH R0,R3` даёт 4 вместо 2.
В LIT у `MOV #005204,R3` в R3 оказывается опкод 012703, а R4=1
согласуется с исполнением литерала 005204 как `INC R4`. Простое
повторение первого слова после MOV этих результатов не объясняет.

**Граница измерения ORD и ADD.** Программа исполняет четыре NOP, затем
сохраняет R2–R5 четырьмя MOV с адресацией относительно PC. Печатается
таблица, изначально заполненная нулями. При A=001160 сохранение R2
начинается по 001202 (010267), смещение 001666 лежит по 001204, а по
001206 уже стоит 010367 для R3. Если PC смещён на слово, может пострадать
само сохранение. Поэтому по полям 0 0 нельзя требовать обнуления регистров
в модели. Результат 3 в поле R4 согласуется с суммой 1+2 при двух
исполнениях `ADD R2,R4`. Точный порядок исполнения требует трассы.

#### Как это воспроизводится в `vm1806`

На штатной DRAM после `MOV -(PC),Rn` по A декодер уже принял слово A+2,
когда в БРИ приходит повторный DIN по A. В `live_retire` сохраняются оба
слова. У `@-(PC)` между указателем и повторной выборкой есть ещё чтение
операнда. Поле `fetch_address` связывает опкод с видимым PC при следующем
шаге. Адрес фактического DIN смотрите в `mmu.din`. В `fetch_buffered` бит 16
означает готовое второе слово, в том числе нулевое. Снимок сохраняет оба слова.

В `live_tail` короткая регистровая команда, смена флагов и невзятый
условный переход передают готовое слово в декодер. Новая выборка остаётся
в БРИ. Для двух INC получается A, A+2, A, A+4, A+2, A+4. Второй MOV
читает операнд уже по A+2. Дальше PC опережает поток на слово. Взятый
переход восстанавливает соответствие, прерывание сохраняет смещённый PC.
При обращении к памяти, чтении расширения или долгой операции EIS новое
слово вытесняет прежнее. Это правило для проверенных форм на DRAM.
Граница по задержке ответа взята у ВМ2. Физический результат на быстрой
памяти неизвестен. Регрессии — `pk11-vm1806-decrement` и `pk11-vm1806-indirect`.

С DEMO на FD0 и пробами на FD1 совпали показания пульта AK и все 18 строк
BRI2. У AK обращение к памяти при исполнении 011111 вытесняет 005204.
У AKNOP и AKINC в эмуляторе HALT по 001020 исполняется во всех случаях,
но CPC равен 001024 вместо 001022. Вход по вектору 170 ведёт на 001550.
ВПО возвращает управление на 001024, затем идут MTPS и EMT 350.
На плате подтверждён только видимый выход этих контролей.

В ORD по 001160 перед сохранением R2–R5 равны 2, 1, 3, 1.
Слово 001666 вытесняется. Расширением MOV становится 010367 по 001206,
первый DOUT уходит на 011577. Слово 001664 исполняется как BEQ
при Z=0. Первые две ячейки сохраняют начальные значения, что видно
в локальном контроле с ненулевыми метками. С BR по A+012 все четыре
записи идут в таблицу. Эти промежуточные шаги проверены по модели.

<a id="vm1806-ash"></a>
### Н1806ВМ2. Запись ASH в PC

В `vm1806` при исполнении `ASH Rn,PC` (R0…R6) по A на момент записи
результата в БРИ уже есть опкод A+2. Адрес A+4 взят из прежнего PC2.
По CPUTST V3 № 18–23, 55–62, 64 дальнейшее исполнение зависит от опкода
A+2. Видимые результаты приведены в программе. Объяснение через PC1, PC2
и БРИ опирается на внешнюю модель, см. `pc_eis`, `pc_lost`, `pc_old`.

* PC в качестве регистра источника или приёмника, взятый переход и
  программная ловушка отменяют запись в PC. Условие перехода проверяется
  по NZVC сдвига. При A=030404 и R4=1 после `ASH R4,PC` команда
  `MOV PC,R5` даёт 030410. Затем `INC R0` и IOT оставляют в кадре 030414.
  IOT или TRAP сразу после ASH сохраняют 030410.
* При перестановке INC и MOV адреса опкодов остаются 030406 и 030410,
  но MOV видит результат сдвига 061014. Следующий DIN идёт по 061014,
  IOT сохраняет 061016. Невзятый переход также сохраняет результат.
  При нулевом сдвиге с двумя INC выборка возвращается на первый INC.
* Литерал и смещение берутся по 030410. У `MOV 2(PC),R5` база уже
  061014, адрес операнда 061016. У `MOV (PC),R5` адрес операнда ещё
  030410, прочитанное слово 005200 исполняется как INC, затем DIN по 061014.

В `live_tail` решение принимается по декодированной форме слова из БРИ.
`fetch_address` и PC на паузе указывают на опкод. Если запись сохранилась,
пара полей снимка `fetch_pc2` и `fetch_pc2_words` задаёт адрес продолжения
и остаток в словах (2 или 1). В USER этот адрес виден в CPC.
`advance_pc` считает потреблённые слова, включая расширение, а `live_prefix`
и `live_stream` выбирают адрес следующего обмена. При замене PC отладчиком
предвыборка вместе с продолжением сбрасывается.

Проверки — `pk11-vm1806-ash` и `pk11-vm1806-ash-stream`.
У `ASH PC,PC` выборка возобновляется с результата. Для `ASH 2(R3),PC`
по 001000 со счётчиком 1 смещение занимает первое слово потока.
В RTL и `vm1806` после чтения счётчика выбирается 002010. Профиль `vm2`
сохраняет опкод 001004 и берёт его литерал по 002012 (`pk11-vm2-pc`).
Для индекса есть только прогноз RTL. В RTL также видно повторное чтение
после MOV, CMP и ADD с регистровым источником PC, в том числе у MOV
без предшествующего ASH. В eCat3 этого повтора нет. Физическая трасса
не проверена, время по-прежнему задают шаблоны КМ1801ВМ2.

<a id="vm1806-eis-pair"></a>
### Н1806ВМ2. Две записи в PC у MUL, DIV и ASHC

У пары R7 и R7|1 оба результата попадают в PC. При ранней выборке
следующий опкод A+2 уже принят. Внешняя модель объясняет порядок
исполнения в CPUTST V3 № 24–30, 63 и PCTST V2 № 21–28, 34–37
двумя последовательными записями. Первая задаёт адрес ещё одного
слова, вторая задаёт продолжение потока.

| Команда | Адрес первого слова после A+2 | Продолжение |
|---|---|---|
| MUL | старшее слово произведения | младшее слово |
| DIV | остаток | частное |
| ASHC | старшее слово сдвинутой пары | младшее слово |

При A=030404 и R4=2 после `MUL R4,PC` исполняется INC R0 по 030406.
Если по нулю стоит INC R3, выполняется и он. Затем IOT по 061014
сохраняет 061016. Если по нулю сразу IOT, в кадре 061014.
У ASHC со счётчиком 0 оба результата равны 030406, поэтому INC R0
исполняется трижды. При отказе DIV обе записи запрещены, поток
остаётся последовательным. У непосредственного и индексного источников
слово A+2 занято операндом или смещением, следующий опкод выбирается
сразу по конечному PC. Для индекса это прогноз RTL.

Как у [ASH](#vm1806-ash), опкод A+2 может отменить последнюю запись.
У MUL из примера MOV PC,R5 на месте INC R0 даёт ноль, BR +1 переходит
на 000002. Если по 030406 стоит NOP, а MOV PC,R5 по нулю, R5 получает
061014. Повторный DIN после MOV с источником PC виден только в RTL.
Физический порядок стробов не проверен.

Первый результат из `pdp11core` нужен до `live_tail`. Дальше оба адреса
ведёт тот же `StreamPC`, что у ASH. В снимке при `fetch_pc2_words = 2`
необязательное поле `fetch_pc2_first` заменяет адрес `fetch_address + 2`.
Ноль допустим. При отмене последней записи остаётся одно слово,
`fetch_pc2` содержит первый результат. Проверки — `pk11-vm1806-eis-pair`
и `test_vm1806_mul_state`. У [штатного ВМ2](../../tests/scripts/pk11-vm2-pc.ecat)
сохраняется прежняя модель одного опкода.

<a id="vm1806-refetch"></a>
### Н1806ВМ2. Запись в предвыбранную команду без прерывания

Пусть A — адрес уже выбранного опкода. По описанию наблюдения на машине
в README архива `vm1806-emulation` за W(A) сразу следует R(A).
В RTL на `MOV (R0),(R0)+` между ними есть R(A+2), даже когда время
совпадает с NPRF. Первичной записи шины в архиве нет.

`Vm2Plan::retire` сравнивает разряды 15…1, как `cmp_hit` в RTL.
Запись слова по нечётному адресу и запись любого байта портят тот же
опкод. При позднем обнаружении записи (`F2_REFETCH`) в `vm1806`
`live_refetch` сбрасывает признак готовности слова и оставляет чтение A
обычному заполнению буфера в `live_access`. Новое слово определяет, что
произойдёт с A+2. Для приёмника `(PC)` сохраняется перечитывание в конце
пишущей команды. Если запись предшествует первой выборке A, как в CPUTST
№ 43–46, дополнительного перечитывания из-за коллизии нет.

[Тест](../../tests/scripts/pk11-vm1806-refetch.ecat) ставит после 157776
второй адрес регистра буфера накопителя. После замены DEC R2 на INC R2
по 157777 видны DIN 157776 с новым словом и один DIN 160000.
Указатель буфера увеличивается на один. В штатной карте 160000 без ответа.

В NPRF № 3–5 для записи мимо буфера и попадания по чётному и нечётному
адресу получены 32, 56, 56 CLC, как в `prefetch1806.py`. В RTL после
перекрытого DOUT успевает пройти отменённая выборка, затем до нового
запроса проходит 10 CLC (IA76, IA36, IA76). В `live_refetch` её длительность
оценивается по окну памяти опкода без обращения к соседнему устройству.
Это гипотеза для одного ответчика. При смене области памяти длительность
не подтверждена. Для динамического WaitSource такой оценки нет.
В № 7, 10 и 12–26 при источнике `(PC)` остаётся
дополнительное чтение после операнда относительно RTL. Порядок этих
чтений на машине требует отдельного замера.

<a id="vm1806-pfi"></a>
### Н1806ВМ2. Прерывание при записи в предвыбранное слово

Пусть A — адрес следующей команды, уже выбранной до DOUT по A.
В USER с SEL существенны два момента. Их удобно различать на
`MOV R2,(R3)`, который записывает по A тот же опкод `MOV #005201,R0`.

- Если HALT уже выбран опросом пишущей команды, в CPC остаётся A.
  Если HALT появился после этого опроса и активен перед повторной
  выборкой, в CPC попадает A+2. После STEP слово 005201 исполняется
  как INC R1. В `live_refetch` второй случай определяется по уровню HALT
  на границе команд при `F2_REFETCH`. Обычная запись операнда по A+2
  такой проверки не вызывает.
- Если запись исполнялась сразу за пультовым STEP и при её опросе
  выбран VIRQ, DOUT завершается, но ни записи кадра, ни IAKO нет.
  `k1801vm1::execute` устанавливает `context.stop`. Устройства продолжают
  получать такты, HALT процессор не выводит из остановки. Помогает DCLO.
  ВН59 управляет входом HALT, а VIRQ на ПК-11 задаётся отдельно нулём
  на PC3 порта 161034. При P=1 VIRQ маскируется. При записи мимо A
  незамаскированный VIRQ ведёт через кадр USER и безответный IAKO
  к SEL+274, откуда программа пульта может передать управление по 100.

Основание — описание трасс RDC от 28.12.2026 в `docs/errata.md`
архива vm1806-emulation и PFITST. Первичных трасс в комплекте нет.
Граница раннего и позднего HALT различима в RTL. Положение опроса в
CLC для Н1806 пока не установлено. Дополнительное чтение A+2 в RTL
при позднем HALT не воспроизводим без подтверждения на шине.
Вопреки комментарию в RTL, `dead_set = virq_now & buf_bad` срабатывает
и без STEP. При ещё более позднем VIRQ `dead_arm` может дождаться
записи PSW в стек. Для этих двух вариантов и для EVNT остановка на
плате не подтверждена, в профиле её нет.

[Проверка](../../tests/scripts/pk11-vm1806-pfi.ecat) подаёт запрос
через свободный IR6 ВН59 и меняет PC3 гостевой программой. В снимке
достаточно прежних полей `no_poll` после STEP, `timing_flags` и
`bus_poll` при коллизии и `stop` после остановки.

### Н1806ВМ2. Чтение трассы внешней модели

Из корня проекта можно проверить главную ПЛМ без сборки Verilator.
[Декодер](../../tools/vm1806-timing/plm.py) принимает явный путь к каталогу
CPU из локальной копии vm1806-emulation и четыре восьмеричных входа.

~~~sh
python tools/vm1806-timing/plm.py "$CPU" --decode 000240 0 0 72
~~~

Без `--decode` выполняется только сверка. В `1806/1806VM2PLM.TXT` номера
термов десятичные (010–189), входы от старших битов к младшим идут в порядке
`ir,ix,ri,ia`. В `out/vm1806_plm.v` номера 0–9 выключены. Прямые выходы
`sp` — 21, 22, 23 и 30, остальные инвертированы. Полярность задаёт интерфейс
RTL. В примере для NOP срабатывает терм 164, `sp=0x0fcffffef5`, поле следующего
адреса `na=30`. При сбросе и аварии обмена логика ядра переопределяет адрес.

В `sim/cpu11/top.v` считайте фронты `irs`. В этот момент новое слово уже
в `u.breg`, а `ir` ещё может содержать предыдущую команду. В простом ряду
USER при выборке NOP по 001000 на первом фронте `irs` наблюдались
`pc` (PC1) = 001002 и `u.pc2` = 001004. Входы ПЛМ для этой команды
снимайте при `mcs` после загрузки `ir`. Для чтения SEL процессора смотрите
`istb` с `una=1` и ответ `ivec/iack`. При `una=0` принимается вектор.
Линии `sel[1:0]` выбирают байты Wishbone. Привязка этих стробов к физической
шине требует отдельного измерения.

#### Формы Н1806ВМ2 по трассам Wishbone

[Съём](../../tools/vm1806-timing/capture.py) требует локальной копии CPU из
vm1806-emulation, Python 3, Verilator, make и C++. Из корня проекта в POSIX
задайте `CPU` как путь к этой копии и `W` как существующий каталог для результатов.
Каталог `traces` должен быть новым. [Генератор](../../tools/vm1806-timing/forms.py)
читает только CSV из него. `--check` повторяет расчёт и сравнивает байты без записи.

~~~sh
python3 -B tools/vm1806-timing/capture.py "$CPU" "$W/traces"
python3 -B tools/vm1806-timing/forms.py "$W/traces" --output "$W/forms.json"
python3 -B tools/vm1806-timing/forms.py "$W/traces" --check "$W/forms.json"
~~~

Это прототип для коротких программ, в ядро он не подключён. В копии `tbw.cpp`
только для предвыборки по 001016 меняются фаза и минимальная задержка ответа.
Ключ опыта — период, фаза и минимум в CLC. У остальных слов фаза 0, минимум
чтения 2, записи 0. В CSV числа десятичные. В JSON адреса, данные, опкоды и
`ia` восьмеричные. Начало отсчёта — пятый фронт `irs` (опкод по 001014).
`mcs` хранит такт, ia, ix, ri. `go` показывает, когда началась операция.
Выдача адреса `address` предвыборки может предшествовать началу команды.
`next` — первый обмен следующей формы, учитывайте его один раз.

* В строке n сигналы сняты после фронта. Стенд выбирает `reply` в конце
  этой строки по фазе памяти, процессор принимает `ack` на n+1. Направление,
  адрес и данные берите при `reply`. При `ack` чтения DATIO уже виден WE.
* На проверенных путях строб чтения начинается в более поздний из моментов
  `address + 1 + x_dly` и `ack_пред + 3`. Для чистой записи второе ограничение
  равно `ack_пред + 9`. Для записи DATIO сохраняется адрес чтения, строб идёт
  в `ack_чтения + 5`. В строке ACK счётчик `since` уже равен 1, `gap` ещё 9.
  Эти смещения относятся к Wishbone. Электрические SYNC и RPLY не измерены.
* Для HALT, PSW=400 в опыте 8-0-2 после NOP у MOV R0,(R1) следующий `irs`
  наступил на +12, строб записи на +16, приём ответа на +23. Время до
  следующего `irs` зависит от соседей. В ряду одних таких MOV получается
  24 CLC на команду. Прибавление к этому числу ожидания памяти учтёт его дважды.
* Ключи `F2_CC_CLEAR`, `F2_DOUBLE` и `F2_BR_TAKEN` различают проверенные
  опкоды. Для шага 73 нужны ещё `fl_last` и `direct1`. При обоих нулях
  до следующего `go` 8 CLC, иначе 6. При EVNT после NOP и ADD R0,(R1)
  прерванная выборка завершается, слово отбрасывается. У ADD завершается
  также запись. До входа по 100 надо сохранить эти зависимости независимо
  от ключа `F2_INTERRUPT`. Случаи с другими источниками прерывания, байтами,
  адресацией и сменой карты требуют отдельных трасс.

#### Стенд платы Н1806ВМ2 (`board1806.py` и `tbboard.cpp`)

В копии vm1806-emulation от 30.12.2026 счётчик D55 начинает с p0.
Для номера фронта `n` от нуля и подшага `h=0,1` фаза после `b.clk()`
равна `(2*n+h+1) mod 16`. Стенд сдвигает начало DIN на `q`, DOUT на
`qw` шагов по 62,5 нс от запроса Wishbone. Он берёт ответ в конце
второго подшага и подаёт ACK на следующий фронт. Все 1242 времени
совпали при 12 сочетаниях (`q=1…4`, `qw=0…2`). Это диапазон модели.
На адресах от 160000 стенд просто отсчитывает задержку `rc`, а ниже
всю память обслуживает D55. Отдельного пути РР1 и декодирования
161xxx у D35 в этом опыте нет.

**Проверяйте переключатель MFUS.** Для `vm1806` скрипт передаёт
`-DNOTACTS`. Поэтому последний аргумент стенда игнорируется даже
в серии с подписью «без задержки в ядре». Без макроса код обращается
к отсутствующему полю `dly_alt_rd`. Задержка реализована через
`x_alt`, `alt_got` и `alt_cnt`. Чтобы отделить её от задержки платы
на локальной копии, сохраните выбор карты через `asel` и сравните
штатный возврат с обычным путём чтения (`x_alt=0` при `x_start`).
При `qw=rc=alt=0` и `q=1` время MFUS меняется с 24 на 16 CLC,
при `q=3` остаётся 24 CLC. В обоих случаях `rdat` приходит на три
такта раньше. При `q=3` следующая выборка всё равно ждёт тот же слот.

## УК-НЦ memory timing (`uknc-ram-timing`)

Both УК-НЦ processors run `timing = vm2`; their RAM answers through a `uknc-ram-timing` device named by `wait` (`ppu-mem` on `plane0`, `cpu-mem` on `cpu-ram`). Machines were built with two versions of a gate array (timer, keyboard and the like; not the video controller), the early К1515ХМ1-031 and the revised К1515ХМ2-001, and the ПП runs its memory differently on them; there is no netlist of the memory side: the model is fitted to the times measured on two real литера 7 machines, one with each («001» and «031» (Alex_K's tests from UTEST.DSK, about 12 000 numbers a machine; before them TSSPD by Titus and Patron's tables on the 031; `tools/uknc-timing/README.md` has the data, the bench and the fit, `slow-uknc-alexk-*`, `slow-uknc-tsspd` and `slow-uknc-patron-*` the check - their references are the emulator's screens, which catch a silent change, not the machine's numbers). `tools/uknc-timing/run_utest.py` runs the whole disk through MCP and reads the screens; `alexk.py` compares.

- **A memory cycle starts on a point of the controller's grid**, at or after the strobe (`setup` before it) and after the previous cycle of the same processor has let the memory go; RPLY comes `reply` after that point, and the cycle keeps the memory for `read` / `write` / `write_byte` / `rmw_write` / `rmw_write_byte` ns
- **The two machines differ, and the ПП cannot be averaged**: the ПП is synchronous to the 640 ns grid, both give it multiples of 4 clocks, and with the ХМ2-001 it reads 4 clocks faster than with the ХМ1-031 (MOV R0,R1 16 against 20). A model in one phase behaves as one machine or the other; a fit averaged over phases reaches the mean only on paper, since the emulator sits in one phase. `ppu-mem` is fitted to the ХМ2-001, as the worst of the four phases (0.8 clocks on the tables; the 031 set, 0.4 on it, is in the config comment). The ЦП's crystal drifts against the grid, so its fit targets the mean of the two (two-operand tables 1.6-2, OP1 0.7, branches 1.1), weighted by groups - the 1728 two-operand forms would otherwise outvote the register forms: MOV R0,R1 13.7 (13.7 and 11.9), MOV R0,(R1) 32 against 35.2 on both is the price
- **ROM and registers answer through the controller too**: the ПП reads them in 28 clocks (001) or 32 (031), not 24. The `wait` of `ppu-mapper` itself, which every device without a `wait` of its own answers with (`k1801vm1::wait_of()`, the same for the 8088), is `ppu-wait`, a `wait-map`: the channels are shared with the ЦП, which gets them at once, so the wait belongs to the bus, not the device, and it differs by address, not by device (Alex_K's PRDWR/PRDWR1): writes to 177010, 177012, 177030-177053 take 8 clocks longer than to other registers, 177024 4 longer (001); on the 031 reads are 32, writes to channels 28, to the controller's registers 32/36/40, and their read-modify-write 4 longer. The first two ROM chips (100000-137777) fetch slower than the others on both (001: a read 32 against 28; 031: reply 560 keeps the read at 32): this is what made the ПП tables 0.8 (001) / 1.4 (031) clocks fast - the ПП interrupt handlers run there - and PSOB1 (SOB at 170624) is not touched by it. `wait-map` passes the cycle's address to the source: `WaitSource::wait_cycle()` always had it. On the ЦП only the СА and С2 (176560-176577) are slow, 30.7 against 25.6 (`cpu-io`), and the data register 176642 of `cpu-indirect` is a cycle of the ЦП RAM (`@data[0] = planes12 {wait = cpu-mem}`: the device points `wait_source` at the register it was last accessed at, which the ВМ2 asks right after the cycle). The ПП executes most of its code from ROM, so this moves the whole machine
- **A source (PC) is read and then fetched again** (`VM2_PC_SRC_*` in `vm1_timing.cpp`): three reads where (R) has two, the step after starting a bus gap after that fetch, or its own gap less 4 when it has work of its own to wait for (the destination address from a code word: X(R), @X(R), a, @a, @#a; the fetch of the next opcode after CMP/BIT (PC),#n), a write strobing DOUT 5 after SYNC at most; a destination (PC) that is only read (CMP, BIT, TST) the same; when the fetch ends the form its tail has run out meanwhile, and so for the fetch after a write through (PC). tools/vm2-timing does not run these forms: `emit_inc.py` takes them from the (R) source with the same destination (a PC destination is a cycle of its own). On the chip model every destination matches on static and slow memory; Alex_K's OP2P1 went from 15-16 clocks off to 0.1-2.5, PRF from 12.6 to 2.5-4.5. What is left is silicon against the chip model (ADD (PC),(R1): the machine adds 20.6 clocks for (PC), the chip model and we 14)
- **Two ЦП effects of the УК-НЦ memory no model here gives**: a read-modify-write of a register (BIS R1,(R0) at 176640: 30.8 on the machines, 32.0 here and on the chip model with a memory that gives the machines' RAM rows) and the step of SOB R0,. (30.8, here 29.6, the chip model 28.6). Neither a refit of `cpu-mem` (the `reg` group and the SOB row of `fit_alexk.py`) nor `drift` moves them without spoiling the rest; it takes a measurement on the machine (the same loops with NOPs between copies)
- **Console instructions are timed as forms with the same bus traffic** (`vm2_console_form()`): RCPC/RCPS/WCPC/WCPS as MOV R0,R0, RSEL as a read without a wait, MFUS/MTUS as MOV (R5)+,R0 / MOV R0,(R5), START/STEP as MOV #n,R0 (one more read from the code memory); entry into the console by HALT is `VM2_HALT_ENTRY` (90), by an FIS instruction `VM2_FIS_ENTRY` (110), HALT no longer takes BPT's template (no stack). Alex_K's CHLT/PHLT/CHINT: 1-2 clocks
- **A trap through 004 or 010 runs the trap template** (`F2_TRAP`, BPT's): on both machines and both processors TRAP10+RTI takes as long as BPT+RTI, and TR4+RTI 116-125 clocks more - the wait for RPLY (`VM2_BUS_TIMEOUT`). They used to keep the legacy count and ran faster than BPT. `Vm1BusTiming::keep_last_data(4)` drops what the instruction did before the trap The two-read forms cannot be raised by the memory at all: on the machine a data read and a data write in one instruction cost less than apart (MOV (R1),R0 33, R1,(R0) 35, (R1),(R0) 50), while the model and the chip model with the same memory have (R1),(R0) 3-4 long and (R1),R0 1-3 short - the chip, not the memory No contention between the processors, the raster or refresh: the measurements show none
- **A WaitSource may tell cycles apart** (`wait_cycle()`, flags `WAIT_WRITE`, `WAIT_BYTE`, `WAIT_RMW`; the default calls `wait_states()`). Only `timing = vm2` passes the byte and RMW flags: `Vm1BusTiming::record()` keeps a byte flag, `write_byte()` of the core sets it. Every byte write of the ВМ2 is the write half of a read-modify-write, and on the ЦП that half keeps the memory far shorter than a separate write (`rmw_write`; fitted, and the model treats the halves as two memory cycles - why the second is shorter on the machine is not established)
- **The ЦП's own crystal is not locked to the grid, and an exact ratio is a trap**: 8 MHz against 640 or 320 ns repeats exactly, and a loop of equal instructions sits at one phase for good - MOV (R0),R1 ran 28.5 or 32 clocks by where the program began (the machine: 33.1). `drift = 100` lengthens the grid by 100 millionths so the phase walks through it every few milliseconds, as the two crystals do on the machine. The chip model on the bench shows the same: with the memory clock 0.3% off one way or the other, a form changes by up to 4 clocks, so a ЦП model better than a couple of clocks is not to be had this way
- **`late` is the rounding of RPLY against the ВМ2's edges** (0: a reply exactly on an edge is seen on it). The bench gives 0; with 1 a ЦП read released two clocks later and MOV R0,R0 took 15.4 clocks against 12.3
- **A cheap copy of the emulator's chain is in `tools/uknc-timing/emu_model.py`**, reading `vm2_timing_table.inc`: fitting on it took minutes against hours on the bench, and it reproduces the emulator's TSSPD screens to the hundredth. Change `release_vm2()`/`finish()` and it goes stale
- **JMP/JSR through a register have their own templates**: (PC), (R), (R)+, -(R) are measured with R3 pointing at the next instruction (MOV #,R3; SEC before each copy). JMP (PC) had none and ran the old formulas (17 clocks against 44 in the ПП); (R)+ used to be measured by a jump onto itself in `gen_x.py`, which put a data read into the template - JSR PC,(R0) 62.5 against 51-53 on the machines, the same as JSR PC,(PC) there
- **A (PC)+ destination has its own templates** (170 forms, `gen_all.py` used to skip them and `emit_inc.py` lent them (R)+, which lacks the fetch of the next opcode after the written word - Patron's (PC)+ column ran 12 clocks fast). The chip reads the word as a word of the instruction (`R_STREAM`) and then writes it; the emulator only writes it, so a stream step with no access recorded takes the memory of the next opcode (`finish()`)
- **A write into the prefetched next opcode is fetched again** (`Vm1BusTiming`, every ВМ2, the КЦГД too): through a (PC) destination the microprogram reads the opcode again right after the write (MOV R0,(PC); MOV R0,R0: 38 clocks static, 76 in the ПП as on the machine); through another register it finds out late - the next instruction runs its first cycle, waits 17 clocks, reads its opcode and the word after it again (`F2_REFETCH`, +30 static, TSSPD «пропуск» 144 against 148 in the ПП). Found on the chip model (`tb_uknc.v`); a write into the word after a 1-word instruction's next opcode (A+4) costs nothing
- **Not modelled**: the (PC)-source forms. Not a latch in the 031 (checked: MOVB (PC)+,R0 reads one word twice in a row on the chip and the machine charges three full reads, 59.99 ПП clocks): the real ВМ2 executes MOV (PC),Rn wrongly, by turns reading the next word and running the next instruction twice, or reading the word after it and skipping the next instruction (Patron's TSTPC photos: MOV (PC),R0; INC R0; MOV (PC),R1; INC R1 ... leaves R0 = 005202, R1 = 011702), so TSSPD's 30 clocks a copy is a buffer walked with gaps. The cpu11 model differs from the silicon there; emulating it would change what the instruction does, not its time; ROM and the registers of the ПП (answer at once - nothing measured)

## КМ1801ВМ3 timing (`timing = vm3`)

The ДВК-4 processor takes the time of each instruction from a table of forms (`vm3_timing_table.inc`, generated by `tools/vm3-timing`, whose README has the method): the steady-state period of each form repeated back to back on the chip model (cpu11 `vm3`), with memory replying `reply_clocks` CLC after DIN/DOUT. No cycle chain as on ВМ1/ВМ2: all ДВК-4 memory is one DRAM behind КР1801ВП1-119.

- **The ВМ3 does not halve CLC** (unlike the ВМ2): the model runs on both edges, the table is in CLC clocks
- **Time is not linear in the reply delay**: at a small one the bus hides behind the microprogram, at a large one the bus waits alone (MOV (R),@(R)+: 36, 43, 51 clocks at 2, 4, 6). The table holds the time at `VM3_REF_REPLY` (4) and what 2 more clocks add; another `reply_clocks` is corrected along that slope
- **Fetch-to-fetch is not an instruction's time**: the chip fetches the next word ahead, so with other instructions between the copies (DIV reloads its dividend) the fetch of the next one comes long before the DIV ends. The bench takes the period of the copies and subtracts the fillers (`FILL_FORMS` in `measure.py`); everywhere else the copies follow each other
- **The form programs were written for the ВМ2**, which has no odd-address trap: they store `#1` where later forms take pointers, and the ВМ3 trapped through 4. `tb_vm3.v` keeps the data area 060000-075777 read-only (pointers 070000) and sets no vector 250, which would overwrite form code at 000250
- **ВП1-119 (D14) has no model**: its ERPLY reaches the processor through D38/D40 with no extra synchroniser, and `reply_clocks = _4` is calibrated to the published 800 thousand register-register ops/s (MOV R,R is 7 clocks at 5.5 MHz, 786 thousand)
- ASH/ASHC add 3 clocks a shift step (left n: 3n - 3, right n: 3n + 3), MUL is 60 clocks, DIV 96; traps, interrupts, WAIT, RESET and unmeasured forms keep the legacy count

## 8088/8086 bus timing

`i8086core` (`devices/cpu/i8086core.*`, Qt-free) is one core for both chips; they differ in the bus only (8088: 8-bit, 4-byte queue, a word is two cycles; 8086: 16-bit, 6 bytes). `tools/x86-tests/README.md` has the test runner and where it stands.

- **The bus is timed clock by clock, the inside of an instruction is not.** A bus cycle is T1-T4 plus wait states; the BIU prefetches into the queue whenever the bus is free and the queue has room, and is simulated lazily up to the moment the EU next needs the bus. The EU's own clocks are the Intel table numbers less 4 per transfer the table counts, and a jump subtracts 4 more for the refetch. No microcode: results match SingleStepTests in every case except the flags pushed on a divide error; clocks match about half the time.
- **A REP string instruction runs one iteration per `execute()`**, its decoded form kept in `i8086bus_state`; an interrupt between iterations returns to the prefix right before the opcode, so a second prefix is lost, as on the chip.
- **Wait states come from the memory, not from the address**: `AddressableDevice::wait_source`, set by `wait = <device>`, is a `WaitSource` the core asks after every memory cycle (through `mm->last_device`), with the cycle's T1 as an offset from the point the devices have been clocked to. The Поиск-1 board RAM names the display, a cartridge RAM names nothing and runs at full speed - which is what games relied on.
- **The 8259 hands the 8086 its vector on `~vector`**, a line of its own: `~data` is MODE_R and `change()` on it drives nothing. The CPU drives `~inta` low in `reset()` (after every `load_config`), or the first acknowledge is not an edge and the vector never comes.
- **A far transfer goes through `i8086core::far_jump()`**: the prefetch cycles the BIU began before the jump belong to the old CS and are run to the current clock before CS changes. Setting CS and then calling `flush()` ran them from the new segment - the wrong memory's wait states and a read at a bogus address. `reset()` drops the queue without running them at all
