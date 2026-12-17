// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: Console entry point: the emulator without a graphical interface

#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

#include "globals.h"
#include "emulator/emulator.h"
#include "emulator/config_ext.h"
#include "emulator/cache.h"
#include "emulator/thread_compat.h"
#include "emulator/utils.h"
#include "headless/renderer_null.h"
//Часть помощников dsk_tools объявлена в его внутреннем заголовке, и звать
//его надо по полному пути: короткий "utils.h" из dsk_tools.h у MSVC попадает
//в emulator/utils.h - он ищет кавычечный include и по цепочке включающих
#include "libs/dsk_tools/src/utils.h"

#include "emulator/script/platform_launch.h"

#ifdef ENABLE_MCP
    #include "mcp/mcp_server.h"
    #include "mcp/mcp_session.h"
#endif

#include "headless/console_args.h"

namespace fs = std::filesystem;

namespace {

//True once the emulation thread has ended on an error: nothing will move any
//more, and a script waiting for the machine would wait until the process is
//killed. Says why, once - a run that died is exactly what stderr is for
bool emulation_died(const Emulator &emulator)
{
    bool fatal = false;
    const std::string why = emulator.machine_error(&fatal);
    if (!fatal) return false;
    static bool told = false;
    if (!told) {
        told = true;
        std::cerr << "Emulation stopped: " << strip_message_context(why) << std::endl;
    }
    return true;
}

struct Options
{
    std::string config;
    std::string script;
    std::string platform;   //--platform: the program is started by a launch script
    std::string program;    //The file it runs, a positional argument
    std::string workdir;
    bool mcp = false;
    bool mcp_trace = false;
    bool no_sound = false;
    std::string speed;
    std::string print_config;
    bool help = false;
    bool version = false;
    bool bad = false;
    std::string bad_argument;
};

std::string lowercase(const std::string &s)
{
    std::string r = s;
    for (size_t i = 0; i < r.length(); i++)
        r[i] = static_cast<char>(tolower(static_cast<unsigned char>(r[i])));
    return r;
}

std::string extension_of(const std::string &s)
{
    const size_t dot = s.find_last_of('.');
    const size_t sep = s.find_last_of("/\\");
    if (dot == std::string::npos) return std::string();
    if (sep != std::string::npos && dot < sep) return std::string();
    return lowercase(s.substr(dot + 1));
}

//A UTF-8 name as a path of the host, and back
fs::path u8(const std::string &s) { return fs::u8path(s); }

//An absolute name for a file given relative to the current directory: a
//script built from it starts in another one
std::string absolute_utf8(const std::string &file)
{
    if (file.empty() || is_absolute_path(file)) return file;
    std::error_code ec;
    const fs::path p = fs::absolute(u8(file), ec);
    return ec ? file : p.generic_u8string();
}

//The same options as the windowed build, parsed by hand: this frontend has no
//Qt and therefore no QCommandLineParser
Options parse_options(const std::vector<std::string> &args)
{
    Options o;
    const int argc = static_cast<int>(args.size());
    for (int i = 1; i < argc; i++)
    {
        const std::string &a = args[i];
        const bool has_next = (i + 1 < argc);

        if (a == "-h" || a == "--help")          { o.help = true; }
        else if (a == "-v" || a == "--version")  { o.version = true; }
        else if (a == "--mcp")                   { o.mcp = true; }
        else if (a == "--mcp-trace")             { o.mcp_trace = true; }
        else if (a == "--no-sound")              { o.no_sound = true; }
        else if ((a == "-c" || a == "--config")  && has_next) { o.config  = args[++i]; }
        else if ((a == "-s" || a == "--script")  && has_next) { o.script  = args[++i]; }
        else if (a == "--platform"               && has_next) { o.platform = args[++i]; }
        else if (a.compare(0, 11, "--platform=") == 0)        { o.platform = a.substr(11); }
        else if (a == "--workdir"                && has_next) { o.workdir = args[++i]; }
        else if (a == "--speed"                  && has_next) { o.speed   = args[++i]; }
        else if (a == "--print-config"           && has_next) { o.print_config = args[++i]; }
        else if (!a.empty() && a[0] == '-')      { o.bad = true; o.bad_argument = a; }
        else
        {
            //A positional argument is dispatched by its extension, so that a
            //script or a configuration can simply be dropped on the executable.
            //Anything else is a program for --platform to run
            const std::string ext = extension_of(a);
            if (ext == "ecat" && o.script.empty())     o.script = a;
            else if (is_machine_file(a) && o.config.empty()) o.config = a;
            else if (o.program.empty()) o.program = a;
            else { o.bad = true; o.bad_argument = a; }
        }
    }
    //A program without a platform has no machine to go into
    if (!o.bad && !o.program.empty() && o.platform.empty())
    {
        o.bad = true;
        o.bad_argument = o.program + " (a program is run with --platform)";
    }
    return o;
}

void print_help()
{
    std::cout
        << "eCat3 " << PROJECT_VERSION << ", a universal emulator of retro computers (console build)\n"
        << "\n"
        << "Usage: eCat3-headless [options] [file]\n"
        << "\n"
        << "  -c, --config <file.cfg>   Machine configuration to load\n"
        << "  -s, --script <file.ecat>  Script to run, see docs/SCRIPTING.md\n"
        << "      --platform <name> <file>  Run a program or a disk (.bin, .bkd, .img, a\n"
        << "                            .zip...) on the machine of a platform (bk10,\n"
        << "                            bk11m...), see launch/platforms.cfg\n"
        << "      --workdir <dir>       Directory to work in, the one holding computers/\n"
        << "      --no-sound            Do not open an audio device at all\n"
        << "      --speed <factor>      Speed of emulation: 0.25 to 1000, or max (as fast as\n"
        << "                            the host can); a script runs the same at any speed\n"
        << "      --print-config <file>     Print the configuration a machine file resolves to\n"
        << "                            (an extension applied to its base) and exit\n"
#ifdef ENABLE_MCP
        << "      --mcp                 Act as an MCP server on stdin/stdout, see docs/MCP.md\n"
        << "      --mcp-trace           Print the MCP conversation to stderr\n"
#endif
        << "  -h, --help                Show this help\n"
        << "  -v, --version             Show the version\n"
        << "\n"
        << "A positional argument is taken as a script or a configuration by its extension,\n"
        << "anything else as the program of --platform.\n";
}

//Mirrors the platform layout the windowed build resolves in its constructor
struct Paths
{
    std::string work;
    std::string software;
    std::string data;
    std::string ini;
    std::string user_ext;
    std::string cache;
};

Paths resolve_paths(const std::string &argv0)
{
    std::string app_path;
    try {
        app_path = fs::absolute(fs::path(argv0)).parent_path().generic_string();
    } catch (const std::exception &) {
        app_path = ".";
    }
    const std::string current_path = fs::current_path().generic_string();

    std::string root;
    Paths p;

#if defined(_WIN32)
    p.ini = (fs::exists(fs::path(app_path) / "ecat.ini"))
        ? app_path + "/ecat.ini"
        : current_path + "/ecat.ini";
    root = (fs::is_directory(fs::path(current_path) / "computers")) ? current_path : app_path;
#else
    root = (fs::is_directory(fs::path(current_path) / "computers"))
        ? current_path
        : (fs::path(app_path).parent_path() / "share" / "ecat").generic_string();

    #if defined(__APPLE__)
        const char * home = getenv("HOME");
        p.ini = std::string(home ? home : ".") + "/.ecat.ini";
    #else
        const char * home = getenv("HOME");
        p.ini = std::string(home ? home : ".") + "/.config/ecat.ini";
    #endif

    //The console build never creates the per user copy the windowed one makes:
    //if it is not there, the one next to the machines is used as it is
    if (!fs::exists(p.ini)) p.ini = root + "/ecat.ini";
#endif

    //deploy/ecat.ini is the developer's own file and is not in git: a fresh
    //checkout carries only the distributed defaults, and without their
    //[TapeFiles] no tape image loads. The error code is swallowed, because a
    //parallel test run may be making the same copy at the same moment
    {
        std::error_code ec;
        if (!fs::exists(p.ini, ec) && fs::exists(root + "/.ecat.ini", ec))
            fs::copy_file(root + "/.ecat.ini", p.ini, ec);
    }

    p.work     = root + "/computers/";
    p.software = root + "/software/";
    p.data     = root + "/data/";
    p.user_ext = default_user_ext_path(root);
    {
        std::error_code ec;
        const fs::path tmp = fs::temp_directory_path(ec);
        p.cache = ec ? root + "/ecat3-cache/" : (tmp / "ecat3-cache").generic_string() + "/";
    }
    return p;
}

//Absolute, or resolving against the current directory, is taken as is;
//everything else is relative to computers/, exactly as in the windowed build
std::string resolve_startup_path(const std::string &file_name, const std::string &work_path)
{
    if (file_name.empty()) return file_name;
    const fs::path p = u8(file_name);
    if (p.is_absolute()) return file_name;
    if (fs::exists(p)) return fs::absolute(p).generic_u8string();
    return work_path + file_name;
}

// Brings machines up and down. In the console build there is no interface
// thread to marshal to: the MCP server runs on the main thread and calls
// straight in, which is why this frontend needs no bridge at all.
class HeadlessHost
#ifdef ENABLE_MCP
    : public mcp::McpHost
#endif
{
public:
    HeadlessHost(Emulator * e, const std::string &work_path):
          m_emulator(e)
        , m_work_path(work_path)
        , m_quit(false)
        , m_exit_code(0)
    {}

    std::string load_machine(const std::string &config)
#ifdef ENABLE_MCP
        override
#endif
    {
        if (config.empty()) return "A configuration file name is required.";

        if (m_emulator->loaded)
        {
            m_emulator->stop_script();
            m_emulator->stop_emulation();
        }

        const std::string path = resolve_startup_path(config, m_work_path);
        emulator::Result res = m_emulator->load_config(path);
        if (!res)
        {
            m_current.clear();
            return strip_message_context(res.message);
        }

        m_emulator->set_volume(atoi(m_emulator->read_setup("Sound", "volume", "50").c_str()));
        m_emulator->set_muted(m_emulator->read_setup("Sound", "muted", "0") == "1");

        //nullptr for the widget pointer: the null renderer ignores it
        m_emulator->init_video(nullptr);
        m_emulator->run();

        m_current = path;
        return std::string();
    }

    void quit(int code)
#ifdef ENABLE_MCP
        override
#endif
    {
        m_exit_code = code;
        m_quit = true;
    }

    std::string current_machine()
#ifdef ENABLE_MCP
        override
#endif
    {
        return m_current;
    }

    bool should_quit() const { return m_quit; }
    int  exit_code() const   { return m_exit_code; }

private:
    Emulator *  m_emulator;
    std::string m_work_path;
    std::string m_current;
    bool        m_quit;
    int         m_exit_code;
};

} // namespace

int main(int argc, char *argv[])
{
    Options o = parse_options(utf8_arguments(argc, argv));

    if (o.bad)
    {
        std::cerr << "Unknown argument: " << o.bad_argument << std::endl;
        print_help();
        return 2;
    }
    if (o.help)    { print_help(); return 0; }
    if (o.version) { std::cout << "eCat3 " << PROJECT_VERSION << std::endl; return 0; }

    //The launch script is the script of the run and names the machine itself
    if (!o.platform.empty() && (!o.script.empty() || !o.config.empty() || o.mcp || o.program.empty()))
    {
        std::cerr << (o.program.empty()
                      ? "--platform needs the file of a program to run"
                      : "--platform cannot be combined with --script, --config or --mcp")
                  << std::endl;
        return 2;
    }
    //Relative to the directory the user is in, before --workdir moves away
    o.program = absolute_utf8(o.program);

#ifndef ENABLE_MCP
    if (o.mcp)
    {
        std::cerr << "This build has no MCP server. Rebuild with -DENABLE_MCP=ON, see docs/MCP.md."
                  << std::endl;
        return 2;
    }
#endif

    if (!o.workdir.empty())
    {
        std::error_code ec;
        fs::current_path(u8(o.workdir), ec);
        if (ec)
        {
            std::cerr << "Unable to change the working directory to " << o.workdir << std::endl;
            return 2;
        }
    }

    if (!o.mcp && o.script.empty() && o.config.empty() && o.print_config.empty() && o.platform.empty())
    {
        std::cerr << "Nothing to do: the console build needs a script, a configuration or --mcp."
                  << std::endl;
        print_help();
        return 2;
    }

    const Paths paths = resolve_paths(argv[0]);

    //The machine as the emulator would build it, in .cfg syntax: what a saved
    //state carries. Two files that print the same are the same machine, which
    //is how a .cfg rewritten as an extension is checked
    if (!o.print_config.empty())
    {
        MachinePaths mp;
        mp.computers_path = paths.work;
        mp.cache_path = paths.cache;
        EmulatorConfig cfg;
        MachineSource source;
        emulator::Result res = load_machine_description(resolve_startup_path(o.print_config, paths.work), mp, cfg, source);
        if (!res)
        {
            std::cerr << strip_message_context(res.message) << std::endl;
            return 2;
        }
        std::cout << serialize_config(cfg);
        return 0;
    }

    NullRenderer renderer;
    //The order is work, data, software - not the order they are declared in
    Emulator emulator(paths.work, paths.data, paths.software, paths.ini, &renderer);
    //Set before any machine is loaded, and it holds across a change of machine
    if (o.no_sound) emulator.set_audio_enabled(false);
    if (!o.speed.empty())
    {
        const int q = Emulator::parse_speed(o.speed);
        if (q < 0)
        {
            std::cerr << "Invalid speed: " << o.speed << " (0.25 to 1000 in steps of 0.25, or max)" << std::endl;
            return 2;
        }
        emulator.set_speed(q);
    }
    emulator.user_ext_path = paths.user_ext;
    emulator.cache_path = paths.cache;
    //Unpacked archives and inline data nobody has used for a month
    cache_cleanup(emulator.cache_path, CACHE_MAX_AGE_DAYS);
    HeadlessHost host(&emulator, paths.work);

    //A script is parsed before the machine is loaded: its MACHINE command may
    //name the configuration to start with
    std::string config = o.config;
    if (!o.script.empty())
    {
        emulator::Result res = emulator.load_script(
            dsk_tools::file_exists(o.script) ? absolute_utf8(o.script) : o.script);
        if (!res)
        {
            std::cerr << strip_message_context(res.message) << std::endl;
            return 2;
        }
        if (config.empty()) config = emulator.script_machine();
    }
    //--platform is one line of script, PLATFORM: loading it puts the launch
    //script of the platform in its place, and that one names the machine. The
    //name is in the cache, so a log of its errors does not land in deploy/
    const bool launch = !o.platform.empty();
    if (launch)
    {
        emulator::Result res = emulator.load_script_text(platform_script_text(o.platform, o.program),
                                                         platform_script_name(emulator.cache_path));
        if (!res)
        {
            std::cerr << strip_message_context(res.message) << std::endl;
            return 2;
        }
        config = emulator.script_machine();
    }
    if (config.empty()) config = emulator.read_setup("Startup", "default", "");

    int exit_code = 0;

    if (o.mcp)
    {
#ifdef ENABLE_MCP
        //An MCP session leaves the working tree as it found it
        emulator.set_settings_readonly(true);

        mcp::McpSession session(&emulator, &host);
        mcp::McpServer server(&session, PROJECT_VERSION, o.mcp_trace);

        //A machine named on the command line is loaded up front; otherwise the
        //client asks for one with ecat_machine
        if (!config.empty())
        {
            const std::string err = host.load_machine(config);
            if (!err.empty()) std::cerr << err << std::endl;
            else session.arm();
        }

        //Blocks until stdin reaches end of file
        server.run();
        exit_code = host.exit_code();
#endif
    }
    else
    {
        //An explicit script starts with the machine, at its first clock (an
        //embedded one is known only once the machine is loaded)
        if (!o.script.empty() || launch) emulator.arm_script(true);
        const std::string err = host.load_machine(config);
        if (!err.empty())
        {
            std::cerr << err << std::endl;
            return 2;
        }

        //A configuration extension may carry a script of its own. A script
        //given explicitly takes its place
        bool run_script = !o.script.empty() || launch;
        if (!run_script && emulator.has_embedded_script())
        {
            emulator::Result res = emulator.load_embedded_script();
            if (!res)
            {
                std::cerr << strip_message_context(res.message) << std::endl;
                return 2;
            }
            run_script = true;
        }

        if (run_script)
        {
            emulator.start_script();
            //The windowed build polls the engine from a 100 ms timer; here the
            //main thread has nothing else to do
            while (!emulator.script_finished() && !host.should_quit() && !emulation_died(emulator))
                compat_sleep_ms(10);
            //A launch script ends with the program started: the program goes
            //on until the process is killed, as a machine with no script does.
            //One of its commands that failed (a disk image the drive does not
            //take) means the program did not start: that is the end of the run
            if (launch && emulator.script_finished() && !emulator.script_exit_requested()
                && !emulation_died(emulator))
            {
                const std::string error = emulator.script_error();
                if (!error.empty())
                {
                    std::cerr << "The program was not started: " << strip_message_context(error) << std::endl;
                    emulator.stop_emulation();
                    return 2;
                }
            }
            if (launch && !emulator.script_exit_requested())
                while (!host.should_quit() && !emulation_died(emulator)) compat_sleep_ms(50);
            exit_code = emulation_died(emulator) ? 3 : emulator.script_exit_code();
        }
        else
        {
            //A machine with no script: run it until the process is killed
            while (!host.should_quit() && !emulation_died(emulator)) compat_sleep_ms(50);
            if (emulation_died(emulator)) exit_code = 3;
        }
    }

    emulator.stop_emulation();
    return exit_code;
}
