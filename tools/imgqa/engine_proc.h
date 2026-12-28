#ifndef KDX_IMGQA_ENGINE_PROC_H
#define KDX_IMGQA_ENGINE_PROC_H
// `engine_proc.cpp` 的跨 TU 面：kdx 子进程生命周期。
//
// 拆的判据是**生命周期边界**，不是行数：会话层（`engine.cpp`）管 HTTP/JSON/超时/重试，
// 本层只回答「怎么把 kdx 起起来、怎么收尸、退出码怎么读」。两平台在这一层的实现不同
// （POSIX fork/exec/waitpid ↔ Windows CreateProcess/WaitForSingleObject），会话层因此
// 逐字共用一份——`_WIN32` 全部关在这个 TU 里。
//
// 将来若换用跨平台进程库（C++26 `std::process` / Boost.Process），替换面就是本文件与
// 对应 .cpp，engine.cpp 不动。

#include <cstdint>
#include <string>

namespace Knodax::imgqa {

/// 由 pid_t 或 HANDLE 强转的进程句柄；-1 = 无进程。
using ProcId = int64_t;

/// kdx 可执行文件（相对 `buildKdxDir()`）的完整路径——Windows 带 .exe。
std::string engineBinaryPath();

/// 起一个 kdx 子进程：cwd = buildKdxDir()，stdout/stderr 接 logPath，profileDir 经继承
/// 环境 KDX_CONFIG_DIR 传入。失败一律抛，不让「会话没起来」伪装成 RPC 超时。
ProcId spawnEngine(const std::string& bin, const std::string& logPath,
    const std::string& profileDir);

/// 非阻塞（block=false）/ 阻塞（block=true）地收子进程；成功返回 true 并写退出状态。
/// 注意状态口径不同：POSIX 是 wait status（要 WIFEXITED/WIFSIGNALED 解），Windows 直接是
/// 退出码；文案转换一律走下面两个函数，别在本层之外解析。
bool procTryWait(ProcId pid, int* code, bool block);
void procClose(ProcId pid);
void procKill(ProcId pid);
std::string exitCodeText(int code);
std::string signalText(int code);

}  // namespace Knodax::imgqa

#endif  // KDX_IMGQA_ENGINE_PROC_H
