// engine_proc.cpp —— kdx 子进程生命周期（从 `engine.cpp` 拆出的第六层缝）。
//
// 拆的判据 = 会话层与进程层的寿命不同：`engine.cpp` 管 HTTP/JSON/超时/重试，本层只管
// 「起进程 / 收尸 / 读退出码」。触发点 = Windows 支持并进来后 engine.cpp 到 541 代码行
// 顶到工具侧 500 上限；但真正的收益是 `_WIN32` 从此只剩这一个落点——会话侧两平台共用。
#include "engine_proc.h"

#include "imgqa.h"  // buildKdxDir

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>  // CreateProcess / WaitForSingleObject（fork/exec 的 Windows 等价路）
#else
#include <sys/wait.h>
#include <unistd.h>
#endif

#include <cstdio>
#include <stdexcept>
#include <string>

namespace Knodax::imgqa {

std::string engineBinaryPath()
{
#ifdef _WIN32
    return buildKdxDir() + "/kdx.exe";
#else
    return buildKdxDir() + "/kdx";
#endif
}

bool procTryWait(ProcId pid, int* code, bool block)
{
#ifdef _WIN32
    HANDLE h = reinterpret_cast<HANDLE>(pid);
    if (::WaitForSingleObject(h, block ? INFINITE : 0) != WAIT_OBJECT_0)
        return false;
    DWORD ec = 0;
    ::GetExitCodeProcess(h, &ec);
    *code = static_cast<int>(ec);
    return true;
#else
    int st = 0;
    if (::waitpid(pid, &st, block ? 0 : WNOHANG) != pid)
        return false;
    *code = st;
    return true;
#endif
}

void procClose(ProcId pid)
{
#ifdef _WIN32
    if (pid != -1)
        ::CloseHandle(reinterpret_cast<HANDLE>(pid));
#else
    (void)pid;
#endif
}

void procKill(ProcId pid)
{
    if (pid == -1)
        return;
#ifdef _WIN32
    HANDLE h = reinterpret_cast<HANDLE>(pid);
    ::TerminateProcess(h, 1);
    ::WaitForSingleObject(h, INFINITE);
    ::CloseHandle(h);
#else
    ::kill(pid, SIGTERM);
    int st = 0;
    ::waitpid(pid, &st, 0);
#endif
}

// wait status / 退出码 → 文案里的退出码（POSIX 被信号杀给 -1，Windows 直接是码）。
#ifdef _WIN32
std::string exitCodeText(int code) { return std::to_string(code); }
std::string signalText(int) { return "0"; }
#else
std::string exitCodeText(int st) { return std::to_string(WIFEXITED(st) ? WEXITSTATUS(st) : -1); }
std::string signalText(int st) { return std::to_string(WIFSIGNALED(st) ? WTERMSIG(st) : 0); }
#endif

#ifdef _WIN32
/// Windows 子进程：CreateProcess 接 logPath 做 stdout/stderr，cwd = build/kdx，
/// KDX_CONFIG_DIR 临时写进父进程环境块（子进程继承），返回后恢复。fork+exec 在
/// Windows 没有等价语义，故单列一档；失败一律抛，不让"会话没起来"伪装成 RPC 超时。
ProcId spawnEngine(const std::string& bin, const std::string& logPath,
    const std::string& profileDir)
{
    char prev[4096]{};
    const DWORD n = ::GetEnvironmentVariableA("KDX_CONFIG_DIR", prev, sizeof prev);
    const bool hadPrev = n > 0 && n < sizeof prev;
    const std::string oldValue = hadPrev ? std::string(prev, n) : std::string{};
    ::SetEnvironmentVariableA("KDX_CONFIG_DIR", profileDir.c_str());

    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE log = ::CreateFileA(logPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &sa,
        CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    STARTUPINFOA si{};  // C++ 聚合初始化只给 cb 会撞 -Wmissing-field-initializers
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = ::GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = log;
    si.hStdError = log;
    PROCESS_INFORMATION pi{};
    std::string cmd = "\"" + bin + "\"";
    const BOOL ok = ::CreateProcessA(nullptr, cmd.data(), nullptr, &sa, TRUE, 0, nullptr,
        buildKdxDir().c_str(), &si, &pi);
    const DWORD err = ok ? 0 : ::GetLastError();
    if (log != INVALID_HANDLE_VALUE)
        ::CloseHandle(log);
    if (hadPrev)
        ::SetEnvironmentVariableA("KDX_CONFIG_DIR", oldValue.c_str());
    else
        ::SetEnvironmentVariableA("KDX_CONFIG_DIR", nullptr);
    if (!ok)
        throw std::runtime_error("CreateProcess 引擎失败（GetLastError="
            + std::to_string(err) + "）");
    ::CloseHandle(pi.hThread);
    return reinterpret_cast<ProcId>(pi.hProcess);
}
#else
/// POSIX 子进程侧的全部动作（fork 之后才跑）：切 CWD → stdout/stderr 接日志 → exec。
/// **不得抛**：异常穿不过 `execl`，失败只能以非零码报出去（120/121/127 各指一处）。
void execEngineChild(const std::string& bin, const std::string& logPath,
    const std::string& profileDir)
{
    if (::chdir(buildKdxDir().c_str()) != 0)
        _exit(120);
    if (freopen(logPath.c_str(), "wb", stdout) == nullptr)
        _exit(121);
    dup2(fileno(stdout), fileno(stderr));
    setenv("KDX_CONFIG_DIR", profileDir.c_str(), 1);
    execl(bin.c_str(), "kdx", static_cast<char*>(nullptr));
    _exit(127);
}

/// POSIX 父进程侧：fork + exec。失败码见 execEngineChild；exec 成功即永不返回。
ProcId spawnEngine(const std::string& bin, const std::string& logPath,
    const std::string& profileDir)
{
    const pid_t pid = ::fork();
    if (pid < 0)
        throw std::runtime_error("fork 失败");
    if (pid == 0)
        execEngineChild(bin, logPath, profileDir);
    return pid;
}
#endif

}  // namespace Knodax::imgqa
