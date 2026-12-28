# Emulator core

<!-- Moved out of CLAUDE.md; CLAUDE.md keeps the short rules and links here. Keep facts in one place: update this file, not a copy in CLAUDE.md. -->

## Device-based architecture

The emulator uses a device-based architecture where computers are built from interconnected components:

- **CPU Layer** (`emulator/devices/cpu/`): i8080, Z80, 6502, 65C02, К1801ВМ1 (PDP-11), 8088/8086 - independent instruction execution engines
- **Memory Mapper** (`emulator/core.h`): Central address-space manager that routes memory access to correct devices
- **Device Types**:
  - **Common Devices** (`emulator/devices/common/`): Generic peripherals (RAM, ROM, i8255, i8253, WD1793 and GMD70 disk controllers, etc.)
  - **Machine-Specific Devices** (`emulator/devices/specific/`): Agat/Orion/Irisha/БК display controllers, БК timer, FDC variants
- **Interface System**: Devices connect via interfaces (analogous to real hardware buses). Interfaces support bit-range connections and inversion.

Computer configurations live in **`.cfg` files** (text format, see docs/CONFIG.md for syntax). During startup:
1. Config parser reads device definitions and their parameter values
2. Devices are instantiated and registered in device list
3. Each device establishes its interface connections in `load_config()`
4. `wiring_complete()` sees the full netlist before the clock lists are built
5. The machine starts running

This means most hardware behavior is **not hardcoded** - it's defined via config files. New machines can be added by creating `.cfg` files without code changes.

## Interfaces

Interfaces are declared as `Interface` member variables in device classes. The `Interface` constructor auto-registers with `InterfaceManager` (see `core.h` for its arguments: size, name, mode, `callback_id`).

Numeric inputs use the left-hand bit range and a separate mask. `linked` counts actual connections, `linked_bits` covers their pins and `connected_bits()` includes constant levels. Use the latter to distinguish an external clock or a fixed input from a floating pin. Set constants without emitting a pulse. `with_ties()` applies just the static bits. At reset a transparent register or a port samples `input_level(default)`, which also takes bits already driven by outputs. During cold initialization, `reset_pending` excludes levels from devices that have yet to reset. Within one priority, ports, buffers and open latches wait for active data drivers before publishing their first level. A latch waits for its control input first. While waiting, a transparent register receives pin updates without forwarding intermediate values. If all remaining devices depend on each other, the first in configuration order resets once and breaks the cycle. On soft reset a live output continues driving until its owner changes it. Dropping a stable high level even briefly would clock a downstream flip-flop. After each reset handler returns, `settling_reset` lets a port propagate late inputs to its output without another access strobe, and a PIT finish its initial GATE sample. A port suppresses re-entry while driving this correction. Both flags are clear at instruction and snapshot boundaries. A wire whose driver is still an input must preserve the reset default, e.g. the ROM bank on the Ириша. On switching back to input, restore the tied bits before replaying the outputs. Topology comes from the configuration on snapshot load.

The `callback_id` is the key reactive mechanism: when a connected interface changes value, `device->interface_callback(callback_id, new_value, old_value)` fires. A `callback_id` of 0 means no callback.

Interface wiring happens in `ComputerDevice::load_config()`, not constructors. Config parameters prefixed with `~` are parsed as connections. The `!` prefix inverts the signal. Bit-range syntax `[lo-hi]` handles width differences via mask/shift.

Propagation is **synchronous**: calling `interface.change(value)` immediately cascades through all linked interfaces and triggers callbacks. No event queue.

In this example bit 2 selects the RAM bank and bits 0 and 1 select the 16 KiB segment.
```
bank : port {}
ram0 : ram { size = 64k }
ram1 : ram { size = 64k }
window : page-mapper {
  frame = 16k
  @page[0] = ram0
  @page[1] = ram1
  ~page = bank.value[2]
  ~segment = bank.value[0-1]
}
```

- **An interface line has no wired-AND: two writers overwrite each other**, so a second interrupt source on a line cannot simply be linked to it. The Агат ЯЗС (`agat-yazs`) takes the rest of the machine's IRQ on `~irq_in` and drives `cpu.~irq` with both (`Agat-9-yazs.ext`); a new open-collector source does the same
- **Two links between the same pair of interfaces with different bits are two links**: `Interface::connect()` used to treat any second link between two interfaces as the reverse half of the first and drop it, so `~ir[6] = pit.output[1]` after `~ir[0] = pit.output[0]` silently never reached the 8259 (the Поиск-1 keyboard is polled on IRQ6). The duplicate check now compares the bits too; the regression suite passed unchanged after the fix, so no earlier machine depended on the dropped links
- **`Interface::mask` is set by the constructor now**, not only by `set_size()`. An interface whose size never changed used to carry whatever was on the stack; nothing read it until a saved state needed the width of a line, and then the same machine wrote two different files on two runs.
- **Port access strobe**: `Port::get_value()`/`set_value()` toggle `i_access` (0→1 pulse) on every access. Devices connected to `port_name.access` receive this as a trigger. Used for keyboard reset, sound toggle, etc. As on a bus, the strobe falls before a write lands and before a read takes the value, and rises after: a device acting on the rising edge changes what the *next* read sees (bit 2 of the БК 177716, cleared at the end of its read). No consumer may change the data of the same port on the falling edge of a read unless that read is meant to see it.
- **`PortAddress` stores address, not data**: `PortAddress::set_value(addr, val)` drives `i_data` with the *address*, not the value. Models Apple II / Agat soft-switches where the accessed address encodes the command.
- **`force` parameter**: `set_value(addr, val, force=true)` comes from the memory editor and `COMMAND dev.set`; the editor (the debugger's dumps, `MemoryMapper::poke()`) writes only where `debug_writable(address)` is true - `Memory`, the windows into it (`PageMapper`, `PlanePair`, the Агат-9 mapper outside C0xx, the memory of `smk512`/`a16m` outside 177130-177133, the КЦГД window), so a register is shown and never acted on from there; a new memory-like device overrides it. Its meaning is the device's: i8255 and `PoiskFdcControl` update internal state without driving interfaces, ay8910 writes even when unplugged, and most register devices (DL11, 1801ВП1-033, УК-НЦ channels) ignore it and act as on a bus write, which tests rely on (see `testing-and-debugging.md`).
- **ROM has `auto_output = true`, RAM does not**: ROM responds to address bus changes by outputting data on `i_data` automatically (combinatorial lookup). RAM requires explicit `get_value()` calls through the mapper.
- **The bits of the i8255 upper half `CH` are numbered by direction**. An input (another device drives the port) is numbered by its place in the whole port: `~CH[4]` is PC4, `~CH[0]` names nothing and silently drives nothing - which is how the tape first never reached port 62h (`interface_callback()` takes `new_value & 0xF0`). An output is numbered within the half, since the port drives `registers[2] >> 4`: `dev.CH[3]` is PC7, as in the УК-НЦ printer strobe `~strobe = !pp-printer.CH[3]` and the `port-user.CH[3]` examples of `docs/CONFIG.md`. "Fixing" such a line to `CH[7]` makes it drive nothing. `CL` is bits 0-3 both ways

- **Сброс i8255**. При холодном и тёплом сбросе `I8255::reset()` устанавливает режим 0 со всеми портами на ввод (`$9B`), затем применяет `control` из конфигурации, если он задан. Одного `set_mode(MODE_R)` недостаточно. Для постоянного уровня на входе `interface_callback()` может не сработать, а обработчики входов и поле `dirs` определяют направления по `registers[3]`. Запись слова режима обновляет этот регистр и заново считывает уровни на входах. В [проверке на Радио-86РК](../../tests/scripts/work-rk86-i8255-reset.ecat) гостевая программа читает порт A до и после записи `$9B`.

## Initialization

1. **Constructor**: Creates `Interface` members (auto-registered), sets defaults. Must NOT reference other devices (they may not exist yet).
2. **`load_config(SystemData *sd)`**: Base class processes `~` interface connections. Subclasses load ROM images, resolve cross-device references by name, call `init_sound()`, etc.

- **`Emulator`'s constructor takes work, *data*, software, ini** - not the order the members are declared in. Swapping the middle two is silent until a machine whose images live under `software/` reports "Disk image file not found".

## Emulation loop, clock domains, speed

**Display handoff.** The render thread calls `GenericDisplay::prepare_present()` before locking the surface in `present()`. Only the [ПК-11](machines.md#видео-пк-1116) uses this hook to decode a completed field outside the surface lock. GUI repaints through `validate(true)` draw the last prepared image. A display that provides a more recent beam slice through `capture_rgba()` must return dimensions and bytes together under the caller's surface lock. The default empty result selects the renderer. When both locks are needed, acquire the surface before the ПК-11 exchange lock.

**Mute.** `Emulator::set_muted()` dispatches through `invoke()` like the volume slider. Before startup this runs inline. During emulation the same thread writes the flag, mixes samples and saves the device. Mute still applies only to the sound devices found by class, leaving the tape output alone.

Emulation runs in a dedicated high-priority thread (not QTimer). `Emulator::run()` spawns two raw threads: `emulationThread` (TIME_CRITICAL priority on Windows, SCHED_FIFO on POSIX) and `renderThread`. The emulation loop polls wall-clock time with microsecond resolution, converts elapsed time to cycles of the master processor, and calls `cpu->execute()` which returns cycle count. `DeviceManager::clock(domain, counter)` then clocks the devices of that domain whose `clock()` does something — the per-domain `clocked_devices` lists built by `load_devices_config()` from the `m_clocked` flag every such class sets in its constructor. Processors are not in those lists: each is clocked by its own `execute()`.

**The render thread shows a frame when the display reports it whole** (`GenericDisplay::frame_complete()` moves `frames_done()` and raises `Emulator::m_frame_event`, a `compat_event` the render thread waits on; not more often than every 8 ms), and falls back to a fixed 50 Hz tick only for a stopped machine. Every display reports frames: a raster one where its picture ends (БК, УК-НЦ, Агат, ВГ75, Поиск-1, the КЦГД at its last visible line), a terminal on its 50 Hz blink counter (КСМ, 15ИЭ), and one with no raster in the model (Орион, Ириша; `own_frames()` false) gets them from `Emulator::timer_proc()`, every 20 ms of `clock_counter`, checked once a slice - those two displays were taken off the clocked list on purpose and must stay off it. A new display either calls `frame_complete()` and answers `own_frames()` true, or does nothing and is covered by the emulator. A free 50 Hz tick against the machine's 50.08 Hz dropped 18% of the УК-НЦ frames and added 12 ms on average to what the mouse moved - measured by timestamps along the whole path, from the host event to `frameSwapped`. **Never wait for something short with a sleep on Windows**: Windows 11 may end `Sleep(1)` / `sleep_for(1ms)` on its 15.6 ms tick despite `timeBeginPeriod(1)` - it does not promise a fine timer to a process without a visible window, or with a covered one (measured: 15.6 ms a call in a console test, and in one of two windowed runs) - so a 1 ms poll showed the frame 8 ms late on average; the event wakes the thread when the frame is done. Measured with the fix, the host's share from the event to the swap fell from ~37 ms to ~10 ms, of ~40 in all (the УК-НЦ MOUTST: ~29 of it is the program polling once a frame and drawing into the next one). A display with its own `frame_complete()` (the ВГ75 sink) calls the base one too. The page runs the same loop: its tick came out at 15.7 / 31.2 ms in Chrome too, and with the event `putImageData` follows the machine's frames (20.0 ms on the УК-НЦ, 20.5 on the БК; measured with a hook on the canvas over CDP). `GenericDisplay::set_renderer()` marks the picture invalid: a display that redraws only changed lines (the Поиск-1) otherwise left a new surface black for up to a second after a resolution change, which the early tick used to hide. The OpenGL window does not wait for the retrace on the frame swap (`setSwapInterval(0)` on Windows and macOS, where the compositor syncs anyway): the wait held the GUI thread 12 ms on average, and the mouse with it. The host mouse steps go to the machine with each host event; the 10 ms timer only writes the recording's `MOUSE` lines.

**Clock domains.** `Emulator` keeps one `ClockDomain` per processor: the CPU, a `scale` and a position `norm`. `scale` is `LCM(all frequencies) / this frequency`, computed once in `run()`, so positions of different processors are comparable as whole numbers — 8 MHz and 6.25 MHz give scales 25 and 32, the true 32:25 interleave of the УК-НЦ. Each pass `timer_proc()` runs whichever domain is furthest behind, adds `cycles * scale` to it and clocks that domain's devices; what a domain overshoots the slice by is carried into the next one. With a single processor the LCM is its own clock, every scale is 1, and the arithmetic is exactly the old `local_counter` loop — which is why the whole regression suite has to pass unchanged after touching this. A device joins a domain through `clock_source` (`ComputerDevice::load_config`), which also sets its `m_system_clock`, so anything converting real units into cycles uses the frequency of its own side of the machine. `clock_counter` — emulated time for scripts, `WAIT` and recordings — counts the master only. `deploy/computers/bk/2cpu-test.cfg` + `tests/scripts/boot-2cpu.ecat` is the test that the ratio really holds.

**Reading machine time.** Only the emulation thread writes `clock_counter`, including reset, restore and debugger steps. Both execution paths call `advance_clock()` after the master executes. The single writer can use a relaxed atomic load and store without a locked increment. Use `clock_now()` for timestamps in the GUI, video recorder and MCP. It returns one complete count even across a carry out of bit 31. It does not synchronize device state or associate a timestamp with a particular frame. Keep using `invoke()` for device access and the surface lock for pixels.

**Emulation > Speed** (`Emulator::set_speed()`, quarters: 1 = 0.25x ... 40 = 10x, up to 4000 from a script, 0 = as fast as possible - no wall clock, a fixed 20 ms slice, the elapsed wait skipped, silent to the device; script verb `SPEED`, `--speed` of both builds, `run_tests.py` runs at max by default (`--speed 1` for real time), parsed by `Emulator::parse_speed()`; ini `[Core] speed` (the choice of the menu) and `[Core] turbo` in the window - the Turbo button right of Stop applies that speed while pressed and 1x while released, and a choice in the menu presses it unless it is 1x (`MainWindow::apply_speed()`); localStorage `speed` and `wasm_set_speed` on the page; the console build only by --speed and SPEED) scales the wall time of a slice in `slice_ticks()`, nothing else: every processor and device keeps its clock, so the whole machine runs faster. Raising a processor's `clock` instead is not a speed control - the devices and the bus timing stay behind (the БК floppy stops working). At 4 the formula is the old one byte for byte; at any other speed the remainder is carried and a slice is capped at 50 ms of emulated time (a host that cannot keep up would otherwise make every slice longer, and `invoke()` waits for the slice). The audio device's stream is resampled by `GenericSound::s_speed_q` (averaged or repeated, so the pitch follows the speed); a WAV and a video take every sample. At any speed but 1x a pending `SCREEN` holds emulated time (`m_shot_hold`) until the render thread has taken it, or MAX would run a second past the moment asked for; 1x keeps running meanwhile, which is how the references were taken. A field a script reads must not come from the render thread for the same reason: `I8275Display` answers `resolution` from the last whole frame, not from the surface. Nor may a change of the screen size wait for the render thread: `I8275Display::frame_complete()` declares the size of the frame (sx/sy) itself, so the surface is resized and drawn on one pass - left to `follow_resolution()` in `render_all()`, the first pass only declared it, and a `SCREEN` on that pass saved the picture of the old size (`work-argo-zx`); `BKDisplay` applies a colour/mono switch at the end of the picture on the emulation thread (`apply_mode_switch()`, also from `get_screen_constraints()` for a stopped machine, both under the surface lock), not only when the render thread asks for the size (`work-bk-0011m-screen` read the old width). The size changes through `change_resolution()`, which stops drawing until the render thread has replaced the surface. With both, the suite passes at `--speed max` in under a minute (533 s at 1x, `-j 8`).

**High precision** is a frontend setting. Displays that support it set
`m_precise_available` in their constructor. `Emulator::apply_saved_device_options()`
reads `[Display] precise_<config>` with `precise_default()` as fallback.
The window uses the same key from `Emulator::settings_key()`, the machine file
name up to its first dot. The menu and `precise` field show the requested mode.
The БК defaults to high precision and latches it at the next line. On such
lines `RasterDisplay::clock()` calls `BEAM(line, clocks)` after every advance.

On the [ПК-11](machines.md#видео-пк-1116) the display and the shared i8253
clock default to one advance per CPU step. High precision gives both devices
the intermediate bus clocks. The VM2 keeps `bus_sync = 1` in both modes.
The display accepts the initial choice before its first advance and subsequent
changes after a frame, between steps.
Both modes use `HSYNC(2)` at the end of each 512-clock line to finish DMA
before the row changes, even when a step crosses several lines. If the base
skipped `BEAM`, the device consumes the remainder itself, including on line zero.
`seek_progressive(row, clocks)` resumes a row already in progress and makes the
following row the next one to start. It assumes fixed-length progressive lines
with no pending sample pulse.

Two properties of that loop are deliberate and easy to "fix" into a regression:
- **The loop spins.** Between slices it calls `yield()` rather than sleeping, so the thread holds a core even while the CPU is stopped. A `sleep_for` needs `timeBeginPeriod()` on Windows (the default timer granularity is ~15 ms, and 15 ms chunks of emulated time cost audio quality), which is what the removed `Core/TimerResolution` and `Core/TimerDelay` settings were once for. The regression suite cannot see the difference — it measures emulated time, not smoothness — so this is a change to make by ear, not by test.
- **The catch-up is not capped.** The whole interval since the previous slice is replayed, however long. A ceiling makes emulated time fall behind the wall clock whenever the host is busy, which breaks a parallel test run (`-j4`) in a way that looks like random screenshot and timeout failures. What a 32-bit counter used to break — a slice longer than 2^32 cycles never ending — is fixed by the domain positions being 64-bit, not by a cap.
  At 1x, `run()` divides a long interval into slices of at most two emulated milliseconds. It subtracts each slice from the original tick count and runs the remainder too. Each boundary allows a pending `invoke()` or stop after all domains have been rebased. On a host slower than the machine (particularly a Debug build of ПК-11), waiting for the entire interval delayed menu actions and shutdown by seconds. The 2 ms limit concerns emulated time. It gives no wall-clock deadline.

- **A device is clocked in the order it is declared, and for a device that reads another's fast-moving state that order is part of the wiring**: the slice is one instruction (a dozen ticks), and anything moving faster than that — the УК-НЦ tone grid steps every 12 ticks — cannot be sampled at the slice boundary, it has to be integrated over the slice. `UKNCSound` does that from the timer's step log, so it is declared *after* `pp-timer`: declared before, it would average the previous instruction's slice and weight it by this one's, which is audible in the pauses of a melody. There is no mechanism that enforces this; the config says why.
- **The debugger pauses the machine with a flag, not with the processors' modes** (`Emulator::debug_pause()`, `m_debug_paused`): `timer_proc()` moves every domain to the end of the slice unclocked (`debug_hold_domains()`), so a К1801ВМ1 held by ~dclo, whose `execute()` spends cycles even when stopped, stands still too, and the modes a script gave the processors survive. A step (`debug_step()`) is made in time by `debug_step_slice()`: the domain furthest behind runs, as in the loop, until the chosen processor has executed one instruction (`waiting()`: past WAIT/HLT to the interrupt) and is the one furthest behind again; a processor stopped on its own moves along for the step. While the debugger is attached (`debug_attach()`), a processor that stops in `DEBUG_BRAKES` sets `break_hit`, and the machine pauses in the `counter == 0` branch - when the others have caught up with it, so nothing is added to the per-instruction path. Nothing stops a processor that is `waiting()`: after WAIT/HLT its PC already shows the next instruction, which a breakpoint there must meet after the interrupt, not on every idle step (`waiting()` is asked only on a hit). `TEMP_RETURN` at the address after the call counts only with the stack at the call's level: a recursive call comes back there deeper. A script's `cpu.pause` pauses at the instruction it runs at: the flag is checked after `script->tick()` inside the loop. Step over (`TEMP_RETURN`: the address after the call, or the stack back at its level after a return instruction - `JSR R5` returning past its arguments, recursion, an interrupt taken before the call, a routine popping its own data) and step out (`TEMP_OUT`: the stack above its level after a return instruction, `CPU::returned()` decodes it only then) are `CPU::set_temp_break()`; a repeated instruction (8086 `rep`, Z80 `LDIR`...) is stepped over to the next one. A processor's breakpoint list is a vector with its room reserved (`MAX_BREAKPOINTS`): the window reads it from its thread. `tests/scripts/work-uknc-debugger.ecat` holds the interleaving of the two processors
- **`DeviceManager::clock(domain, counter)` skips processors by class, not by index**: devices are stored in declaration order, and a CPU is recognised by `device_class == "cpu"` (set in `CPU::CPU`). Clocking a processor here would double-count the cycles its own `execute()` already returned. Slots 0 and 1 used to be reserved for the names `cpu` and `mapper`, which is what made a second processor impossible.
- **`clock` parameter has dual meaning**: For a processor it's the absolute frequency in Hz. For all other devices, `clock = 1/2` sets a multiplier/divider ratio relative to that device's clock domain. Both constructors read the parameter, so `CPU::CPU` resets `clock_miltiplier`/`clock_divider` back to 1 after the base class has taken the frequency for a multiplier.
- **A bus master stops the CPU with `cpu->hold(cycles)`**: `CPU::hold()` (`core.h`) banks cycles that `execute()` hands straight back to `Emulator::timer_proc()` instead of running an instruction, so emulated time and every clocked device move on while the processor stands still — HOLD/HLDA, and no change to the emulation loop. `i8275` is the only user: it charges four system clocks per ВТ57 cycle, 2340 of them a frame, which is the 26% of a Радио-86РК the screen refresh really costs. `cpu.hold` reports the running total to scripts. Not to be confused with the wd1793 trick below, which does not spend emulated time at all.
- **Wait states are modelled by running the device forward, not by stalling the CPU**: `wd1793` `sync = <address mask>` marks a data-register copy whose access (Irisha KNGMD port 37) advances the controller state machine until DRQ/INTRQ before returning. Use the same trick for any device whose READY line holds the CPU.

### Параметры развёртки

[RasterDisplay](../../src/emulator/devices/common/raster_display.cpp) вычисляет
длительность кадра в тактах своего домена. Поле `frame_rate` даёт номинальную
частоту. Для точной частоты берите отношение частоты домена к `frame_clocks`
с учётом числа полей. В снимке остаются позиция луча, длина текущей строки
и накопленный остаток деления.

| Режим | От чего зависит момент события |
|---|---|
| `625/50` | На Агате остаток деления тактов кадра распределяется по 625 строкам двух полей (313 и 312). |
| `vp1-037` | На БК строка длится 64 мкс. Конец синхроимпульса приходится на 68-й из 384 тактов, с округлением вверх до такта процессора и задержкой ещё на один такт. |
| `pk11` | Строка 0 уже начата при запуске. Событие 2 завершает DMA на границе 512 тактов. |
| `uknc` | Строка занимает 400 тактов ПП при 6,25 МГц. Контроллер выбирает дескриптор по ходу строки, в том числе при пересечении нескольких строк за команду. |
| `apple-pal`, `apple-ntsc` | Вариант задаёт `standard` в конфигурации. Строка занимает 65 тактов, выборка на последнем. |
| `oric` | Выборка на последнем из 64 тактов. В начале кадра ULA выбирает 312 или 264 строки по биту режима. |

Независимый выбор стандарта есть у `apple2-video`. В остальных случаях
длительность строки, начальная фаза и обработчики событий связаны со схемой
контроллера. При переносе параметров в конфигурацию одной частоты недостаточно.
Проверяйте также положение границы палитры на БК, DMA ПК-11/16, дескрипторы
УК-НЦ и продолжение кадра из снимка.

## Functional bus observation

The 1801 wrapper optionally resolves `bus_observer` to a `BusObserver` at
configuration time. It notifies it before a functional access (original A0,
width, read/write, reply eligibility) and after its data strobe. The operand
object records whether it has already been read: its write is an explicit
DATIO continuation. Two different operands at the same address each start
their own address phase. Mapper probes and debugger peeks never notify it.
Without an observer no extra mapping probe or device call takes place.
With VM2 `bus_sync = 1`, the calls bracket the timed transfer and include
prefetch. The synchronous VM2 checks `BusObserver::observes(address)` at
selection and keeps that decision through completion, including when the
last trace entry is used at SYNC. The default accepts every address. A
device can raise `m_observe_from` only when both callbacks below that address
would have no effect. Other profiles retain the functional order before
`record/finish`.
The observer log itself has no timestamps.

`MemoryMapper::select_bus` latches the responders and their offsets at SYNC.
`Selection` keeps the first target inline and adds storage only for compound
cycles. The page lookup and the fallback scan fill the same local result.
Never keep a pointer to the cache entry across a clock advance. At DIN
the mapper ORs the selected registers. At DOUT it delivers one write
per selected range in order, including snoops. A snoop does not supply RPLY.
The first responding device supplies timing. The CPU observes one transfer
regardless of the number of listeners.
`DeviceManager::clock_to(cpu, offset)` advances the bus-clocked devices to
an offset within execute(), in declaration order. `clock(domain, dt)` consumes
their remaining clocks and clears the prefix. A direct 1:1 device can return
true from `select_instruction_clock()` when the lists are built. It skips bus
prefixes and receives the entire elapsed step once, after the other devices,
even if the last prefix covered all of it. Both lists contribute deadlines
to WAIT. A device changing its schedule in `clock()` calls
`request_clock_rebuild()`. The manager rebuilds after both lists finish.
On the ПК-11, `request_clock_precision()` latches one choice for the entire
rebuild before visiting the first device. This matters because `pitclk`
precedes `display`. Machines that never request fast timing keep bus clocks.
This also applies to debugger steps. Tests calling execute()
directly must supply the matching clock call. No prefix survives to a snapshot.

`clock_devices()` takes the end iterator once per pass. A callback must
defer any change to the lists, including a switch of display timing during
a bus prefix. In speed-optimised GCC builds the loop requests eight-way
unrolling to give successive virtual calls separate branch sites. The group
size has no meaning in guest time. Each entry still receives its own call
in declaration order, including entries with a fractional clock or a custom
`system_clock()`. The instruction clock self-test exercises a mixed list
longer than one group and a repeated prefix.

`pk11-mmu` uses this contract for HR0/HR1 and EF. Its one HALT output combines
EF0/EF1, PIC INT, PC2 and the transient P2 address term. PC3 has a separate
VIRQ output, with C2/C3 pulled high while the PPI releases C. `i8255.CL_output`
reports that drive enable; a port's old latch value alone cannot report it.
Cold hardware reset deasserts CPU INIT before a RESET instruction pulses it:
otherwise a PIC whose IR0 started at the interface's all-ones value loses
the first rising edge. No CPU RESET clears the PK-11 register file or RAM.

Two devices can avoid work without changing the order of bus events.
After wiring, an i8251 with TxC or C connected and a 1:1 clock leaves
the dispatch list. Only falling edges on those pins advance transmission.
With a different ratio it stays on the list to preserve the divider phase
in snapshots. RxC alone does not provide a transmit clock.

For an i8279 with a divided input clock (1/N), `system_clock()` counts
domain clocks strictly before the next row strobe. At equality the current
bus prefix must already drive SL, sample RL and possibly raise IRQ.
The deadline is `(row_period - phase) * N - clock_stored`, capped at
`UINT_MAX`. A command, reset, field inspection or snapshot first accounts
for any deferred clocks. A display clear always runs immediately because
it gates data writes and is visible through the status port. The snapshot
still contains the original row phase and input divider remainder.

### Shared clock for i8253 timers

Every i8253 uses the same counter transitions, whether driven by the device clock, a divided channel clock, an external line or a shared clock. The first tick loads the counter. A batch ends at a reload, terminal count or output transition. Each channel has independent read and write byte indices.

Between events on a common CLK, the three binary counters can have fixed
decrements. `ticks_to_edge` caches these only up to the tick **before**
the nearest load, strobe or output change. `advance` always updates the
actual counter bytes. Writes, pin callbacks, reset and restore discard
the interval. It is derived from the counters and pins and has no snapshot
field. BCD, the first decrement of an odd square wave and an outstanding
GATE sample exclude this linear path. The independent channel clock
path is the comparator in `pk11-reg-timers.ecat`.

With a shared CLK, an unloaded chip still samples GATE on the rise.
Before the first complete divisor write it has no CE, trigger or strobe
to advance. A pin change after the rise still limits the batch to one
fall. A control word or the first byte of a two-byte write alone cannot
arm a channel. `state_restored()` derives `unloaded` from the restored
channels and pins, without changing the saved GATE sample.

The two-timer specialization (period 4, first fall at 2) can skip
sampling and counting only when both timers are unloaded and neither
has a pending GATE sample or trigger. OUT is then constant. Keep the
same two possible observer intervals, up to the last fall and from
there to the end of the slice. With no fall, deliver the whole slice
once. The phase still advances. `pk11-pit-idle.ecat` checks the first
partial write, a full divisor on D24 alone and reopening its GATE.

`shared_limit` can cache eligibility for binary generators in modes 2
and 3 on the same chip. Stopped channels stay stopped. Mode 2 starts its
low pulse after CE−1 falls and reloads at CE=1. In mode 3 the next OUT
edge is after (CE + OUT) / 2 falls rounded down, with a minimum of one.
Both interpret zero as 65536. The first decrement of an odd square wave
is one on high and three on low. `advance_square` implements this for
both shared and independent clocks. Three mode 3 channels keep the
linear interval path, which works well for long musical half-periods.

When two or more falls fit, `run_group` asks each timer for the earliest
event that bounds the batch. A single fall cannot be shortened, but
`shared_limit(1)` still prepares the periodic and linear paths. Without
it a stream of single falls never populates either cache. After a batch
the next fall is exactly one period away. Sample GATE after publishing
OUT if the remaining slice reaches the next rise, even if it ends on
that rise.
A write, pin callback, reset or restore clears `linear_ticks` and
`periodic_ready` via `invalidate_interval()`. An upstream OUT can invalidate
the downstream chip during publication. The two-timer group with divider
4 and first fall at 2 uses the same loop with compile-time constants.
`pk11-timer-start.ecat` compares both clock paths during programming,
odd and even half-periods, GATE transitions and zero divisor wraps.
`pk11-pit-fall.ecat` checks the cascaded timers and speaker integral
across short VM2 bus intervals. `pk11-pit-precision.ecat` crosses a frame end
in a timer write in each direction. The write uses the previous schedule.
The next instruction uses the new one. The common divider, GATE samples and
speaker accumulator survive both switches.

Every CLK samples GATE on its rising edge and advances the counter on its falling edge. For an internal divider the rise occurs at half the denominator in accumulator units. `I8253::system_clock` handles partial device periods, including a slice ending at the rise. For independent channels, `clock_channels` combines the channel remainder at the last whole device tick with the elapsed fraction of the current tick. Both edges use the product of the two clock ratios. Both remainders belong to the clock source. They start at zero on construction, survive soft and cold PIT resets and retain their original snapshot units. The sample and any pending trigger are saved separately from the physical pin. A tied clock suppresses internal ticks for that channel. A free-running `generator` propagates every start and end inside a batch. Two synchronous timers still need to sample their inputs together.

After every device has run `load_config`, DeviceManager calls `wiring_complete()` before building its clock lists. Use this hook to validate connections or cache masks that can depend on links declared on either end. `i8253-clock` claims each timer through `attach_clock` here. It bounds the batch by the earliest event on any member and advances all counters before publishing outputs downstream first. Calling a whole instruction on each chip in turn can lose a GATE pulse. A `ClockFeed` observer receives the preceding interval at the old levels, including any partial period up to a CPU access. Speaker is an optional observer. Only the clock source owns the divider phase. It samples GATE half a period before the count edge (rounded down in CPU clocks). If GATE changes between edges, the first fall uses the saved sample and ends the batch. Modes 2 and 3 still force OUT high immediately when GATE goes low.

## Speaker intervals

A speaker has up to eight mixer pins and one gated input. `Speaker::update_levels()` tabulates
the signed level for each possible count of high pins on reset and on every volume change,
including volume restored by `GenericSound::load_state()`. Round each level with the original
integer division **before** weighting it by its duration. With no connected pins the level
is the positive amplitude. Only `input` passes through `enable`. The raw `area` integral counts
only high mixer pins and advances even when sound is off.

A `clock_feed` sends constant-level intervals. For mixer pins alone, with no external
sources or idle checks, `GenericSound::accumulate_partial()` can add the interval directly
when it ends strictly inside a sample. Exactly reaching or crossing the boundary goes
through `sample_span()` and the usual mixer, filters and output. This keeps the fractional
phase and partial sum current for snapshots and volume changes. A WAV or video is a consumer
even with playback closed. Muting affects output only. Speakers clocked per instruction keep
their original integration boundaries. The partial sound samples self-test compares the
muted video path against one tick at a time, including a gap between captures.

## Memory mapper

- [PageMapper](../../src/emulator/devices/common/page_mapper.cpp) selects a memory bank inside a mapped range. The highest slot, including any reserved by `pages`, determines the selector mask. Keep holes in the table, including the unused codes above the last slot. The Ириша uses only four of sixteen codes. Check the target type and index in `load_config()`, then validate the shared segment mask in `wiring_complete()` when even later RAM and ROM declarations have a size. See [page-mapper](../CONFIG.md#page-mapper) and [work-page-mapper](../../tests/scripts/work-page-mapper.ecat).
- `LOG mapper.crc32(first,last)` computes CRC-32 (as in zlib) over up to 65536 bytes of the current map. Both ends are inclusive. It uses `get_direct` for each byte, including at a device boundary. No guest bus strobes are generated.
- A binary `rom` with `exact_size = 1` requires the file to fill the socket. By default a shorter image still works.
- `low_byte = 1` on `i8251` and `i8253` connects only AD0…7 for a word cycle, including odd VM2 addresses. By default a word still spans two registers. The PK-11 mapper supplies the same index for both addresses of each register.

CPU holds a direct pointer `mm` to `MemoryMapper` (set in `CPU::load_config()`). All memory/port access goes through this pointer, **not** through the interface system:
- `read_mem(addr)` → `mm->read(addr)` → `MemoryMapper::map()` finds matching `AddressableDevice` → `device->get_value(addr)`
- `write_mem(addr, val)` → `mm->write(addr, val)` → `device->set_value(addr, val, false)`
- Port I/O: `read_port()`/`write_port()` → `mm->read_port()`/`mm->write_port()` (same dispatch via separate port map)

`MemoryMapper::map()` does linear scan of ranges checking: config mask match, address in range, address mask filter, and read/write mode. Returns `_FFFF` (all bits set) when no range matches. The four emulation entry points go through a page cache first, see below; everything else (the debugger, `mmwindow`, scripts) keeps using the scan.

**Word access**: CPUs with a 16-bit bus (the К1801ВМ1 family) use `mm->read_word()` / `write_word()`, which map once and call `AddressableDevice::get_value_word()` / `set_value_word()`. By default the word consists of two little-endian byte accesses. For a peripheral with `byte_wide()` true, the same implementation issues only the low-byte access and reads the high byte as zero. The `i8251` and `i8253` set the inherited `m_low_byte` from their `low_byte` parameter. `Port` and `MemoryMapper` override word access to stay atomic. A `port` with `size > 8` is a true two-byte register: byte accesses pick a lane by address bit 0, word accesses see the whole thing.

- **`cancelinit`**: MemoryMapper feature where range index 0 (marked `[*]` in config) is active only after reset. Flips off when CPU reads an address matching the cancelinit mask. Models Agat boot-ROM-only-at-reset behavior.
- **A 1801 word cycle at an odd address reaches a byte-wide device at that address**: the processor puts the address on the bus as it is, a memory ignores A0 and moves the word at the even address (the БК0011М БЕЙСИК tests a byte variable with a word TST of its odd address). `pdp11core::read_word_checked()`/`write_word_checked()` no longer mask the address; `k1801vm1::read_mem_word()`/`write_mem_word()` send an odd one to `MemoryMapper::read_word_odd()`/`write_word_odd()`, which give a device whose `byte_wide()` is true (the `i8255`, `i8259`, and `mc146818` with `register_step = 1`) the odd register on the low byte (high byte 0) and everything else the even word. Both VM2 paths use `select_bus()` for odd words, so each target in a `through`, `or_read` or snoop chain applies its own byte wiring to the original VA. The selection keeps both byte and word offsets. Within a range, align the VA before applying the range bias. At an odd range start, clear the local low bit for a word since the mapping can already point at the low lane (two adjacent ranges both mapping to RAM[0]). A whole cached page cannot start a range on an odd address within it. The bus cycle is timed and a timeout reported at the even address. `MemoryMapper::read_word()` is untouched: an x86 reads an unaligned word with it. The `i8255` also answers a word at an even address with that one register (`get_value_word()`/`set_value_word()`): RBTRON.SAV on the УК-НЦ drops the printer strobe with `BIC #200,@#177102`, and as two bytes the second wrote the control word back and cleared the ports. The ВМ3 (`vm3_read()`) is not affected
- **`portstomemory = 1`**: Routes port I/O to the memory address map instead of the port map. Used by Agat-9 (6502 has no separate I/O space).
- **The mapper resolves a whole 512-byte page at once, and the config value is part of the tag**. `MemoryMapper::fill_page()` walks the ranges in declaration order until it has resolved both directions. The first read and the first write can have different devices and biases (`offset_r`, `offset_w`). A full-page ROM over a routed MMU can supply the read while the MMU times out the write. A non-strict range acknowledges even the opposite direction, so `responds()` can be true with no data transfer. The search for an actual target in that direction continues. A routed timeout ends the search for that direction. Partial pages, address filters, `or_read` and `through` encountered during the search still require the full scan.
- A config line change selects a different page tag. Anything changing `ranges[]` or `first_range` must call `invalidate_pages()`, including `load_config`, reset and the `cancelinit` flip. 512 bytes is the largest page that keeps the УК-НЦ ROM window ending at 176777 whole and leaves 177000-177777 in one I/O page.
- **A `routed = 1` range asks its device, address by address** (`AddressableDevice::route()`): answer, pass the address on to the ranges after it as if the range were not there, hold the bus with no reply, answer a write and pass it on (like `through`), or answer a read OR-ed with the ranges after it (like `or_read`). `route()` must be side-effect free - `map()`, `map_read()` (which then skips its read-modify-write memo), `responds()`, `fill_page()`, `peek_read_device()` and the debugger all ask it. The page cache asks it once per 512-byte page (at both ends, both ways, for an aligned full device page) and keeps an ANSWER / TIMEOUT / PASS-both-ways answer, so the device must answer uniformly within a page except where it answers THROUGH or OR (those pages stay uncached), and must call `MemoryMapper::routing_changed()` whenever its answers change - the СМК does on a mode change. `map()` reports the route through its optional last argument, so the read and write loops do not ask twice. The СМК-512 of the БК (`smk512`) is the user: one range over 100000-177777 placed before the machine's own memory, which by its mode covers, switches off or leaves alone. Its spec is the gid АльтПро test v4.77F (tables `CODS`/`CODSR11`), run by `tests/scripts/smk-altpro-*.ecat`; the replica's RAM beats ROM and machine RAM on a read but is OR-ed with the I/O registers (the test polls 177716 in mode All, where its own sync word lies underneath), and the machine starts at 166400 because in SYS the ROM covers 177716 too
- **A routed device can listen to writes without answering them: `ROUTE_SNOOP`** (writes only). The device stores the value and the cycle goes on to the ranges after it as if the device were not there: they answer, `last_device` (and so the bus timing) is theirs, and with nothing below the write times out. It exists for the shadow windows of the AZBK, which copy every write into the БК's own RAM without asserting RPLY; THROUGH would have given those writes the AZ's timing. `fill_page()` keeps such a page cached, remembering the listener in `MapperPage::snoop` (one per page; the read side must be PASS): `write()`/`write_word()` hand it the write before `device_w`, and `goes_through()` / `responds()` treat SNOOP as THROUGH / PASS
- **`state_pages = 1` on a `ram` saves only its non-zero 4 KB pages**: a bitmap (`pages`) and one blob (`page_data`) instead of the hex dump - still the whole memory, since the load clears it before putting the pages back. The load accepts either form whatever the parameter says. Meant for the 32 MB of the AZBK, of which a program fills a part; the hex dump folds repeated lines, but megabytes of a game's data in it would be tens of megabytes of text
- **A write reaches only the first matching range, unless it is `through = 1`**: `@memory[177714-177715] = ay {mode = w, through = 1}` followed by `port-ppi-out {mode = w}` delivers the write to both. Reads are unaffected; `LOG mapper.map` marks such ranges with `through`
- **Bus timeout is a feature, not an error**: `k1801vm1` aborts the current instruction and traps through vector 004 when an address matches no range. The БК0011М ROM probes for installed memory blocks exactly this way, and without the trap it never starts БЕЙСИК. `MemoryMapper::responds()` answers whether anything is mapped.
- **A register whose read does something must override `get_direct()`**: the dump window, `LOG dev.value` and `MemoryMapper::get_direct()` (which the debugger's dump goes through) read with it, and the default forwards to `get_value()`. Without an override, looking at a channel data register takes the byte, a timer read reloads the counter. `value16` uses `get_direct_word`, including through the mapper. For `byte_wide()` devices the default samples the low byte once via `get_direct`, including odd ports. Other devices retain `get_value_word` with its side effects (e.g. the UKNC HDD tests depend on it). Override it for a separate word peek, as in `pk11-storage` where reading the data port would advance D61 and reading status would acknowledge HD

`pk11-mmu` (`specific/pk11_mmu.*`) reuses a plain `ram`, the ordinary mapper
and a separate `rom` range. It owns HR/UR and two cached 4 KiB bases per
8 KiB window; register writes rebuild only that window. Base/WE changes
keep the stable device behind the mapper cache; active DIS changes and mode
changes call `routing_changed()`. The last RAM range ends at 177677, leaving
the mixed 512-byte I/O page uncached. HALT ROM is `mode=r, strict=1` and
the MMU below refuses the write: there is no fall-through into USER RAM.
`physical_address()` translates a CPU window; `physical_offset()` is the
single installed-module conversion used by CPU, `physical_byte()` (future
beam DMA) and `physical` debugger fields. Selective WE modifies the RAM
array without another bus read; mode 0 stores the byte directly. Both maps,
diagnostic counters and last access are saved, RAM stays with its owner.
`state_restored()` refreshes the buffer, rebuilds pages from the registers
and re-evaluates the restored mode line through normal routing.

Both bytes of an aligned CPU word share the same 4 KiB page and RAM
bank. Check the route again at DIN and use the physical address already
recorded in the last access. An absent bank reads as zero. Keep the original
byte path for an unaligned local offset or a changed route.
Only addresses 174000–177777 can assert raw HALT. The MMU bus observer
can suppress notifications below 174000 after completing a transfer with
tracing off. A trace command and snapshot restore enable all addresses again
so the next transfer can settle any pending raw HALT or virtual cycle.
The PIC and PPI inputs have synchronous callbacks
and register writes update EF themselves. Always finish a pending cycle even
if the last trace entry was consumed at SYNC. See `pk11-reg-mmu-word`.

### Прямой доступ к памяти

`Memory::get_buffer()` даёт байты без проверки адреса, разрешений и вызова обработчиков.
Даже чтение может иметь побочный эффект, например продвижение счётчика в потоковом
режиме ПЗУ. При проверке [исключения для быстродействия](../PRINCIPLES.md)
важно различать доступ процессора через окно и работу с физическими данными платы.

- [PlanePair](../../src/emulator/devices/common/plane_pair.cpp) при сбросе проверяет,
  что оба плана — ОЗУ с `is_plain()` и ненулевыми буферами. Это убирает второй
  виртуальный вызов на каждый байт в пределах меньшего плана. В остальных случаях
  запрос идёт через устройство. [PK11MMU](../../src/emulator/devices/specific/pk11_mmu.cpp)
  требует такое ОЗУ при загрузке. После выбора банка он может прочитать сразу слово
  и применить маску записи без дополнительного чтения по шине.
- А16М и СМК-512 выбирают страницу один раз на слово. Для ОЗУ без `is_plain()`
  сохранён вызов устройства. Для ПЗУ расчёт опирается на обычное чтение по адресу.
  [AZBK](../../src/emulator/devices/specific/azbk.cpp) проверяет `is_plain()` и размер
  памяти как минимум до страницы 0377 включительно. Блиттер, дисковый контроллер
  и дисплей обращаются к физическим страницам независимо от окон БК. При записи
  `touch_page()` отмечает изменения для дисплея.
- Развёртка БК, УК-НЦ, Поиска, Oric и КСМ читает физические данные без повторного
  поиска по карте процессора на каждый байт. Это относится и к дескрипторам строк
  УК-НЦ и знакогенератору в памяти Oric. На КЦГД `vram()` даёт все 17 бит слова
  без изменения защёлки REQA. В [15ИЭ](../../src/emulator/devices/specific/dvk_ie15.cpp)
  развёртка и порты МПУ делят первые 4 КиБ ОЗУ. `IE15IO::wiring_complete()` проверяет
  тип `RAM`, размер и `is_plain()` после настройки всех устройств, включая обработчики
  доступа. Только после этой проверки при сбросе оба устройства получают указатель на буфер.
  Запись второй командой `OTA 00` и сдвиг счётчика проверяет
  [сценарий ДВК-1](../../tests/scripts/work-dvk1-ie15-vram.ecat).
- На Агате-9 дисплей считывает флаги режима и палитры, а диспетчер берёт из таблицы
  номер банка. Само обращение к выбранной памяти проходит через устройство.
  На платах Apple II диспетчер заранее выбирает указатели на страницы обычной памяти.
  Обращения к устройствам слотов идут отдельно. Экран читает основной и дополнительный
  банки и таблицы знаков и цвета, карты расширения — байты ПЗУ, а Disk II — таблицу
  P6 на каждом шаге секвенсора. Здесь предполагаются пассивные таблицы и банки.
- [Загрузчик файлов](../../src/emulator/files.cpp) переносит блоки образов, считает CRC
  ПЗУ и ищет позицию в RAM-диске ORDOS. Эти операции работают с содержимым образа
  и не должны порождать гостевые циклы шины.

На Арго и Юниоре пересылка между банками идёт через `get_value()` и `set_value()`.
Прямой доступ нужен к регистрам ВТ57. Плата читает начальные адреса и счётчики
один раз, удерживает процессор на время пересылки и обновляет оба канала в конце.
Так не приходится обращаться к портам программирования на каждом байте.
В текущей модели после пересылки младшие 14 бит счётчиков равны `$3FFF` на Арго
и нулю на Юниоре.

## Devices

**Подключение AY**. [AY8910](../../src/emulator/devices/common/ay8910.cpp)
моделирует регистры, генераторы, порты и циклы BDIR/BC1. В Правце-8Д эти
линии ведёт VIA (`bus = pins`). У `port` строб `access` общий для слова
и байта. На БК слово 000370 и следующий байт 370 по адресу 177714 дают
одинаковый уровень `value`, хотя первое обращение выбирает регистр 7,
а второе пишет в него 7. Инверсия и срезы линий в конфигурации эту
разницу не передают.

[AYBoard](../../src/emulator/devices/specific/ay_board.cpp) получает ширину
обращения от маппера. Он декодирует порт БК, в том числе выбор TurboSound
и GryphonSound, и порт модуля УК-НЦ. В режиме `direct` младший байт слова
выбирает регистр, старший пишет данные. Фабрика сохраняет по одному объекту
`ay8910` на микросхему, поэтому порядок тактирования, ссылки `mix` и имена
секций снимка остаются прежними. У пары на БК обе секции сохраняют
`selected` независимо от номера регистра. Разъём восстанавливается до
загрузки регистров, микшер пересчитывает состав после неё.
[Тест](../../tests/check_headless.py) `test_bk_ay_state` снимает состояние
между выбором регистра второй AY и первой записью в него.

The optional `fdd` setting `strict_mfm = 1` uses full cylinders and a
uniform sector grid on DSK import. Only the PK-11 profile enables it.
An export which would lose CHRN, deleted marks or CRC errors fails
before opening the file. HFE and the live state retain these fields.
All drives check the stream after reading the advertised HFE length.
A short read leaves the mounted disk and its generation intact. The HFE
decoder alone can accept a zero-filled tail and silently lose sectors.
All floppy formats use the supplied image writer for export. Saving an
empty drive returns a file error without invoking the writer.
Copy DSK payloads from those same validated fields. Decoding again
without the clock marks can mistake ordinary A1 bytes for a sync mark.
All floppy exporters check the byte count and close result before
the window may replace the original image. For HxC MFM the track table
gives each track's length and offset. The first track need not be
representative of the rest.
The PK-11 has three devices with separate state sections. `PK11Storage`
owns D61 and the shared interrupt line. It attaches to `UPD765` (`FDC`)
and `WD1010` (`AddressableDevice`) in `load_config()`. The device manager
clocks and resets each controller. Each saves its own command in progress.
The board supplies both bus interfaces for transfers to and from D61.
It decodes SDH, limits transfers to the remaining buffer space and
signals page boundaries to the WD1010. Both controllers call
`ComputerDevice::reference_clock(8000000)` after loading the clock domain.
This derives the reduced clock ratio, checks any explicit ratio and
keeps the fractional remainder in `clock_stored` across slices and snapshots.
`UPD765` calls `FDD::motion` to publish position, INDEX and spin-up state.
For a pair of drives, a slice shorter than one revolution can bypass
the event loop when neither drive is stepping or spinning up, READY
is unchanged and the next command event is strictly later. Still check
the medium on every execution slice before reducing both unload timers.
A replacement can leave READY unchanged and a new write protection
fault can start an unload. Publish both drives even in this path.
INDEX falls at tick 16000, halfway through byte 62 of the 6250-byte track.

`WD1010` uses a standard `hdd-unit`. Its `protected` field reports guest
write protection. A volatile overlay accepts writes on a read-only file
unless explicitly protected. Switching off volatile mode discards the
overlay and reopens the backing file using a copy of its path. An
in-memory source has no backing path, so this command fails there
and leaves the source attached.
`HddImage::generation()` changes when the media is closed or replaced.
An outstanding write belongs to the original mount, even if a file of
the same name is reinserted. For strict formats, check `file_bytes()`
before using the rounded block count. The drive snapshot includes
the live track ID records together with the data. For `hdd-unit`, omit
the implicit padding at the end of a partial last sector from the snapshot.
Keep the full sector if written in the overlay. DW and UKNC continue to
save their full logical size, including any extension.

**Reserved device names:** Every config MUST have a device named `"cpu"` and one named `"mapper"`. The emulator also looks up `"display"` and `"keyboard"` by name. These four names are hardcoded in `Emulator`; everything else is found by class (`find_devices_by_class()`): the drives (`fdd`), the tape (`tape`), the audio outputs the volume control reaches (`sound`, set by `GenericSound`). `"cpu"` is the *master* processor — its frequency is the machine's time base (`clock_counter`, script delays, `WAIT`) — and `"mapper"` is the default address space a processor gets. A machine may declare more processors; see Clock domains below.

- **`_FFFF`** (`(unsigned int)(-1)` from `utils.h`): Represents "all bits set / no device responded / high-impedance". Returned by `MemoryMapper::read()` on miss; initial value of all interfaces; broadcast by `MODE_OFF` interfaces.
- **What the guest may do and a device does not model is counted, not fatal**: `ComputerDevice::note_unsupported(what)` bumps the `unsupported` field and keeps the text in `unsupported_last`, and the device carries on as close to the chip as it can (the ВТ57 answers a missing register with nothing, the ВВ55 treats port A in mode 1/2 as mode 0, the ВГ93 answers Read Address/Track with not-ready). `DeviceManager::error()`, which stops the machine, is for faults of the emulator itself - a drive asked for a byte outside its sector. A real machine never freezes because a program touched a register, so neither should the emulator; the counter keeps the inaccuracy visible to a script or an MCP client
- **Device lookup is O(N)**: `DeviceManager::get_device_by_name()` does linear scan. Use `required=false` for optional devices to get `nullptr` instead of exception.
- **`-N` entries in `get_registers()` / `get_flags()`**: pairs whose name starts with a dash carry no value — they are blank separators between register groups, drawn (skipped) by `KeyValueArea::paintEvent` and filtered out by the script engine's `pairs_to_string`. Anything else consuming those lists must skip them too.
- **`fdd` `layout` picks the track order by file extension** (`cpm:sides|dsk:cylinders`); `save` to an extension with the other order reshuffles tracks on the way out, so the drive doubles as an image converter. Only the sector (`logical`) path honours it; MFM/whole-track paths index `track_indexes[track*sides+side]` directly.
- **A serial line keeps its outside in a `SerialLine`** (`devices/common/serial_line.*`, used by `dl11`, `ins8250`, `pravetz-ulan`): the host port (`HostSerialPort`), the queue of bytes for the receiver (a script's `send`/`sendfile`, a peer device, the U-LAN echo), the commands `connect`/`disconnect`/`send`/`sendfile` and the queue in a snapshot (`rx_queued`/`rx_queue`). The registers, interrupts and the character time stay with the device, which calls `next(byte, host)` once per character time: the queue first, then the host port unless a loop or a plug cuts it off. A silent host port is asked once in 8 character times after 4 empty reads, with the step of the receiver unchanged (the U-LAN firmware times its echo by it; `dl11` and `ins8250` used to stretch the step instead). A new serial device takes the same object rather than a `HostSerialPort` of its own
- **Input devices sharing one port go through a `connector`**: interface links are last-writer-wins, so a joystick and a mouse on the same `~data` lines are both `PluggableDevice`s and the `connector` (`devices = joystick|mouse`, `default = none`, `COMMAND up.plug(name|none)`) plugs one. An unplugged device must drive 0 when it leaves, or the port keeps its last value. On the БК the socket is empty by default: a joystick always on the host arrows made programs that poll 0177714 (the TDR demo) run the cursor into the edge
- **Звук**. Устройства наследуют `GenericSound` и переопределяют `calc_sound_value()`. Ядро смешивает сигналы, фильтрует их, пишет WAV и звук видео, регулирует наполнение буфера через `AudioRateMatch`. [AudioDriver](../../src/platform/audio_driver.h) открывает устройство воспроизведения остановленным. После настройки буфера по фактической частоте и размеру периода `GenericSound` запускает вывод. При смене частоты он сначала проверяет `AudioDriver::can_reopen()`, чтобы команда сценария в рабочем потоке WASM не закрыла действующий выход.
- **Latency is the period of the audio device** (`[Sound] period` of the ini, ms; 10, and 40 in the XP build and on the web page, whose ScriptProcessorNode runs on the busy main thread; a power of two of samples there and under SDL): miniaudio holds three periods, `GenericSound`'s buffer one more, but no more than 15 ms. It was 2048 samples at 22050 Hz (93 ms) and the sound came a third of a second late. The data callback gets one whole period; the level the buffer is left at is kept near `m_target` (one period, at most 15 ms: the reserve is against a late slice of the emulation, which runs in 1 ms slices whatever the period, while a late device only makes the buffer grow; on the web page it was 46 ms and is 15, measured on the page with a probe of `buffered`/`underruns`, before `AudioRateMatch`: no underrun in 20 s, also with the main thread blocked 40 ms of every 100) by `AudioRateMatch` (`emulator/audio/rate_match.h`): the producer's steady_clock and the sound card drift apart (100 ppm here, up to 0.2%), so a level low-passed over 1 s drives a PI loop on the rate, at most 0.5%, which settles at the drift and stands still there, and `push_frame()` resamples by it (Catmull-Rom, after the WAV and the video, which stay in emulated time). The target is not fixed either: it starts at the least, and an underrun or a level left under 1/8 of it raises it by what was missing (at least half the starting target, at most once a second, capped at `LATENCY_MAX_MS`, 150), which ends the clicks of a host that stalls without touching a healthy one. A run of empty periods longer than the cap is a stopped machine or a stall no reserve covers, and neither that nor the first 3 s of play nor a speed other than 1x (`hold_off()`) counts. After such a gap, at the start and at a change of the setting the rate is not used, at 5 ms a second: the device waits until the buffer has the target (`filling()`), and what catching up puts over it within 250 ms is dropped (`surplus()`), as also after a short gap that raised nothing (a set target too small for the host, the cap): the gap is heard anyway, and the rate would stay at its limit working the surplus off. A raise moves the low-passed level with the target, since the burst of catching up has already put the level there; without that the rate dived to the limit for 6-10 s at every raise. It never comes back down before the next machine: on a host that needs it that would trade latency nobody measures for a click every few minutes. `[Sound] latency` of the ini (ms, 0 = automatic), Settings > Sound > Latency of the window, `COMMAND sound.latency(ms)` of a script, fixes it instead. **Never drop or repeat frames to hold the level, and never let the rate follow the raw level**: one frame in 64 out of a band around the target, as 4.4.0 did, moved a held note by 27 cents with -30 dB sidebands at 689 Hz, for 0.7 s every few seconds at 0.2% of drift, and on a busy host, where the raw level shakes by 5 ms, in bursts a second; the tones of the Агат ЯЗС howled with it while beepers hid it. A period the buffer cannot fill takes nothing and plays the last frame fading out, so what has arrived becomes the reserve (the old code played the part it had and ran dry again on the next period - an underrun a second). Only a burst of five periods + 50 ms over the target drops everything but the target at once. Check by `buffered`/`underruns`/`overflows`/`rate`/`target` of the output from a script run with sound (the headless exe without `--no-sound`, at 1x): the suite runs silent and cannot see any of it, `eCat3-selftest` plays the loop against a model of a device with a tone in it (`check_rate_match()`).
- **`GenericSound` opens the device at `sample_rate` of the config (default 22050 Hz) unless `[Sound] rate` of the ini (Settings > Sound > Sample rate, 0 = Auto) forces one on every machine**: at 22050 everything above 11 kHz is gone, which a beeper does not miss and the Агат ЯЗС does (`Agat-9-yazs.ext` and the AZBK set 44100). **The low-pass filter is a host setting**, `[Sound] filter` (Settings > Sound > Filter, cutoff in Hz, 0 = off, the default); it was the config's `lpf`, 5000 Hz by default, and users found the sound dull, so `lpf`/`lpf_editable` are no longer read. A cutoff at or above half the rate disables the filter (`m_lpf_on`): `ButterworthLowPassFilter::setup()` leaves its coefficients unset for it, and the machine went silent. The menu (and the web page's "Sample rate" box, `wasm_set_sample_rate`) works at once through `Emulator::set_sound_rate()`/`set_sound_filter()`, which reach every output of `audio_devices()`: the machine's and **the speaker a `TapeRecorder` hears its tape through, an audio device of its own that is no device of the machine** (`own_sound()`; the volume slider reaches it too, while mute and latency remain separate). A new rate closes and reopens the device (`close_sound()` + `init_sound()`, a few underruns) **on the calling thread, the one `load_config()` opened it on, with the emulation thread parked between slices** (`Emulator::while_held()`, an `invoke()` whose call waits to be let go): Web Audio exists only on the page's main thread (`window`), and a reopen on the emulation pthread failed there, so on the web `GenericSound::set_sample_rate()` does nothing off the main thread (the script command). It waits for the next machine while a WAV or a video is recorded, whose files keep one rate; a rate the device refuses falls back to the old one. **A device may be closed on another thread than it was opened on** (reopened by the script command on the emulation thread, closed by `drop_machine()` on the GUI thread): the context miniaudio makes for it calls `CoInitializeEx` on the opener and `CoUninitialize` on the closer, which tore down the STA Qt holds on the GUI thread (clipboard, file dialogs), so `MiniaudioDriver::close()` skips that release on a foreign thread. Fields `sample_rate`/`filter`, commands of the same names. **A source may be stereo** (`SoundSource::sound_stereo()` / `sound_sample_left()`): the output then opens two channels and every mono source sounds in both; `sound_sample()` stays the channel a mono output takes, so it must sound right alone - the ЯЗС's two line outputs are opposite in the treble, and summed they cancel it (why the ЯЗС defaults to mono, `stereo = 0`). Video capture stays mono
- **The tape playback level follows the main volume slider**, on the desktop and web page, through `audio_devices()`. Opening the recorder must not change its gain: the old `volume(10)` in the window and web setup forced the signal to 10% and the main slider could not raise it, too quiet for a real computer's tape input.
- **`VideoRenderer::fill()` invalidates `render_pixels` under the OpenGL back end**: it reaches `QImage::fill()`, which detaches the implicitly shared image the widget still holds, so the renderer carries on with a fresh buffer while the pointer `GenericDisplay::set_renderer()` captured keeps addressing the copy the widget is about to free. `I8275Display` blacks the screen out by writing `render_pixels` itself for that reason. The symptom is heap corruption reported in an unrelated thread, minutes later — and only in the windowed MCP build, because there the window (and the surface) is created when a machine is asked for, while `--script` builds it up front.
- **A renderer's `get_screenshot()` must return raw RGBA**, `sx*sy*4` bytes: `Emulator::store_screenshot()` encodes the PNG itself and drops a buffer of any other size (with a line in `cerr`). The contract is written next to the declaration in `renderer.h`; `WasmRenderer` used to return an encoded PNG, which is why it is written down at all. Nothing in the web frontend requests a screenshot yet - there is no C API for scripts there - so `SCREEN` in the browser is correct but unreachable.

## Numbers and radix

- Hex prefix: `$` (e.g., `$FF`), Octal: `&` (e.g., `&177714`), Binary: `#` (e.g., `#1010`), Multiplier: `k` (e.g., `64k`). The same prefixes `format_number()` writes, so a value from a `LOG` line can be typed back in. Octal is what every К1801ВМ1 (БК) document uses; note that the `#` of a PDP-11 listing means an immediate operand, not binary
- **`radix` in the `system` section sets the base of every unprefixed number of that machine** (`radix = 8` in every BK config), and `_` marks the decimals — `clock = _4000000` next to `start_address = 140000`. It is ambient state: `set_default_radix()` (`utils.cpp`) is called by `Emulator::load_config()` from `EmulatorConfigDevice::radix`, and by the script verb `RADIX`. `parse_numeric_value(s)` therefore reads it everywhere; pass `10` explicitly for a number that is **not** the machine's — ini settings, tape format strings, the base of `RADIX` itself, and interface bit ranges in `convert_range()`. Converting a machine to a non-decimal radix means marking every count, size, frequency and delay in its configs **and its scripts** with `_`; the regression suite is what catches a missed one
- **The arguments of a script verb are read in the machine's radix too**, which is easiest to forget when typing commands by hand into an MCP session rather than into a `.ecat` file. On a БК `LOGDEFS 16,8` fails outright (`Invalid numeric value: 8` — an octal number has no digit 8), and `WAIT 1000` silently waits 512 ms; write `LOGDEFS _16,_8` and `WAIT _1000`. The base of `LOGDEFS` is itself such a number, so the octal output of a БК is asked for with `_8`
- **`parse_numeric_value()` parses unsigned**: it used `strtol`, which stops at `LONG_MAX` — 0x7FFFFFFF where `long` is 32 bits — so everything above 2^31 came back as that one wrong number. A bus line nobody drives carries `_FFFF`, and one driven in part carries most of it, so a saved state writes such values routinely.

## Keyboards and input

**Shift on mapped symbols.** `Keyboard::key_event()` merges both physical Shift keys before group filtering. The recorder pairs them by logical key because the final release can have a different scan code. Script key events bypass this host-only count.

`ScanKeyboard`, `MS7007`, `UKNCKeyboard` and `MS7004` use `Keyboard::shift_key()` for the requested level and `shift_symbol()` for a temporary override. Both map syntaxes (`^` / `_` and `+shift` / `-shift`) select the same `ShiftMode`. The most recently pressed marked key still held wins. The key is identified by its host code, since two symbols can share a contact. MS7004 applies ФКС at press time. On release, the previous override or the current Shift level takes effect.

Call these helpers under the device's input lock if it has one. `drive_shift()` runs synchronously on a level change and must not take that lock again. The device orders the change with its contact or scan code. Call `reset_shift()` when clearing input on reset and state load, then restore only the device's saved level if its protocol requires it. Tests include `boot-pk11-input`, `work-uknc-keyboard`, `work-unior-keyboard`, `work-e85-keys` and `test_shift_restore` in `check_headless.py`.

- **The on-screen keyboard presses machine keys, not host keys**: `Emulator::key_event_id(id, press)` goes straight to `Keyboard::key_event_id()` and skips `rus_translate()`, because the drawing shows the machine's own layout — pressing Й on an Орион picture is already `EmuKey::Key_J`, and the ordinary `key_event()` would remap it a second time into О. The names come from the machine's native key table (`keys = <file>`, `picture = <file>.svg`), all start with `key_` so they never collide with a host key name, and `KEYDOWN`/`KEYUP` accept them. That table is what expresses things the host `.map` cannot: on the БК `key_1` sends $31 or $21 depending on the register latch, while `bk.map` has `!/S` and no `1/S` at all
- **Deliver host keys on the emulation thread.** Qt's `host_key()` and `release_host_keys()`, the keyboard drawing and the WASM entry points use `invoke()` before calling `key_event()` or `key_event_id()`. The recorder needs the group filter result when the call returns. Keep the wait outside the host key mutex and the script engine lock. Script verbs already run on the emulation thread.
  On the БК a read of 177716 clears bit 2 through `sys-written`. Its callback and the keyboard's release both update the same port input in `Interface::changed()`. Concurrent read-modify-write operations could leave bit 6 low after the last release. To reproduce on Windows, run a loop of `TST @#177716`, `BR` back on a БК0010-01 with PSW 340 at 10x, tap Left through the window and compare `keyboard.count` with bit 6 of `port-sys-rd.value`. Scripted keys cannot expose this race. The self-test `check_host_key_thread` checks the delivery thread directly. In «Десантник» part 1, 037002 tests bit 6 and 006774 holds the helicopter position.
- **Settings > Keyboard moves host keys onto other host keys** (keypad on the arrows or on U I O / J K L / M , .): a `KeyRemapMode` set by the frontend (`Emulator::set_key_remap()`, ini `[Keyboard] remap`, page `wasm_set_key_remap`), with one table per mode named by the keyboard's own `remap_arrows` / `remap_letters` (`deploy/data/*_ms7004.remap`, `deploy/computers/agat/*_agat.remap`, `host: target` by script names; a target is a host key, so on the Агат `up: kp8` lands on функц 2 through `agat.map` - by position, as the user wanted), applied in `Keyboard::key_event()` before `rus_translate()` and kept in `m_host_down` so the release matches. Only host input is remapped (`host_key()`, `wasm_key_event` pass `host = true`); scripts, MCP and the drawing are not, so the tests do not depend on the setting, and `record_key()` writes the remapped key
- **Key groups block a scan line** (`groups = <file>` of any keyboard, a line per group of the machine's key names; `ms7007.grp` holds the 11 columns of the УК-НЦ matrix, column = (number & 017) - 5): a host key held in a group swallows the press and the release of every other key of that group, and a key swallowed stays swallowed until its own release (`Keyboard::group_filter_locked()`, under `m_host_mutex`). Host input only - `release_host_keys()` therefore lets keys go as host keys, and `record_key()` skips a swallowed key (`last_host_swallowed()`), since a replay is not host input. A keyboard takes part by answering `host_key_id()` (host code -> machine key name): `uknc-keyboard` and `map-keyboard` (its `id_of_code()`). `@hold` in a file: the key that took a group stays down for the machine until the last key swallowed in it is up (`m_group_deferred`; `host_release()` lifts it then, and `record_key()` writes that release through `last_host_released()`). The БК (`bk.grp`, `bk10.grp`) is one `@hold` group over the whole К1801ВП1-014 matrix, not a group per scan line: the chip does not scan - a pressed key resets its column trigger, the column then pulls the key's X line low, and the chip waits for every X to go high, so no second key gives a code on any line and the first is released only when all are up. That came from running the chip's reverse-engineered netlist (github.com/1801BM1/k1801, `014`) in iverilog with a resistive matrix (the bench there has a simplified one); a second key on the same X in another column, held after the first is let go, makes the model chatter with no code. Key places: `docs-external/BK/keybk.pdf`; the chip's code is the place, 8*X + Y for X0-X3, 060 + 8*(X-4) + Y for X4-X9; ПРОБЕЛ is not among the 80 places. ЗАП and СТИР of `bk10.keys` share their 7-bit codes with сдвижка/раздвижка and are left out. `COMMAND keyboard.host("j",1)` presses as the host would, `keyboard.blocked` counts; `work-uknc-kbd-groups` and `work-bk-kbd-groups` are the tests
- **A `map-keyboard`'s `pressed` line is held only by keys that sent a code** (`keys_sent`, plus `ids_down` of the drawing and ПОВТ): a host modifier (Shift, Ctrl, Alt) or a host key the map does not name (F5, Qt's Meta, which is Ctrl on a Mac) does not raise it. On the БК it is bit 6 of 177716, and НР, СУ, АР2 are lines of К1801ВП1-014 of their own, outside the matrix. When every held host key counted, Shift held after the letter it typed kept the line up and MK-DOS/ANDOS autorepeated the letter. The fields `held` and `count` still list every held host key, modifiers too. Test: `work-bk-kbd-modifiers`
- **Lamps of a keyboard drawing**: only `led_rus`/`led_lat` come from the base `Keyboard::indicators()`; a `led_*` nobody reports is drawn as drawn, i.e. lit (the Апогей's `led_power` relies on it). A drawing shared by machines that wire the lamps differently is fixed by keyboard parameters: `led_off = a|b` (always dark - the Ириша darkens the six 15ВВВ lamps only the 15ИЭ drives) and `led_case_lower = led_nr`. The `leds` field of every keyboard lists the lit lamps
- **Host keyboard input uses physical US positions on every frontend**: `host_layout_key()` (`qt_utils.cpp`, tables in frontend-only `host_keymap.h`, shared constants in dependency-free `emulator/emu_key.h`) uses Windows set-1 scan codes (extended codes distinguish navigation), macOS native virtual key codes, or Linux XKB scan codes (evdev + 8 in xcb/Wayland). Digits and punctuation use US Shift symbols, letters A-Z; host Caps Lock and AltGr do not select the symbol. The browser does the same with `KeyboardEvent.code` and `shiftKey`. Unknown codes keep the Qt/browser fallback. The Qt helpers take native host events; programmatic input uses `Emulator::host_key(key, 0, modifiers, press)` directly, since a zero Mac virtual code is the real A key and cannot mark a synthetic event. `host_key_identity()` uses the Mac virtual code + 1 (A has code zero), otherwise the native scan code; both Qt windows use it for `host_key()` and recording, so release matches the original press after a layout/Shift change. Keypad digits/signs keep `EmuKey::Keypad`, decimal is a period, and Mac arrows are not keypad keys. Regression checks: CMake `ENABLE_HOST_KEY_TESTS`, `host-key-tests`, and `node tests/host_key_tests.js`
- **The machine mouse measures a step on the screen widget, not with `get_scale()`**: auto scale (`scale=0`, the shipped default) returns 0 there. The pointer is put back to the middle only when it strays past a quarter of the widget: doing it on every event loops under a fractional Windows scale. Capture lives in `MainWindow::eventFilter`, speed is `[Mouse] speed` in the Settings menu
- **`MOUSE dx,dy[,buttons]` hands its steps out over time**: wait with `WAITFOR mouse.pending == 0`. A recorded movement is written as `_12` / `-_12`, because a БК reads unprefixed numbers as octal
- **TYPE and paste type Cyrillic through the keyboard device, which must say how**: `text_to_keys()` (`keyboard.cpp`) asks `key_for_char(codepoint, key, shift)` for a letter outside ASCII; false means the device does not know, and the letter is an "unknown character". The default is the КОИ-7 rule of the Soviet machines (in РУС a Russian letter is the Latin key of its code, Й - J, Ю - @), only for a keyboard with a РУС/ЛАТ key; a map with `/R` lines (15ВВВ) is searched for the code instead, and a machine of its own layout overrides it (ScanKeyboard: `rus_layout = jcuken` of the Поиск, `koi7-shift` of the Правец-8Д). Around the letters TYPE presses `rus_on_key()` / `rus_off_key()` (default `rus_switch_key()`, `_FFFF` = the keyboard cannot switch) and reads `rus_now()`, so it switches only when needed and puts the register back. The key goes out with `KEY_NO_REMAP` (past the host ЙЦУКЕН remap) and, for a switch that is a chord, `KEY_WITH_CTRL` (`Emulator::key_event()` holds Ctrl around it: УПР+N of the УК-НЦ). `needs_shift_char(ch, key)` decides Shift for a character whose case the key code lost (capitals of the Правец-8А 8-bit table). A new keyboard gets Cyrillic by overriding `rus_switch_key()` (and `key_for_char()` when its letters are not the КОИ-7 keys); `KEY_NO_REMAP` gets the key to the machine even where the device does not track РУС (the Орион takes it from a lamp)

## Adding a CPU, a device, a machine

**Add a new CPU type:**
1. Create `emulator/devices/cpu/newcpu.cpp/h` inheriting from `CPU`
2. Implement instruction decode/execute cycle
3. Add to `src/emulator_sources.cmake`, the one core list every build includes (desktop, console, web)
4. Register the factory in `Emulator::register_devices()`. The debugger asks the processor for its disassembler: override `disasm_table()` to name a table in `deploy/data/*.dis`, or `create_disasm()` to return a `DisAsm` subclass when the instruction set does not fit the table format (see `k1801vm1::create_disasm()` and `disasm_pdp11.cpp`). A decoder fills `DisasmLine` in `decode()`: the length, `valid` (false for an opcode the processor does not have - the backward disassembly trusts only real instructions), the flow (`FLOW_JUMP`/`CALL`/`RET`, `conditional`) and the target when the instruction names it; a table marks the flow in a column after the length (`J`, `JC`, `C`, `CC`, `R`, `RC`, `JI`/`CI` for a jump or call through a register or cell, `@hex` for an implied target such as `RST 38H`), the 6502 tables have their addressing mode before it. The debugger and the step over use it; `over_commands` is gone. Also for the debugger: `register_radix()` when `get_registers()` is not hex, `set_flag()`, `get_sp()` / `stack_address()` / `stack_entry_bytes()`, `stack_grows_up()` and `stack_peek()` for a stack that pushes upwards or lies outside `peek_mem()` (the 8051), `waiting()` (WAIT/HLT: a step goes on to the interrupt), `get_history()` for a processor that keeps one, `poke_mem()` with the processor's own address translation. `execute()` calls `debug_before()` before the instruction and `debug_after()` after it, both only when `m_debug != DEBUG_OFF`. A processor that counts the bus cycles of the instruction it executes answers `bus_time()` with the moment of the access in progress (the 6502 does, with its dummy reads): a device clocked in batches after the instruction but tied to the processor's clock (the Disk II sequencer, `apple2-disk2`) runs itself up to that moment on an access, so the timed loops of DOS see it at the right clock
5. Reference in `.cfg` files via `device_id: newcpu {}`

**Адреса процессора в отладчике.** Основание задаёт `register_radix()`. Листинг
и дамп используют `debug_space()` в байтах, по умолчанию размер маппера или 64 КиБ.
Если адреса процессора не совпадают с физическими, переопределите `direct_mapper()`
вместе с `peek_mem()`, `poke_mem()` и `mem_writable()`. Для ВМ3 и F-11
`direct_mapper()` возвращает `nullptr`. Подпись владельца ячейки по физическому
адресу остаётся во вкладке маппера.

На ВМ3 и F-11 `vm3_peek_address()` отдельно сообщает успех трансляции. Нулевой
физический адрес допустим. При отказе MMU отладчик возвращает `$FF` за каждый
байт, запрещает редактирование и не обращается к мапперу. При успехе запись
по-прежнему подчиняется правилам редактора памяти. Отладочный доступ не меняет
SR0 и PDR и не вызывает ловушку. При выборке команды самим процессором с
отсутствующей страницы срабатывает вектор `250`. Это проверяют сценарии
[ВМ3](../../tests/scripts/cpu-vm3-debug-mmu.ecat) и [F-11](../../tests/scripts/cpu-f11-debug-mmu.ecat),
а запись через интерфейс отладчика — `check_mmu_editor` в `eCat3-selftest`.

Особую запись адресов задаёт `format_address()` декодера из `CPU::create_disasm()`.
Если текст или цель перехода зависят от регистра, декодер сообщает об этом через
`has_context()`. Для [листинга Qt](frontends.md#debugger) `capture_context()`
фиксирует значение до отрисовки и возвращает `true` при его изменении.
Собственный декодер процессора работает в потоке эмуляции с текущими регистрами.

**Add a new device:**

A card that must know which chip sits in a ROM socket (an inverted image, a revision) asks `ROM::image_name()`: the image as the configuration names it (`image` or `image_1`), not the resolved path (`apple2_cards.cpp`).

1. Create `emulator/devices/common/newdevice.cpp/h` (or `specific/` for machine-specific)
2. Inherit from `ComputerDevice` (generic) or `AddressableDevice` (memory-mapped/port-mapped)
3. Declare `Interface` members in the class body; they self-register on construction
4. Implement `get_value(addr)` / `set_value(addr, val, force)` for addressable devices, `clock(counter)` for clocked devices, and `interface_callback(id, new_val, old_val)` for reactive devices
5. Add a `create_xxx(InterfaceManager*, EmulatorConfigDevice*)` factory function in the `.h`, implement it in the `.cpp`
6. Register the factory in `Emulator::register_devices()` in `emulator.cpp`
7. Add source files to `src/emulator_sources.cmake`
8. Optional: override `get_device_fields()` / `get_field()` and `get_device_commands()` / `send_command()` to expose state and actions to scripts
9. Override `save_state()` / `load_state()` for anything a cold start does not reproduce — the base class already carries the device's interfaces and its fractional clock, so most devices need only their own registers. See "Saved state" above for what must not go in and what belongs in `state_restored()` instead

**Add a new computer configuration:**
1. Create `.cfg` file in `deploy/computers/` subdirectory (e.g., `my_machine/config.cfg`)
2. Define system, CPU, memory, devices, and interface connections
3. Place ROM/disk images in same directory
4. Create matching `.md` file with user-facing description
5. No code recompilation needed

## Build structure

Three rendering backends controlled by compile flags:
- `RENDERER_QT`: Software rendering via Qt painter
- `RENDERER_SDL2`: Hardware-accelerated via SDL2 (preferred for Windows 7)
- `RENDERER_OPENGL` (default for Qt6 debug): OpenGL rendering (best performance)

Selected at build time with `-DRENDERER_OPENGL=1` / `-DRENDERER_SDL2=1` / `-DRENDERER_QT=1`. A windowed build needs exactly one, and configuration stops otherwise. A Debug build that names none gets OpenGL with Qt 6 and SDL2 with Qt 5. OpenGL needs Qt 6.

**Build variants** (`src/CMakeLists.txt`):
- `ENABLE_GUI` (ON): the windowed `eCat3`. With `OFF` no `find_package(Qt)` runs at all, so a console-only build configures on a machine without Qt.
- `ENABLE_HEADLESS` (OFF): the console frontend `eCat3-headless` in `src/headless/`. Console subsystem, links no Qt, draws into `NullRenderer`. Needs a C++17 toolchain, so the XP/Win7 kits refuse it. It reproduces the regression suite byte for byte, references included.
- `ENABLE_SELFTEST` defaults to the initial value of `ENABLE_HEADLESS`. It builds `eCat3-selftest` from `tests/selftest/` and registers it with CTest. This executable can also be built alone. With Python 3, CTest adds the static checks `check_deploy` and `check_tables`, plus `check_headless` when the frontend is enabled. Only the frontend is installed. The two console targets share `ecat_console_core` (the core objects and `NullRenderer`). MCP sources go directly to the frontends.
- `ENABLE_MCP` (OFF): the MCP server (`src/mcp/`, `src/mcp_bridge.*`, vendored `libs/picojson`). Without the option not one of those files is compiled. A windowed MCP build requires `RENDERER_OPENGL` and fails configuration otherwise; see `docs/MCP.md`.
- The release scripts of Windows 10+, macOS and Linux build every variant in one run: `OPENGL`, `OPENGL-mcp` and `HEADLESS` (console, always with MCP; a `.tar.gz` of `bin/` + `share/ecat/` on macOS and Linux), see `.build/README.md`. The Qt-renderer variant (`QT`, and `QT` next to `SDL2` on the XP/Win7 kits) is built only with the `all` argument.
- **Файлы и порты хоста**. Все фронтенды собирают [src/platform](../../src/platform/) из того же списка, что и ядро. `host_dir` работает с именами UTF-8, каталогами, ссылками, временем изменения и совместным открытием образов. Проверка наличия файла не открывает его для чтения, иначе в Windows можно потерять из виду образ, открытый на запись другим процессом. `checked_file` проверяет полное чтение, сравнение байтов, запись и публикацию через переименование. [Кэш](extensions-and-state.md) в ядре решает, что и когда удалять или переиспользовать.
- `host_system` выбирает корневой каталог пользователя и опрашивает Caps Lock. В `emulator/utils.cpp` остаются порядок поиска, имя `ecat-exts/` и запрет опроса при запуске сценария. `host_serial` реализует неблокирующее чтение порта Windows или POSIX. В WASM открытие возвращает ошибку. Очередь, интервалы опроса и состояние линии хранятся в ядре.
- **Потоки и процессы**. В начале потока эмуляции `host_raise_thread_priority()` запрашивает у ОС максимальный приоритет для этого потока. Если ОС отклоняет запрос, машина продолжает работать. На время жизни потока отрисовки `HostTimerResolution` в Windows запрашивает период таймера 1 мс и отменяет успешный запрос при выходе. Ожидание кадра по событию и расчёт времени остаются в `Emulator::run()`.
- [EncoderProcess](../../src/platform/encoder_process.h) запускает дочерний процесс, передаёт кадры в stdin, перенаправляет вывод в журнал и поддерживает отмену. В WASM запуск возвращает ошибку. [Видеозапись](frontends.md#video-recording) в ядре определяет аргументы FFmpeg, частоту кадров, содержимое WAV и судьбу временных файлов. Для открытия, удаления и переименования файлов используются функции `host_dir`.
- **Вывод звука**. [Фабрика драйверов](../../src/platform/audio_driver.cpp) при каждом открытии переводит `[Sound] period` из миллисекунд в кадры. Для значений вне 2–200 мс она выбирает 10 мс, для XP и Web Audio — 40 мс. SDL и Web Audio требуют округления вверх до степени двойки от 64, у настольного miniaudio минимум 32 кадра. Заголовки SDL нужны драйверу, точке входа Qt и рендереру SDL2. Ядро обходится без них при любом выборе рендерера.
- **Оставшиеся зависимости**. Разбор ZIP, кодеки изображений и дисковых форматов работают с данными в ядре. Для них используются `libs/zip_*`, `lodepng` и `dsk_tools_core`. В ядре ещё есть файловые помощники и UTF-8-потоки `dsk_tools`, в том числе условный `flush()` в `script_log.cpp` для разных реализаций потока. В `emulator.cpp` учёт регистра при сравнении путей зависит от `_WIN32`, а `WASM_BUILD` выбирает выдачу каждого кадра на canvas. Исключение для `thread_compat.h` сохраняет поддержку MinGW 4.9.2 для XP, в котором нет нужной реализации `std::thread` и `std::mutex`.
- **Единый список исходников**. [emulator_sources.cmake](../../src/emulator_sources.cmake) задаёт `ECAT_CORE_SOURCES` для окна Qt, `ecat_console_core` и WASM. Файлы ядра добавляют только сюда. `GUI_SOURCES` содержит файлы, которым нужен Qt. По умолчанию в сборку входят драйвер miniaudio и библиотека с теми же флагами `MA_NO_*`. При `USE_SDL_AUDIO=ON` собирается только драйвер SDL2. Выбор рендерера от этого флага не зависит.
- **Строгий C++11**. Обычная сборка `ecat_console_core` использует C++17. Для проверки совместимости ядра запустите [отдельную цель `check_core_cxx11`](../BUILD.md#строгий-c11-для-ядра).
- **The Wasm build sees libc macros the desktop ones do not**: Emscripten's `limits.h` defines `PAGE_SIZE` (65536), so a member named so breaks only the web build (`AZBK::PAGE_BYTES` is named for that). A core change is checked with `.build/build-wasm.cmd` too, not only with the desktop builds
- **Only `dsk_tools_core` of the `dsk_tools` submodule is built**: helpers, `Result`, the Agat track decoders (`include/dsk_tools/core.h`). The submodule is added `EXCLUDE_FROM_ALL`, so its loaders, file systems and viewers (some 75 files) are never compiled; a file of eCat3 includes `dsk_tools/core.h`, and `dsk_tools/dsk_tools.h` does not even compile here (its headers are not on the include path). Something more from the library means moving it into the core there, not linking the full `dsk_tools`
- **`globals.h` is generated**: Produced by `configure_file(globals.h.in ...)` at CMake configure time into the build directory, one per build directory. Do NOT edit it; edit `globals.h.in` or CMake variables instead. It used to be written into `src/`, where every build directory overwrote the others' copy; the configure step deletes a `src/globals.h` left from then, since it would be found first.

**Update translations:**
```bash
cd .build
./update_translations.bat  # Or update_translations.sh on Unix
# Edit .ts files in Qt Linguist
```
Without the IDE: `cmake --build <build dir> --target update_translations` (on Windows with `__COMPAT_LAYER=RunAsInvoker` in the environment) adds new strings to `src/translations/*.ts` as unfinished; the Russian and Bulgarian texts go into `ru_ru.ts` and `bg_bg.ts` by hand. A new language is a `.ts` in `TS_FILES` and `SUPPORTED_LANGUAGES` (`src/CMakeLists.txt`), a flag in `resources.qrc` and an item in `MainWindow::add_languages()`. The `.qm` files are generated on the next build and are not in git.

- **C++11 baseline** (`CMAKE_CXX_STANDARD 11`): The emulator core targets C++11 for MinGW 4.9.2 (Windows XP) compatibility. Modern compilers (MSVC, MinGW 13+) build with C++17 features enabled selectively (e.g., `USE_MINI_INI` requires `<filesystem>`).
- **Threading**: `thread_compat.h` provides `compat_mutex` (use it instead of `std::mutex`) and, in the QThread variant only, `EmuThread`; the std variant uses `std::thread` behind `#if USE_QT_THREADING` (see `emulator.cpp`). On MinGW < 5 the Qt classes are used; `FORCE_QT_THREADING` / `FORCE_STD_THREADING` override auto-detection.
- **Qt macros also reach the core on MinGW < 5** through `thread_compat.h`: avoid identifiers `signals`, `slots` and `emit` in core declarations (the PK-11 MMU helper is `update_signals()` for this reason).
- **Qt-free core boundary**: Code under `src/emulator/` must not include Qt headers directly. The only exception is `thread_compat.h`, which uses Qt threading behind `#if USE_QT_THREADING`. Qt-dependent utilities live in `src/qt_utils.h/cpp` (outside the core).
- **Keyboard codes**: `EmuKey` namespace in `keyboard.h` defines key constants with values matching `Qt::Key`, so Qt frontends pass `event->key()` directly. Non-Qt frontends (Wasm, SDL) use the same `EmuKey::` constants.
- **Some files are committed with CRLF** (`git ls-files --eol` shows `i/crlf`: `i8255.cpp`, `i8257.*`, `6502.*`, `i8080.*`, `z80.*`, `globals.h.in`). A script that rewrites such a file with LF turns the diff into the whole file; preserve the existing line endings.
