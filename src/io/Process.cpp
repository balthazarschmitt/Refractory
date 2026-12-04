#include "io/Process.h"

#include <algorithm>
#include <map>
#include <mutex>
#include <thread>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <csignal>
#include <cstdlib>
extern char** environ;
#endif

namespace proc {

namespace {

// Keeps the end of stderr: FFmpeg's error is in its last lines, and a long decode prints a lot.
constexpr size_t kStderrKeep = 4096;

void appendTail(std::string& s, const char* p, size_t n) {
    s.append(p, n);
    if (s.size() > 2 * kStderrKeep) s.erase(0, s.size() - kStderrKeep);
}

#ifdef _WIN32
std::wstring widen(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
    std::wstring w(size_t(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), n);
    return w;
}

// Quotes one argument the way CommandLineToArgvW (and the C runtime FFmpeg uses) splits them.
void quoteArg(std::wstring& cmd, const std::wstring& a) {
    if (!a.empty() && a.find_first_of(L" \t\n\v\"") == std::wstring::npos) {
        cmd += a;
        return;
    }
    cmd += L'"';
    for (size_t i = 0;; ++i) {
        size_t bs = 0;
        while (i < a.size() && a[i] == L'\\') ++i, ++bs;
        if (i == a.size()) {
            cmd.append(bs * 2, L'\\');
            break;
        }
        if (a[i] == L'"') {
            cmd.append(bs * 2 + 1, L'\\');
            cmd += L'"';
        } else {
            cmd.append(bs, L'\\');
            cmd += a[i];
        }
    }
    cmd += L'"';
}
#endif

}  // namespace

struct Process::Impl {
    std::string startError;
    mutable std::mutex errMutex;
    std::string stderrTail;
    std::thread errThread;
    bool started = false, exited = false;
    int exitCode = -1;
#ifdef _WIN32
    HANDLE process = nullptr;
    HANDLE in = nullptr, out = nullptr, err = nullptr;  // our ends
#else
    pid_t pid = 0;
    int in = -1, out = -1, err = -1;
#endif

    void drainStderr() {
        char buf[4096];
        for (;;) {
#ifdef _WIN32
            DWORD n = 0;
            if (!ReadFile(err, buf, sizeof buf, &n, nullptr) || n == 0) break;
#else
            ssize_t n = ::read(err, buf, sizeof buf);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
#endif
            std::lock_guard lock(errMutex);
            appendTail(stderrTail, buf, size_t(n));
        }
    }
};

Process::Process() : d_(std::make_unique<Impl>()) {}

Process::~Process() {
    if (d_->started && !d_->exited) kill();
    wait();
}

bool Process::start(const std::vector<std::string>& args, Options o) {
    if (d_->started || args.empty()) return false;
#ifdef _WIN32
    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
    HANDLE inR = nullptr, inW = nullptr, outR = nullptr, outW = nullptr, errR = nullptr, errW = nullptr;
    auto closeAll = [&] {
        for (HANDLE h : {inR, inW, outR, outW, errR, errW})
            if (h) CloseHandle(h);
    };
    // 1 MB pipe buffers: a frame is several MB and smaller buffers mean many more context switches.
    if ((o.pipeStdin && !CreatePipe(&inR, &inW, &sa, 1 << 20)) || (o.pipeStdout && !CreatePipe(&outR, &outW, &sa, 1 << 20)) ||
        !CreatePipe(&errR, &errW, &sa, 0)) {
        closeAll();
        d_->startError = "Couldn't create pipes";
        return false;
    }
    HANDLE nul = CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);
    STARTUPINFOEXW si{};
    si.StartupInfo.cb = sizeof si;
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput = o.pipeStdin ? inR : nul;
    si.StartupInfo.hStdOutput = o.pipeStdout ? outW : nul;
    si.StartupInfo.hStdError = errW;
    // Only the child's own ends are inherited: two decoders started at once must not inherit each
    // other's pipes, or one would never see the end of its stream.
    HANDLE inherit[3] = {si.StartupInfo.hStdInput, si.StartupInfo.hStdOutput, si.StartupInfo.hStdError};
    SIZE_T attrSize = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &attrSize);
    std::vector<char> attrBuf(attrSize);
    auto* attrs = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attrBuf.data());
    InitializeProcThreadAttributeList(attrs, 1, 0, &attrSize);
    UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherit, sizeof inherit, nullptr, nullptr);
    si.lpAttributeList = attrs;

    std::wstring cmd;
    for (size_t i = 0; i < args.size(); ++i) {
        if (i) cmd += L' ';
        quoteArg(cmd, widen(args[i]));
    }
    PROCESS_INFORMATION pi{};
    const BOOL ok = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE,
                                   CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr, &si.StartupInfo, &pi);
    DeleteProcThreadAttributeList(attrs);
    if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
    // The child's ends belong to it now.
    for (HANDLE* h : {&inR, &outW, &errW})
        if (*h) {
            CloseHandle(*h);
            *h = nullptr;
        }
    if (!ok) {
        closeAll();
        d_->startError = args[0] + " isn't installed or isn't on PATH";
        return false;
    }
    CloseHandle(pi.hThread);
    d_->process = pi.hProcess;
    d_->in = inW;
    d_->out = outR;
    d_->err = errR;
#else
    int in[2] = {-1, -1}, out[2] = {-1, -1}, err[2] = {-1, -1};
    auto closeAll = [&] {
        for (int fd : {in[0], in[1], out[0], out[1], err[0], err[1]})
            if (fd >= 0) close(fd);
    };
    if ((o.pipeStdin && pipe2(in, O_CLOEXEC) != 0) || (o.pipeStdout && pipe2(out, O_CLOEXEC) != 0) || pipe2(err, O_CLOEXEC) != 0) {
        closeAll();
        d_->startError = "Couldn't create pipes";
        return false;
    }
    if (o.pipeStdout) fcntl(out[0], F_SETPIPE_SZ, 1 << 20);  // as on Windows: fewer, larger reads
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    if (o.pipeStdin) posix_spawn_file_actions_adddup2(&fa, in[0], 0);
    else posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    if (o.pipeStdout) posix_spawn_file_actions_adddup2(&fa, out[1], 1);
    else posix_spawn_file_actions_addopen(&fa, 1, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_adddup2(&fa, err[1], 2);
    std::vector<std::string> copy = args;
    std::vector<char*> argv;
    for (auto& a : copy) argv.push_back(a.data());
    argv.push_back(nullptr);
    pid_t pid = 0;
    const int rc = posix_spawnp(&pid, argv[0], &fa, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&fa);
    for (int* fd : {&in[0], &out[1], &err[1]})
        if (*fd >= 0) {
            close(*fd);
            *fd = -1;
        }
    if (rc != 0) {
        closeAll();
        d_->startError = args[0] + " isn't installed or isn't on PATH";
        return false;
    }
    d_->pid = pid;
    d_->in = in[1];
    d_->out = out[0];
    d_->err = err[0];
#endif
    d_->started = true;
    d_->errThread = std::thread([this] { d_->drainStderr(); });
    return true;
}

bool Process::running() const { return d_->started && !d_->exited; }

size_t Process::read(void* buf, size_t n) {
#ifdef _WIN32
    if (!d_->out) return 0;
    DWORD got = 0;
    if (!ReadFile(d_->out, buf, DWORD(std::min<size_t>(n, 1u << 30)), &got, nullptr)) return 0;
    return got;
#else
    if (d_->out < 0) return 0;
    for (;;) {
        ssize_t got = ::read(d_->out, buf, n);
        if (got < 0 && errno == EINTR) continue;
        return got > 0 ? size_t(got) : 0;
    }
#endif
}

bool Process::readFull(void* buf, size_t n) {
    char* p = static_cast<char*>(buf);
    while (n > 0) {
        const size_t got = read(p, n);
        if (got == 0) return false;
        p += got;
        n -= got;
    }
    return true;
}

bool Process::write(const void* buf, size_t n) {
    const char* p = static_cast<const char*>(buf);
    while (n > 0) {
#ifdef _WIN32
        if (!d_->in) return false;
        DWORD put = 0;
        if (!WriteFile(d_->in, p, DWORD(std::min<size_t>(n, 1u << 30)), &put, nullptr) || put == 0) return false;
#else
        // A child that exits early (an encoder error) closes the pipe: the write must fail with
        // EPIPE rather than SIGPIPE ending the app.
        static const bool ignored = [] { return std::signal(SIGPIPE, SIG_IGN) != SIG_ERR; }();
        (void)ignored;
        if (d_->in < 0) return false;
        ssize_t put = ::write(d_->in, p, n);
        if (put < 0 && errno == EINTR) continue;
        if (put <= 0) return false;
#endif
        p += put;
        n -= size_t(put);
    }
    return true;
}

void Process::closeStdin() {
#ifdef _WIN32
    if (d_->in) CloseHandle(d_->in);
    d_->in = nullptr;
#else
    if (d_->in >= 0) close(d_->in);
    d_->in = -1;
#endif
}

void Process::kill() {
    if (!d_->started || d_->exited) return;
#ifdef _WIN32
    TerminateProcess(d_->process, 1);
#else
    ::kill(d_->pid, SIGKILL);
#endif
}

int Process::wait() {
    if (!d_->started) return -1;
    closeStdin();
    if (!d_->exited) {
#ifdef _WIN32
        WaitForSingleObject(d_->process, INFINITE);
        DWORD code = 0;
        GetExitCodeProcess(d_->process, &code);
        d_->exitCode = int(code);
        CloseHandle(d_->process);
        d_->process = nullptr;
#else
        int status = 0;
        while (waitpid(d_->pid, &status, 0) < 0 && errno == EINTR) {
        }
        d_->exitCode = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
#endif
        d_->exited = true;
    }
    if (d_->errThread.joinable()) d_->errThread.join();
#ifdef _WIN32
    for (HANDLE* h : {&d_->out, &d_->err})
        if (*h) {
            CloseHandle(*h);
            *h = nullptr;
        }
#else
    for (int* fd : {&d_->out, &d_->err})
        if (*fd >= 0) {
            close(*fd);
            *fd = -1;
        }
#endif
    return d_->exitCode;
}

std::string Process::error() const {
    if (!d_->startError.empty()) return d_->startError;
    std::lock_guard lock(d_->errMutex);
    std::string s = d_->stderrTail;
    if (s.size() > kStderrKeep) s.erase(0, s.size() - kStderrKeep);
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
    // The last few lines are the error; earlier ones are FFmpeg's banner and stream listing.
    size_t start = s.size();
    for (int lines = 0; lines < 3 && start > 0; ++lines) {
        const size_t nl = s.rfind('\n', start - 1);
        start = nl == std::string::npos ? 0 : nl;
    }
    return start == 0 ? s : s.substr(start + 1);
}

int run(const std::vector<std::string>& args, std::string& out, std::string* err) {
    out.clear();
    Process p;
    if (!p.start(args)) {
        if (err) *err = p.error();
        return -1;
    }
    char buf[1 << 15];
    for (size_t n; (n = p.read(buf, sizeof buf)) > 0;) out.append(buf, n);
    const int code = p.wait();
    if (err) *err = p.error();
    return code;
}

bool onPath(const std::string& program) {
    static std::mutex m;
    static std::map<std::string, bool> known;
    std::lock_guard lock(m);
    if (auto it = known.find(program); it != known.end()) return it->second;
    std::string out;
    // Any FFmpeg tool answers -version; a missing one fails to start.
    const bool ok = run({program, "-version"}, out) == 0;
    known[program] = ok;
    return ok;
}

}  // namespace proc
