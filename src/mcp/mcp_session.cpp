// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: MCP session: drives the emulator, knows nothing about transport

#include <sstream>

#include "emulator/emulator.h"
#include "emulator/script/platform_launch.h"
#include "emulator/script/script_parser.h"
#include "emulator/utils.h"
#include "mcp/mcp_session.h"

namespace {

    //A command that is still waiting while the emulated clock has not moved
    //for this long is not slow, it is stuck: the CPU is halted or the machine
    //never started, and no amount of further waiting will help
    const uint64_t STALL_MS = 250;

    //A runaway LOG in a loop must not eat the memory of a long session
    const size_t MAX_CAPTURED_LINES = 10000;

    std::string cpu_number(const CPU * c, unsigned int v)
    {
        return (c->register_radix() == 8) ? oct_str(v, 6) : hex_str(v, 4);
    }

    //A processor stopped by itself on a breakpoint or a trap caught (no
    //debugger attached, or before it came)
    CPU * cpu_at_stop(Emulator * e)
    {
        if (e->dm == nullptr) return nullptr;
        for (CPU * o : e->dm->get_cpus())
            if (o->break_hit != BREAK_NONE) return o;
        return nullptr;
    }

    //The machine stands because the debugger holds it or a processor ran
    //into one of its stops - not because a CPU halted or a device failed
    bool stop_holds(Emulator * e)
    {
        return e->debug_held() || cpu_at_stop(e) != nullptr;
    }

    std::string caught_text(CPU * c)
    {
        if (c == nullptr || c->caught() == 0) return "a trap was caught";
        if (c->caught() == CATCH_HALT) return "the console entry (halt) was caught";
        return "trap " + c->catch_name(c->caught()) + " was caught";
    }

    //Why the machine is held, in a line: what stopped it, on which processor,
    //where it stands now and, for a trap, where the interrupted program goes
    //on. Read while the machine stands, so the values stand still
    std::string pause_reason(Emulator * e)
    {
        //The reason the debugger recorded holds only while it holds the
        //machine; processors that stopped by themselves are asked instead
        const bool held = e->debug_held();
        CPU * c = held ? e->debug_stop_cpu() : nullptr;
        std::string s;
        switch (held ? e->debug_stop_reason() : (int)Emulator::DSTOP_NONE)
        {
        case Emulator::DSTOP_TRAP:        s = caught_text(c); break;
        case Emulator::DSTOP_BREAKPOINT:  s = "a breakpoint"; break;
        case Emulator::DSTOP_TEMP:        s = "the debugger's stop (until, over, out)"; break;
        case Emulator::DSTOP_STEP:        s = "a step"; break;
        case Emulator::DSTOP_ERROR:       s = "a device error"; break;
        case Emulator::DSTOP_NO_PROGRESS: s = "a step that executed nothing"; break;
        default:
            if (c == nullptr) c = cpu_at_stop(e);
            if (c != nullptr && c->break_hit == BREAK_TRAP) s = caught_text(c);
            else if (c != nullptr && c->break_hit != BREAK_NONE) s = "a breakpoint";
            else s = "a pause";
            break;
        }
        if (c == nullptr) return s;

        s += ", " + c->name + " at " + cpu_number(c, c->get_pc());
        if (c->caught() != 0)
            s += ", the interrupted program goes on at " + cpu_number(c, c->caught_pc());
        return s;
    }

    std::string trim(const std::string &s)
    {
        size_t b = 0;
        size_t e = s.length();
        while (b < e && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r')) b++;
        while (e > b && (s[e-1] == ' ' || s[e-1] == '\t' || s[e-1] == '\r')) e--;
        return s.substr(b, e - b);
    }

    std::string join(const std::vector<std::string> &lines)
    {
        std::string s;
        for (size_t i = 0; i < lines.size(); i++)
        {
            //By position, not by what is already there: an empty first
            //line is a line too
            if (i) s += "\n";
            s += lines[i];
        }
        return s;
    }

} // namespace

namespace mcp {

//------------------------------ CaptureSink -------------------------------//

CaptureSink::CaptureSink()
{
}

void CaptureSink::write(const std::string &line, size_t pc)
{
    compat_lock_guard lock(m_mutex);
    if (m_lines.size() >= MAX_CAPTURED_LINES)
        m_lines.erase(m_lines.begin());
    m_lines.push_back(std::make_pair(pc, line));
}

std::vector<std::string> CaptureSink::drain(size_t pc)
{
    compat_lock_guard lock(m_mutex);
    std::vector<std::string> out;
    std::vector<std::pair<size_t, std::string> > rest;
    for (size_t i = 0; i < m_lines.size(); i++)
    {
        if (m_lines[i].first == pc)
            out.push_back(m_lines[i].second);
        else
        if (m_lines[i].first < pc)
            //Left over by an earlier request that timed out and kept running.
            //Reporting it is the diagnostic; dropping it hides the problem
            out.push_back("[from an earlier command] " + m_lines[i].second);
        else
            rest.push_back(m_lines[i]);
    }
    m_lines.swap(rest);
    return out;
}

std::vector<std::string> CaptureSink::drain_all()
{
    compat_lock_guard lock(m_mutex);
    std::vector<std::string> out;
    for (size_t i = 0; i < m_lines.size(); i++) out.push_back(m_lines[i].second);
    m_lines.clear();
    return out;
}

//------------------------------- McpSession -------------------------------//

McpSession::McpSession(Emulator * e, McpHost * host):
      e(e)
    , m_host(host)
    , m_armed(false)
    , m_last_status_clock(0)
    , m_last_status_ms(0)
{
}

McpSession::~McpSession()
{
    if (e != nullptr)
    {
        ScriptEngine * s = e->script_engine();
        if (s != nullptr) s->set_sink(nullptr);
    }
}

void McpSession::arm()
{
    compat_lock_guard lock(m_mutex);
    arm_locked();
}

void McpSession::arm_locked()
{
    m_armed = false;
    if (e == nullptr || !e->loaded) return;

    //For a startup machine or a bare MACHINE there is no first-clock batch.
    //Create the engine on its reader thread, after reset and snapshot restore.
    e->invoke([this]() {
        ScriptEngine * s = e->script_engine();
        s->stop();
        s->clear();
        s->set_sink(&m_sink);
        s->set_interactive(true);
        s->start(e->clock_now());
    });
    m_sink.drain_all();
    m_armed = true;
}

McpSession::WaitResult McpSession::wait_done(size_t index, unsigned int timeout_ms)
{
    ScriptEngine * s = e->script_engine();

    const uint64_t started  = compat_now_ms();
    const uint64_t deadline = started + timeout_ms;

    uint64_t last_clock  = e->clock_now();
    uint64_t last_change = started;

    for (;;)
    {
        //A machine just loaded is not clocked yet: run() resets it, applies a
        //saved state and only then starts the engine on the commands queued
        //for its first clock. Until then the engine still reads as stopped
        //and the clock stands, and neither means anything; a loaded host
        //took more than STALL_MS over a .ecats (state-poisk-disk)
        if (!e->started())
        {
            const uint64_t now = compat_now_ms();
            if (!e->machine_error(nullptr).empty()) return WaitStalled;
            if (now >= deadline) return WaitTimeout;
            last_change = now;
            last_clock  = e->clock_now();
            compat_sleep_ms(1);
            continue;
        }

        if (s->get_done_pc() > index) return WaitDone;
        if (s->is_finished() || s->is_paused()) return WaitAborted;

        const uint64_t now   = compat_now_ms();
        const uint64_t clock = e->clock_now();
        if (clock != last_clock)
        {
            last_clock  = clock;
            last_change = now;
        }

        //Emulated time is what the delays are counted in, so a frozen clock
        //means the command can never complete, no matter how long we wait
        if (now - last_change >= STALL_MS) return WaitStalled;
        if (now >= deadline) return WaitTimeout;

        compat_sleep_ms(1);
    }
}

McpResult McpSession::run(const std::string &commands, unsigned int timeout_ms)
{
    compat_lock_guard lock(m_mutex);
    return run_locked(commands, timeout_ms);
}

McpResult McpSession::run_locked(const std::string &commands, unsigned int timeout_ms)
{
    //Everything is parsed before anything runs: a batch with a typo half way
    //down must not leave the machine part way through it
    std::vector<std::string> lines;
    std::vector<ScriptCommand> parsed;

    size_t start = 0;
    unsigned int line_no = 0;
    while (start <= commands.length())
    {
        const size_t nl = commands.find('\n', start);
        const std::string raw = (nl == std::string::npos)
            ? commands.substr(start)
            : commands.substr(start, nl - start);
        start = (nl == std::string::npos) ? commands.length() + 1 : nl + 1;
        line_no++;

        const std::string line = trim(raw);
        if (line.empty()) continue;

        ScriptCommand c;
        emulator::Result res = parse_script_line(line, line_no, c);
        //The parser already names the line in its message
        if (!res)
            return McpResult::bad(strip_message_context(res.message) + "\n  " + line);

        lines.push_back(line);
        parsed.push_back(c);
    }

    //PLATFORM becomes the launch script of its platform, MACHINE first, right
    //here: the batch is then split around that MACHINE like any other, and the
    //launch starts at the new machine's first clock, as in a script. Unlike a
    //script, anywhere in the batch - MACHINE may stand anywhere here too
    for (size_t i = 0; i < parsed.size(); i++)
    {
        if (parsed[i].verb != SCRIPT_CMD_PLATFORM) continue;
        if (e == nullptr) return McpResult::bad("No emulator to run on.");
        std::vector<ScriptCommand> launch;
        emulator::Result res = expand_platform_command(parsed[i], std::string(), e->platforms_path, e->cache_path, launch);
        if (!res) return McpResult::bad(strip_message_context(res.message) + "\n  " + lines[i]);
        std::vector<std::string> launch_lines;
        for (size_t k = 0; k < launch.size(); k++) launch_lines.push_back(format_script_command(launch[k]));
        parsed.erase(parsed.begin() + static_cast<std::ptrdiff_t>(i));
        lines.erase(lines.begin() + static_cast<std::ptrdiff_t>(i));
        parsed.insert(parsed.begin() + static_cast<std::ptrdiff_t>(i), launch.begin(), launch.end());
        lines.insert(lines.begin() + static_cast<std::ptrdiff_t>(i), launch_lines.begin(), launch_lines.end());
        i += launch.size() - 1;
    }

    if (parsed.empty()) return McpResult::good("ok");
    //A batch that starts by loading a machine needs none loaded before it
    if (!m_armed && parsed[0].verb != SCRIPT_CMD_MACHINE)
        return McpResult::bad("No machine is loaded. Call ecat_machine first.");
    return run_parsed_locked(lines, parsed, timeout_ms);
}

McpResult McpSession::run_parsed_locked(const std::vector<std::string> &lines,
                                        const std::vector<ScriptCommand> &parsed, unsigned int timeout_ms)
{
    //MACHINE throws away the device manager, the engine state and the queue,
    //so a batch that contains one is run in pieces around it. What follows it
    //is queued before the new machine starts and begins at its first clock,
    //as the lines after MACHINE do in a script: sent after the load, they
    //found the machine already running for as long as the host took, and a
    //register or a count read early differed from run to run (the MCP replay
    //of the test suite). The pieces keep the line numbers of the batch
    for (size_t i = 0; i < parsed.size(); i++)
    {
        if (parsed[i].verb != SCRIPT_CMD_MACHINE) continue;

        std::vector<std::string> output;
        if (i > 0)
        {
            const std::vector<std::string> head_lines(lines.begin(), lines.begin() + i);
            const std::vector<ScriptCommand> head(parsed.begin(), parsed.begin() + i);
            McpResult r = run_parsed_locked(head_lines, head, timeout_ms);
            if (!r.ok) return r;
            if (r.text != "ok") output.push_back(r.text);
        }

        //The queue gets only the lines up to the next MACHINE: the engine
        //ignores MACHINE, so a second one queued with them would leave the
        //rest of the batch on the first machine
        size_t next = i + 1;
        while (next < parsed.size() && parsed[next].verb != SCRIPT_CMD_MACHINE) next++;

        const std::vector<std::string> tail_lines(lines.begin() + i + 1, lines.begin() + next);
        const std::vector<ScriptCommand> tail(parsed.begin() + i + 1, parsed.begin() + next);
        McpResult r = machine_locked(parsed[i].args.empty() ? std::string() : parsed[i].args[0],
                                     &tail_lines, &tail, timeout_ms);
        if (!r.ok)
        {
            if (!output.empty()) output.push_back(r.text);
            return output.empty() ? r : McpResult::bad(join(output));
        }
        if (r.text != "ok") output.push_back(r.text);

        if (next < parsed.size())
        {
            const std::vector<std::string> rest_lines(lines.begin() + next, lines.end());
            const std::vector<ScriptCommand> rest(parsed.begin() + next, parsed.end());
            r = run_parsed_locked(rest_lines, rest, timeout_ms);
            if (r.text != "ok") output.push_back(r.text);
            if (!r.ok) return McpResult::bad(join(output));
        }
        return McpResult::good(join(output));
    }

    ScriptEngine * s = e->script_engine();

    //The whole batch is submitted before anything is awaited, and that is what
    //makes it behave like the same lines in a script: tick() runs the instant
    //commands of one batch without leaving its loop, so they all see the same
    //clock. Waiting on each command in turn would let the machine run on
    //between them, and two consecutive LOGs would not be one snapshot
    const size_t first = s->submit(parsed[0]);
    for (size_t i = 1; i < parsed.size(); i++) s->submit(parsed[i]);

    return await_locked(lines, first, timeout_ms);
}

McpResult McpSession::await_locked(const std::vector<std::string> &lines, size_t first, unsigned int timeout_ms)
{
    ScriptEngine * s = e->script_engine();
    const WaitResult w = wait_done(first + lines.size() - 1, timeout_ms);

    //Output is collected per command, in order, whatever the outcome was
    std::vector<std::string> output;
    for (size_t i = 0; i < lines.size(); i++)
    {
        std::vector<std::string> got = m_sink.drain(first + i + 1);
        for (size_t j = 0; j < got.size(); j++) output.push_back(got[j]);
    }

    if (w != WaitDone)
    {
        //Name the command the batch is actually stuck on, not the last one
        const size_t done = s->get_done_pc();
        const size_t stuck = (done > first && (done - first) < lines.size()) ? (done - first) : 0;
        const std::string &line = lines[stuck];
        const std::string state = ScriptEngine::state_name(s->get_state());

        if (w == WaitStalled)
        {
            //When the machine stopped for a reason of its own, that reason is
            //the answer - not the guess that the CPU was halted
            bool fatal = false;
            const std::string why = e->machine_error(&fatal);
            if (!why.empty())
                output.push_back(std::string(fatal ? "[dead] The emulation thread has ended: "
                                                   : "[machine] The machine stopped itself: ")
                                     + strip_message_context(why));

            if (done < first)
                //The queue is ordered, so a command abandoned earlier blocks
                //everything behind it. Different problem, different cure
                output.push_back("[blocked] An earlier command is still waiting (engine state: "
                    + state + "), so this batch has not started."
                    " Call ecat_cancel to abandon it.");
            else
            if (why.empty() && stop_holds(e))
                //Not a halted CPU: the machine stands at a stop, which is
                //exactly what a breakpoint or a trap caught is meant to do
                output.push_back("[paused] The machine stands at a debugger stop (" + pause_reason(e)
                    + "), so \"" + line + "\" cannot complete until it runs, and it blocks the calls"
                    " after it: call ecat_cancel to drop it, then COMMAND cpu.go() resumes the machine."
                    " Reads (LOG cpu.registers, LOG cpu.caught_pc) need no emulated time and work while"
                    " it stands.");
            else
                output.push_back("[stalled] The emulated clock is not advancing, so \"" + line
                    + "\" can never complete (engine state: " + state + ")."
                    " The CPU is halted or the machine did not start: COMMAND cpu.run() restarts a"
                    " halted CPU, RESET or ecat_machine restarts the machine.");
        }
        else
        if (w == WaitTimeout)
            output.push_back("[timeout] \"" + line + "\" is still running after "
                + std::to_string(timeout_ms) + " ms. Its output, and that of the commands queued"
                " behind it, will be reported with the next call; use ecat_cancel to abandon it.");
        else
            output.push_back("[stopped] The script engine stopped while running \"" + line + "\".");

        return McpResult::bad(join(output));
    }

    return McpResult::good(output.empty() ? std::string("ok") : join(output));
}

McpResult McpSession::status()
{
    compat_lock_guard lock(m_mutex);

    const uint64_t now   = compat_now_ms();
    const uint64_t clock = (e != nullptr) ? e->clock_now() : 0;

    std::ostringstream ss;
    ss << "machine: " << (m_host ? m_host->current_machine() : std::string()) << "\n";
    ss << "loaded: " << ((e != nullptr && e->loaded) ? "yes" : "no") << "\n";
    ss << "armed: " << (m_armed ? "yes" : "no") << "\n";

    if (m_armed)
    {
        ScriptEngine * s = e->script_engine();
        ss << "state: " << ScriptEngine::state_name(s->get_state()) << "\n";
        ss << "pc: " << s->get_pc() << "\n";
        ss << "done_pc: " << s->get_done_pc() << "\n";
        ss << "commands: " << s->size() << "\n";
    }

    if (e != nullptr && e->loaded && e->started())
    {
        //A long step keeps the machine paused while the emulation thread moves
        //the processor: nothing of it is read from here then
        if (e->debug_stepping()) ss << "paused: stepping\n";
        else if (stop_holds(e)) ss << "paused: yes (" << pause_reason(e) << ")\n";
        else ss << "paused: no\n";
    }

    ss << "clock: " << clock << "\n";
    if (m_last_status_ms != 0)
    {
        const uint64_t d_clock = (clock >= m_last_status_clock) ? (clock - m_last_status_clock) : 0;
        const uint64_t d_ms    = (now >= m_last_status_ms) ? (now - m_last_status_ms) : 0;
        //The single most useful number here: a machine whose clock does not
        //move is wedged, and every WAIT submitted to it will hang
        ss << "clock advanced by " << d_clock << " ticks over the last " << d_ms << " ms of real time";
        if (d_clock == 0) ss << " - the CPU looks halted";
        ss << "\n";
    }

    m_last_status_clock = clock;
    m_last_status_ms    = now;

    return McpResult::good(ss.str());
}

McpResult McpSession::devices()
{
    compat_lock_guard lock(m_mutex);
    return devices_locked();
}

McpResult McpSession::devices_locked()
{
    if (e == nullptr || !e->loaded || e->dm == nullptr)
        return McpResult::bad("No machine is loaded. Call ecat_machine first.");

    std::ostringstream ss;
    ss << "name\ttype\tclass\n";
    for (unsigned int i = 0; i < e->dm->device_count; i++)
    {
        DeviceDescription * d = e->dm->get_device(i);
        if (d == nullptr || d->get() == nullptr) continue;
        ss << d->device_name << "\t" << d->device_type << "\t" << d->get()->device_class << "\n";
    }
    return McpResult::good(ss.str());
}

McpResult McpSession::describe(const std::string &device)
{
    compat_lock_guard lock(m_mutex);

    if (e == nullptr || !e->loaded || e->dm == nullptr)
        return McpResult::bad("No machine is loaded. Call ecat_machine first.");

    ComputerDevice * d = e->dm->get_device_by_name(device, false);
    if (d == nullptr)
        return McpResult::bad("There is no device named \"" + device + "\". Use ecat_devices for the list.");

    std::ostringstream ss;
    ss << device << " (" << d->type << ", class " << d->device_class << ")\n";

    const std::vector<DeviceFieldInfo> fields = d->get_device_fields();
    ss << "\nFields, read with LOG " << device << ".<field>";
    ss << " (a ranged one also takes LOG " << device << ".<field>(from,to)):\n";
    for (size_t i = 0; i < fields.size(); i++)
    {
        ss << "  " << fields[i].name;
        if (fields[i].ranged) ss << "(from,to)";
        if (!fields[i].description.empty()) ss << " - " << fields[i].description;
        ss << "\n";
    }

    const std::vector<DeviceCommandInfo> cmds = d->get_device_commands();
    ss << "\nCommands, run with COMMAND " << device << ".<command>(params):\n";
    for (size_t i = 0; i < cmds.size(); i++)
    {
        ss << "  " << cmds[i].name;
        if (!cmds[i].params.empty()) ss << " " << cmds[i].params;
        if (!cmds[i].description.empty()) ss << " - " << cmds[i].description;
        ss << "\n";
    }

    return McpResult::good(ss.str());
}

McpResult McpSession::machine(const std::string &config)
{
    compat_lock_guard lock(m_mutex);
    return machine_locked(config);
}

McpResult McpSession::machine_locked(const std::string &config,
                                     const std::vector<std::string> * tail_lines,
                                     const std::vector<ScriptCommand> * tail,
                                     unsigned int timeout_ms)
{
    if (m_host == nullptr) return McpResult::bad("This build cannot switch machines.");
    if (config.empty())    return McpResult::bad("A configuration file name is required.");

    const bool queued = tail != nullptr && !tail->empty() && e != nullptr;
    ScriptEngine * s = (e != nullptr) ? e->script_engine() : nullptr;

    //Detach on the old machine's thread. Even on the first request, invoke()
    //returns only after run() has passed its SCRIPT_ARMED check. Otherwise
    //that thread can take the new batch and cache the old CPU's ticks/ms.
    if (e != nullptr && e->loaded && s != nullptr)
    {
        e->invoke([s]() {
            s->set_interactive(false);
            s->set_sink(nullptr);
            s->stop();
        });
    }
    m_armed = false;

    //The commands after MACHINE wait in the queue, and run() starts the
    //engine at the new machine's first clock (Emulator::arm_script(), as for
    //a command line script). load_machine() stops the engine but keeps the
    //queue, and nothing is written to the sink until that first clock
    if (queued && s != nullptr)
    {
        s->clear();
        s->set_sink(&m_sink);
        s->set_interactive(true);
        m_sink.drain_all();
        for (size_t i = 0; i < tail->size(); i++) s->submit((*tail)[i]);
        e->arm_script(true);
    }

    const std::string err = m_host->load_machine(config);
    if (!err.empty())
    {
        if (queued) e->arm_script(false);
        return McpResult::bad(strip_message_context(err));
    }

    m_host->show_window();
    if (queued)
        m_armed = e->loaded;
    else
        arm_locked();
    if (!m_armed) return McpResult::bad("The configuration loaded, but the emulator is not running.");

    m_last_status_clock = 0;
    m_last_status_ms    = 0;

    McpResult list = devices_locked();
    const std::string loaded = "Loaded " + m_host->current_machine() + "\n\n"
                               + (list.ok ? list.text : std::string());
    if (!queued) return McpResult::good(loaded);

    //The queue starts at index 0 when run() starts the engine
    McpResult r = await_locked(*tail_lines, 0, timeout_ms);
    std::vector<std::string> output;
    output.push_back(loaded);
    if (r.text != "ok") output.push_back(r.text);
    return r.ok ? McpResult::good(join(output)) : McpResult::bad(join(output));
}

McpResult McpSession::cancel()
{
    compat_lock_guard lock(m_mutex);
    if (!m_armed) return McpResult::bad("No machine is loaded.");

    ScriptEngine * s = e->script_engine();
    s->interrupt();

    std::vector<std::string> left = m_sink.drain_all();
    std::string text = "Cancelled.";
    if (!left.empty()) text += "\nOutput left by the abandoned command:\n" + join(left);
    return McpResult::good(text);
}

McpResult McpSession::screenshot(unsigned int wait_ms, unsigned int timeout_ms,
                                 std::vector<unsigned char> &png)
{
    compat_lock_guard lock(m_mutex);

    if (!m_armed) return McpResult::bad("No machine is loaded. Call ecat_machine first.");

    uint64_t serial_before = 0;
    std::vector<unsigned char> previous;
    e->take_screenshot_png(previous, &serial_before);

    std::string script;
    if (wait_ms > 0) script += "WAIT " + std::to_string(wait_ms) + "\n";
    script += "SCREEN \"-\"";

    McpResult r = run_locked(script, timeout_ms);
    if (!r.ok) return r;

    uint64_t serial_after = 0;
    if (!e->take_screenshot_png(png, &serial_after))
        return McpResult::bad("The render thread produced no image.");
    if (serial_after == serial_before)
        return McpResult::bad("The screen was not captured: the image is the one from a previous call.");

    return McpResult::good(r.text);
}

} // namespace mcp
