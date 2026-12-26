// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: External encoder process, input pipe and cancellation

#include "encoder_process.h"

#include <algorithm>
#include <cstring>

#if defined(_WIN32)
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #include <windows.h>
    #include "dsk_tools/core.h"
#elif !defined(__EMSCRIPTEN__)
    #include <csignal>
    #include <cerrno>
    #include <fcntl.h>
    #include <unistd.h>
    #include <sys/wait.h>
#endif

// Normally wait_exit() already released the child. Also cover a recording
// whose worker thread could not be started after launching the encoder.
EncoderProcess::~EncoderProcess()
{
    terminate();
    wait_exit();
}

#ifdef _WIN32
//The quoting CommandLineToArgvW and the C runtime undo
static std::wstring quote_argument(const std::wstring &a)
{
    if (!a.empty() && a.find_first_of(L" \t\"") == std::wstring::npos) return a;
    std::wstring r = L"\"";
    size_t slashes = 0;
    for (size_t i = 0; i < a.size(); i++) {
        if (a[i] == L'\\') { slashes++; continue; }
        if (a[i] == L'"') r.append(slashes * 2 + 1, L'\\');
        else r.append(slashes, L'\\');
        slashes = 0;
        r += a[i];
    }
    r.append(slashes * 2, L'\\');
    r += L'"';
    return r;
}
#endif

#if defined(__EMSCRIPTEN__)

bool EncoderProcess::start(const std::vector<std::string> &, const std::string &, bool, std::string &error)
{
    error = "Video recording is not available here";
    return false;
}
bool EncoderProcess::write_input(const uint8_t *, size_t) { return false; }
int EncoderProcess::wait_exit() { return -1; }
void EncoderProcess::terminate() {}

#elif defined(_WIN32)

bool EncoderProcess::start(const std::vector<std::string> &args, const std::string &log, bool with_input, std::string &error)
{
    SECURITY_ATTRIBUTES sa;
    sa.nLength = sizeof(sa);
    sa.lpSecurityDescriptor = nullptr;
    sa.bInheritHandle = TRUE;

    HANDLE in_read = nullptr, in_write = nullptr;
    if (with_input) {
        if (!CreatePipe(&in_read, &in_write, &sa, 1 << 20)) {
            error = "Unable to create a pipe for ffmpeg";
            return false;
        }
        SetHandleInformation(in_write, HANDLE_FLAG_INHERIT, 0);
    } else {
        in_read = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);
    }
    HANDLE out = INVALID_HANDLE_VALUE;
    if (!log.empty()) {
        out = CreateFileW(dsk_tools::utf8_to_wide(log).c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                          &sa, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    }
    if (out == INVALID_HANDLE_VALUE)
        out = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);

    std::wstring cmd;
    for (size_t i = 0; i < args.size(); i++) {
        if (i) cmd += L' ';
        cmd += quote_argument(dsk_tools::utf8_to_wide(args[i]));
    }

    STARTUPINFOW si;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = in_read;
    si.hStdOutput = out;
    si.hStdError = out;
    PROCESS_INFORMATION pi;
    ZeroMemory(&pi, sizeof(pi));

    //No console window: the emulator is a windowed program, and a console
    //program started from it would get one of its own
    const BOOL ok = CreateProcessW(nullptr, &cmd[0], nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
                                   nullptr, nullptr, &si, &pi);
    if (in_read) CloseHandle(in_read);
    if (out != INVALID_HANDLE_VALUE) CloseHandle(out);
    if (!ok) {
        if (in_write) CloseHandle(in_write);
        error = "Unable to start " + args[0];
        return false;
    }
    CloseHandle(pi.hThread);
    compat_lock_guard lock(m_mutex);
    m_process = pi.hProcess;
    m_input = in_write;
    return true;
}

bool EncoderProcess::write_input(const uint8_t * data, size_t size)
{
    if (m_input == nullptr) return false;
    while (size > 0) {
        DWORD written = 0;
        const DWORD part = (DWORD)std::min<size_t>(size, 1u << 24);
        if (!WriteFile((HANDLE)m_input, data, part, &written, nullptr) || written == 0) return false;
        data += written;
        size -= written;
    }
    return true;
}

int EncoderProcess::wait_exit()
{
    if (m_input != nullptr) {
        CloseHandle((HANDLE)m_input);
        m_input = nullptr;
    }
    if (m_process == nullptr) return -1;
    WaitForSingleObject((HANDLE)m_process, INFINITE);
    DWORD code = (DWORD)-1;
    GetExitCodeProcess((HANDLE)m_process, &code);
    compat_lock_guard lock(m_mutex);
    CloseHandle((HANDLE)m_process);
    m_process = nullptr;
    return (int)code;
}

void EncoderProcess::terminate()
{
    compat_lock_guard lock(m_mutex);
    if (m_process != nullptr) TerminateProcess((HANDLE)m_process, 1);
}

#else

bool EncoderProcess::start(const std::vector<std::string> &args, const std::string &log, bool with_input, std::string &error)
{
    //A write into the pipe of an ffmpeg that has quit must fail, not kill
    //the emulator
    signal(SIGPIPE, SIG_IGN);

    int fds[2] = {-1, -1};
    if (with_input && pipe(fds) != 0) {
        error = "Unable to create a pipe for ffmpeg";
        return false;
    }
    std::vector<char*> argv;
    for (size_t i = 0; i < args.size(); i++) argv.push_back(const_cast<char*>(args[i].c_str()));
    argv.push_back(nullptr);

    const pid_t pid = fork();
    if (pid < 0) {
        if (with_input) { close(fds[0]); close(fds[1]); }
        error = "Unable to start " + args[0];
        return false;
    }
    if (pid == 0) {
        int in = with_input ? fds[0] : open("/dev/null", O_RDONLY);
        if (in >= 0) dup2(in, 0);
        int out = log.empty() ? -1 : open(log.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0644);
        if (out < 0) out = open("/dev/null", O_WRONLY);
        if (out >= 0) { dup2(out, 1); dup2(out, 2); }
        if (with_input) close(fds[1]);
        execvp(argv[0], argv.data());
        _exit(127);
    }
    if (with_input) {
        close(fds[0]);
        fcntl(fds[1], F_SETFD, FD_CLOEXEC);
    }
    compat_lock_guard lock(m_mutex);
    m_pid = pid;
    m_input = with_input ? fds[1] : -1;
    return true;
}

bool EncoderProcess::write_input(const uint8_t * data, size_t size)
{
    if (m_input < 0) return false;
    while (size > 0) {
        const ssize_t n = write(m_input, data, size);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        data += n;
        size -= (size_t)n;
    }
    return true;
}

int EncoderProcess::wait_exit()
{
    if (m_input >= 0) {
        close(m_input);
        m_input = -1;
    }
    if (m_pid <= 0) return -1;
    //Waited for without reaping: until the pid is let go under the lock it
    //cannot be reused, and abort() kills nothing else
    siginfo_t info;
    memset(&info, 0, sizeof(info));
    while (waitid(P_PID, (id_t)m_pid, &info, WEXITED | WNOWAIT) < 0 && errno == EINTR) {}
    compat_lock_guard lock(m_mutex);
    int status = 0;
    pid_t result;
    do { result = waitpid(m_pid, &status, 0); } while (result < 0 && errno == EINTR);
    m_pid = -1;
    return result > 0 && WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

void EncoderProcess::terminate()
{
    compat_lock_guard lock(m_mutex);
    if (m_pid > 0) kill(m_pid, SIGKILL);
}

#endif
