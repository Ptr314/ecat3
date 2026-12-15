# Processor and bus timing

<!-- Moved out of CLAUDE.md; CLAUDE.md keeps the short rules and links here. Keep facts in one place: update this file, not a copy in CLAUDE.md. -->

## К1801ВМ1 bus timing (`timing = vm1`)

The БК machines time every bus cycle of the processor; the ДВК-3 keeps the old formulas (`timing = legacy`, `reply_delay`), and nothing of the new path runs for it - `k1801vm1::m_timing` is null. `tools/bk-timing/README.md` has how the numbers were obtained and how to rebuild them.

- **The microprogram fixes the gaps, the memory fixes the replies.** The next SYNC comes a fixed number of half clocks after the previous strobe was released, whatever the memory; the strobe is released 3 half clocks after RPLY. `vm1_timing_table.inc` holds these gaps for every form (operation x source x destination addressing, PC modes apart, interrupt entries), taken from a simulation of the reverse engineered chip. It is generated - edit `tools/bk-timing`, not the file.
- **A template runs from the release of the instruction's own opcode fetch to the prefetch of the next opcode**, which is its last step. The emulator does not perform that prefetch: `MemoryMapper::peek_read_device()` answers which memory it would reach, without side effects. The tail of a form (the microprogram still busy after the prefetch) is **added** to the prefetch release, not overlapped - a model that overlapped them made register instructions two windows long on the БК0011М instead of three.
- **Accesses are matched to steps by role, in order**: the instruction stream (opcode, index, `#n`, `@#a` - `pdp11core::m_stream`, set by `read_stream()`) and data separately; the chip and the emulator agree on the order within each, not on how they interleave. Whether a read and the following write of one address are one read-modify-write cycle is the template's call, not the address's: `MOV (R1),@0(R1)` reads its pointer from where it then writes, in two cycles.
- **A memory without windows answers as fast as the chip allows**; `rmw_extra` and `read_extra` add half clocks to the write half of a read-modify-write and to a read (the AZBK's SDRAM behind its FPGA: a read is a clock late, a write is posted).
- **A memory answers through a `bus-timing` device** its `bus_timing` parameter names; one per controller, and every device the processor can see answering must name it - on the БК0011М that includes the `page-mapper` windows, since `MemoryMapper::last_device` is the window, not the page behind it. The parameter is not called `bus`: `ay8910` already has one.
- **Time is absolute, in 1/12 of a clock** (so the 037 period is 48/64/96 ticks at 3/4/6 MHz), and the phase against the 037 is part of the saved state (`timing_now/start/release`). On the БК0011М the same instruction takes different times by phase, and the measured averages are fractional; a per-form average would lose exactly that.
- **PC as a register operand throws a prefetch away**: OP1 PC, OP2 Rs,Rd and ss,PC with PC among the registers read the word after the instruction (`R_PREFETCH`, answered by the memory the instruction lies in) and then fetch the next opcode anew; OP2 PC,memory does not. These forms are simulated (`gen_all.py`, every copy writes the next address into PC) - borrowed from the Rn form, MOV (SP)+,PC ran a quarter faster than RTS PC, while on the machine the two are equal (`timing-bk0011m-smk-pc`, the POP_vs_RET test). The ВМ2 pays the extra fetch only for a write into PC (MOV (R)+,PC = RTS PC there), not for reading it (`tools/vm2-timing/README.md`)
- **The processor's own registers (0177700-0177717: 177714 and 177716 of the БК too) answer a write at once**: the chip raises RPLY in the half clock of DOUT and releases the strobe 3 half clocks later, a clock earlier than a static memory does (`vm1_qbus.v`, `pin_rply_out = sel_in | sel_out`); reads take the same time as from a static memory. With the code in the 037 RAM that clock decides whether the next fetch catches the same window: MOV #n,(R0); MOVB (R1)+,(R0); SOB with R0 = 177714 is 18 windows, not 20 (`timing-bk0011m-own-regs`). Taken as a static memory, a music handler with 26 writes into the AY port ran 140 clocks (half a line) long, and the palette changes of the demo after it landed mid line (`docs-external/BK/BK-0011M-smk512-2026-10-18-22-48-14.ecats.zip`). Found by running the demo's own handler on the bench (VM1 + gate 037, IRQ2 from the raster): elsewhere along its 40000 clocks the emulator stays within a few clocks of it
- **Anything without a template** - an instruction that ended in a trap, JMP/JSR to a register, WAIT, RESET - keeps the legacy count and only moves the chain along (`Vm1BusTiming::idle()`), as does time without the bus (`hold()`, a processor held by `~dclo`).
- **The Verilog bench is exact on static memory only.** With the ВП1-037 it needs the flip-flop both БК put on the RPLY input (`RSYNC = 1` in `tools/bk-timing/tb_bk.v`), and even then it stays 1-3 windows fast on part of the forms at 3 and 4 MHz. That is why the `bus-timing` numbers are fitted to the measurements of real machines, not taken from the bench: they are a chain-model equivalent that includes the flip-flop, not a description of the chip.
- **WAIT polls like the chip** (tb_bab.v, interrupt swept over 12 clocks after JMP, BR, MTPS, CLR, INC, SWAB, SEC, NOP): every 3 clocks, the first poll 3 half clocks after the release of the WAIT fetch, 5 after an instruction with a tail; a request is seen by a poll at least half a clock after it, and the entry's first DOUT is 7 clocks after that poll (`Vm1BusTiming::wait_begun()`/`wait_interrupted()`, the anchor saved as `timing_wait_poll`). The idle steps of 8 clocks end on the next device event (`ComputerDevice::clocks_to_event()`, RasterDisplay's line start, sampling point and sync end), so a frame interrupt is not seen up to a step late. Before, Babylona's calibration and picture, the same code entering WAIT at different moments, drew the palette up to 10 clocks apart. On RAM the entry's pushes wait for a 037 window, so the 1-2 clocks of the poll rarely move anything after.
- **The power-on phase is `phase_offset` + `phase` × `phase_step` ns of `bus-timing`**: it moves the 037 points against the processor's time 0 (`ReplyTicks::shift`). Neither the CPU clock divider nor the 037 window counter has a reset, so a real machine draws the phase at power-on. БК0010: CPU ТИ/4 and the 037 counter on the same 6 MHz edge, two classes on hardware (prcoder-1/bk0010-emulator, both XOP2 tables of one БК0010-01). The chain model rounds RPLY to half clocks, so a shift by a 6 MHz period (6 ticks) changes nothing; the classes come out at shifts 2 and 3-4 ticks (64/64 each), and shifts 5, 0, 1 are Manwe's machine the numbers were fitted to (`phase_step = _28`, one tick). That БК0010-01 also has a read-modify-write no dearer than a write: with `setup_rmw = _400` and `phase = 3` its 45com-lo photo matches 45/45 (`timing-bk0010-phase`). БК0011М: CPU ТИ/3 and 037 ТИ/2, three variants a ТИ (4 ticks, `phase_step = _83`) apart, from 28 ticks (`phase_offset = _583`: by the RTL RASEL rises in the middle of PC=4, 750 ns into the word; the 037 raster and the emulator's beam both start at 0). The window (64 ticks) is not a multiple of the clock, so an even shift is the same chain shifted by whole windows: instruction times do not change (`timing-bk0011m` stays identical), only the place of the code against the beam and IRQ2 does - Babylona: `phase = 0` and `1` give the calibration all yellow and the picture as the reference (gid's snapshot) to the pixel, `phase = 2` red on the right of the calibration and one-byte columns at x = 28, 76, 124, 172, 220 (every 12 bytes, the `MOV Rn,(R0)` palette writes). Before the WAIT and IRQ2 fixes below, no phase gave both. The demo promises both together: its sources (docs-external/BK/sands-and-bomb-babylona/src) give the calibration and the picture the same timing on purpose (7 `MOV #` each, the same delay, the same line code; ←/→ moves the image in memory a byte, not the delay). A picture matching at `phase = 0` was once the 8-clock WAIT step: with WAIT polled as on the chip (below) both draw on the same clocks; with IRQ2 at 44 clocks the second write of a line came at 97/102/103 clocks into it for phases 0/1/2, where both need the window point at 107-108 (the 6th write on byte 56, just right of the frame). The frame interrupt itself (BKDisplay, sheet 1 of docs-external/BK/Bk-0011m-sch.pdf): a detector of missing WTI strobes, D28 (К555ИЕ5) cleared by WTI with CLC, its first stage set and copied into D3:B (К555ТМ2) on the rising edge of SYNCO, the 037's composite sync, which ends the horizontal pulse 68 CLKIN into the line (va_037.v), so the request rises on the first service line; then through D21 to the register D11 (К555ТМ9) that the processor's clock latches for every interrupt input, and the ВМ1 samples it on the next edge (on the RTL bench an input that changes 15 ns after the edge is a clock late). That is 47 clocks into line 257, 3 more than the 44 used before (67 CLKIN, no latch). With it phases 0 and 1 give both the calibration all yellow and the picture equal to the reference to the pixel, phase 2 neither - the "switch off and on" of the demo's text. The whole chain from IRQ2 to the first palette write agrees with the RTL bench (ВМ1 + gate-level 037, same program) within a window: 15893/15898/15899 clocks against 15888/15893/15899. Without the offset no variant (0/4/8 ticks) gave it: the right line stayed red - check the red pixels of a full-size screenshot, not a scaled one. Odd shifts on the БК0011М do change instruction times and are not a power-on variant. The БК0011М default is `phase = 0`. `phase = random` draws one of `phases` at every cold reset (`BusTiming::reset`), keeps it over a soft one and saves it in the state; `Vm1BusTiming::reply_time()` re-derives `ReplyTicks::shift` when `BusReply::phase_ns` changes. A test cannot use it: the draw comes from `getRandomNumber()`.
- `tests/scripts/timing-bk0010.ecat` / `timing-bk0011m.ecat` run Manwe's speed tests (`tests/files/bk-timing`) and must show the numbers of the real machines; `eCat3-headless --selftest` checks the table and a few forms against the measurements.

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
- **RESET takes about 1042 CLC between opcode fetches on the ВМ2** (chip model, IRQ.SAV on the УК-НЦ gives 153 RESETs in 20 ms, about 1060 clocks, UKNCBTL 1073). The batch path uses `C_RESET_VM2`. The synchronous path times the 104 CLC INIT pulse separately.
- MUL and DIV take constant time (DIV with V set is its own form, `m_last_div_v`), ASH/ASHC 4 clocks a shift step on top (`m_last_shift`: left n - n, right n - n-1). `eCat3-headless --selftest` checks five loops against the chip, static and КЦГД memory.

### ВМ2: SEL=0 и отсутствие ответа IAKO

`pdp11core::vm2_sel()` различает наличие `sel` и его значение: явный ноль
включает пульт и вектор пуска 000000. Без `sel` ненулевой legacy `halt_sel`
работает как прежде; нулевой оставляет прежний стековый HALT стендов.
Линия `halt_mode` меняется до чтения пультового вектора. Архитектурное правило
RTI/RTT (бит режима загружается только при новом PC >= 160000) не зависит
от SEL; START/STEP восстанавливают его также для низких адресов.
MFUS/MTUS выбирают USER только на
цикл данных, а при тайм-ауте MFUS сохраняет R0 и увеличивает R5.

`virq_no_reply = 1` (только ВМ2 с SEL, по умолчанию выключено) означает
физическое отсутствие ответчика IAKO. Это не значение вектора: отвеченный 0
допустим. Сначала два слова PSW/PC пишутся в USER, затем безответный IAKO
уводит в пульт через 274/276 с тенями и без второго кадра. Линия запроса
остаётся уровнем; `m_irq_seen` сохраняет задержку первого опроса и запрос под
маской. Выход `iako` подтверждает только отвеченный вектор прежним устройствам.
Поля CPU `sel`, `sel_present`, `psw`, `cpc`, `cpsw`, `halt_mode`, `iako_count`,
`iako_timeouts` позволяют проверить это без чтений шины. Счётчик IAKO и
тайм-аутов сохраняется вместе с запросами и защёлкой двойного зависания.
`timeouts` по-прежнему считает адресные обращения без ответа отдельно.

Начальная модель окна IAKO — **128 CLC = 64 f1**, от SYNC безадресного цикла.
`Vm1BusTiming::finish(..., iako_timeout=true)` заменяет длительность R_NONE
шаблона VIRQ целым окном, а не прибавляет `VM2_BUS_TIMEOUT=118`: это добавка
другой, обычной ловушки 004. Генерируемая таблица не менялась. При `bus_sync = 1` после второго DOUT до SYNC
проходит 4 CLC, после окна до SYNC вектора 274 ещё 5. HALT-карта
включается после ожидания. Окно 128 — принятая модель без замера на плате.

S05 добавляет необязательный `bus_observer` для функциональной адресной
фазы и DIN/DOUT. Исходный A0 сохраняется даже у нечётного слова; признак
продолжения DATIO хранится у операнда, а не угадывается по равенству адресов.
По `pk11-halt` внешняя EF/INT/PC2 HALT-линия проверяется на следующей
межкомандной границе без второго кадра и без подтверждения PIC. STEP
пропускает первый опрос. Маскированный C3 VIRQ остаётся уровнем: после
снятия маски и двух RTI получаются ровно два входа через 274 без нового фронта.
В синхронном режиме запрос VIRQ перед NOP оставляет одну команду
до входа. Уровень HALT от EF проверяется на следующей границе исполнения.

Ошибка шины в USER идёт через 004 со стеком, в HALT — через SEL+004 без него.
У ВМ2 с любым SEL и без SEL тайм-аут при чтении смещения или указателя
прерывает дальнейшие чтения операнда. Если сорван источник двухоперандной
команды, приёмник не разбирается. JMP/JSR/SXT и MFPI также прекращаются
до использования неверного адреса; MTPI не разбирает приёмник при ошибке
первого чтения стека. RTI/RTT проверяют каждое чтение стека до загрузки
соответствующего PC или PSW. При ошибке второго чтения успешно снятый PC
сохраняется, PSW и карта остаются прежними. Инкремент SP каждого начатого
pop сохранён как в принятой модели ВМ2, без утверждения о физическом кристалле.
Это исключает лишний автоинкремент приёмника, захват HR на SYNC и
подтверждение Poll на DIN. Порядок проверяется
в `check_vm2_console.h` и `check_pk11_halt.h` на уровне обращений к шине.
До удачной выборки первого opcode обработчика повторная ошибка идёт через
SEL+174. Эта защёлка сохраняется, в том числе сразу после тайм-аута IAKO.
Если не отвечает и сам вектор 174, CPU останавливается до аппаратного сброса
(ограничение модели для неисправной пультовой памяти). `--selftest` проверяет
синтетические карты и исключения (`headless/check_vm2_console.h`), сценарий
`pk11-cpu` — действительный mapper, собственную пультовую программу и RTI.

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
SYNC и два вызова `cycle_vm2`. `finish` берёт максимум конца хвоста и
последнего освобождения. Условные BR и SOB выбирают форму по исходу,
у DIV до решения об ошибке совпадает префикс через чтение операнда.

При пустой очереди опкодов и входе в пульт без шаблона первый SYNC
после запуска вычисляет `serial_sync_vm2`. В модели берётся более поздний
из двух сроков — 3 CLC от конца работы микропрограммы (`m_s0`) и разрешённый
момент после освобождения шины (`m_start` плюс 3 CLC после чтения, 4 после
записи или 7 после завершающего чтения данных). При внешнем HALT следующее
слово вектора читается через 3 CLC от освобождения первого. Отсчёт от одного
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
через другой регистр следующая команда выбирает A+2, A и снова A+2.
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
чтение SEL. В обоих режимах ВМ2 принята форма MOV (R0),R0 с ответом
на DIN без ожидания и освобождением через 4 CLC. Синхронная трасса
показывает SEL как `R_NONE` с нулевой шириной адресного доступа. Mapper
и счётчик чтений при этом не затрагиваются. Слово A+2 или его тайм-аут
остаётся в очереди. В `check_pk11_bus.h` это проверяют одноразовый ответ
Poll (RTS R0) и восстановление перед входом через 004. Длительность
цикла SEL на плате пока не измерена.

При тайм-ауте сохраняются завершённые циклы, в модели после строба
ожидается 118 CLC. При ошибке в USER дальше идёт шаблон входа со стеком.
При ошибке записи PSW ядро всё равно пробует записать PC с очередным
уменьшением SP. В синхронной модели этот DOUT завершает прежнюю пару.
Его SYNC следует через 4 CLC после тайм-аута. Только уведомление о ловушке
004 в USER запускает новый шаблон входа. От последнего освобождения шины
до SYNC нового PSW проходит 16 CLC. За двумя DOUT следуют два DIN вектора
и одна предвыборка цели. Повторный отказ при сохранении кадра 004 ведёт
через пультовый 174. Если последняя запись прошла, её освобождение также
учитывается перед чтением 174. Порядок попыток и интервалы после ошибки
приняты в модели ВМ2, на плате их ещё предстоит проверить.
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
форме или первое A+2 при поздней коллизии) модель оставляет 4 CLC от DIN.
Если повторное чтение опкода дало BR, условный переход или SOB,
`live_tail` сначала выбирает форму по результату декодера. SYNC второго
A+2 по-прежнему идёт через 3 CLC после освобождения шины опкодом.
При переходе цель заменит A+2, поэтому без RPLY достаточно 4 CLC.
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
Для HALT и FIS без шаблона циклы вектора идут последовательно, оценки
90 и 110 CLC ограничивают полное время снизу. WAIT без запроса продвигает
время по 8 CLC без чтений после входа. IR0 фиксирует активный фронт
INIT во время RESET. Относительное положение фронтов на реальной плате,
точное окно отсутствующего RPLY и время входа в пульт требуют замера.

У ВМ2 с SEL команда HALT сохраняет T в КРСП. После вектора SEL+170
нет второго входа через 014 по прежнему T. При `bus_sync = 1` процессор
сначала читает A+2 в исходной карте и отбрасывает слово. Например, HALT
из IMR по 161002 подтверждает Poll по 161004 ещё в USER. Этот DIN бывает
и при T=0. Внешний запрос HALT такого чтения не вызывает.

Проверка `traced_halt` в `check_pk11_bus.h` опирается на стенд
`tools/vm2-timing/tb_vm2.v` с синхронной моделью cpu11, SEL=0.
По 002000 лежат 012706 040100 000006 000000 000240, по 040100 —
002006 и 000020 либо 0. После RTT и HALT в обоих случаях от отпускания
DIN по 002010 до безадресного DIN SEL проходит 3 CLC, сам SEL занимает
3 CLC, до SYNC 170 ещё 13 CLC, от отпускания DIN 170 до SYNC 172 ещё
9 CLC. Замена HALT на NOP при T=1 даёт две записи стека и вектор 014.
Если HALT стоит на 157776 и на 160000 нет RPLY, процессор дожидается
тайм-аута и отбрасывает его без 004. На стенде DIN длился 112 CLC,
в eCat3 оставлено общее окно 118 CLC. Это сравнение моделей, измерений
на Н1806ВМ2 нет.

В том же опыте с JMP R0 (000100) или JSR R0,R0 (004000) вместо HALT
ВМ2 принимает 004, с командами 000010, 000014, 000017, 106500 и 106600
в USER — 010. В стеке остаётся одна пара PC=002010, PSW=000020 либо 0.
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
при `bus_sync = 1`. Проверки на физическом Н1806ВМ2 нет.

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
начинаются соответственно на T488 и T700 при старте команды на T382.
Разница 106 CLC складывается из замены 12 CLC занятого DIN в DRAM
на 118 CLC без ответа. Время до границы команды составляет 110 и 178 CLC
из-за нижней границы 110 CLC. Хвост после вектора остаётся оценкой.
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
сохраняется нижняя оценка в 8 CLC плюс максимум из `7 + reply_delay`
и времени до данных опкода. Шаг заканчивается не раньше отпускания A+2.

На стенде cpu11 с SEL=0 от раннего SYNC до активного фронта INIT
проходит 3 CLC, импульс длится 104 CLC (T394…602 в этом опыте).
Фронты проходят внутри ожидания ответа, если оно достаточно длинное.
При T=0 следующий SYNC того же A+2 идёт через 1034 CLC от раннего,
если не принят внешний запрос. За 3 CLC до него заканчивается шаг RESET.
При статическом ответе от SYNC опкода до его отпускания проходит 5 CLC,
до раннего SYNC ещё 3, итого между SYNC исполняемых опкодов 1042 CLC.
Ориентир 528 из В1 остаётся неподтверждённым. Измерений Н1806ВМ2 нет.

На ВМ2 WAIT с установленным T остаётся в ожидании. В проверке
`traced_wait` после RTT и WAIT по 002006 процессор удерживает PC=002010
и SP=040204. После появления EVNT первый опрос запоминает запрос,
второй принимает его. В стек по 040202 и 040200 попадают PSW (включая T)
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
