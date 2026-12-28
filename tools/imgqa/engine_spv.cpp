// engine_spv.cpp —— SPV 新鲜度守卫（从 `engine.cpp` 拆出的第四层缝）。
//
// 拆的判据不是行数：`engine.cpp` 加完 `/readback` 回包解析后 514 代码行顶到工具侧 500
// 上限，而这里装着一件**与引擎会话无关**的事——比对 spv 与它自己的源闭包 mtime。它不 fork、
// 不碰 RPC、不认识 profile 目录；改判据（哪些源算闭包）与改会话（超时/重试）是两条不同的
// 改动缝。口径全文见 `checkShadersFresh` 头注释（逐 spv 只比自己的源闭包，不做全局比较）。
#include "engine_spv.h"

#include "imgqa.h"

#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace Knodax::imgqa {
namespace {

namespace fs = std::filesystem;

// ── SPV 新鲜度守卫的三枚小件（口径全文见 `checkShadersFresh`）────────────────────────

/// spv 目录里有没有任何一个 `.spv`：一个都没有 = 从未构建 ⟹ 跳过守卫（后续引擎启动失败兜底）。
bool hasAnySpv(const fs::path& spvDir)
{
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(spvDir, ec))
        if (!ec && e.is_regular_file(ec) && e.path().extension() == ".spv")
            return true;
    return false;
}

/// 清单的一行（`<spv 名> <它自己的源闭包…>`）里比该 spv 新的源，逐条给「源 新于 spv」。
/// 该 spv 未构建（如 target 新加未编译）= 空：引擎启动失败兜底，不在这里喊。
std::vector<std::string> staleDepsOfLine(const fs::path& spvDir, const std::string& line)
{
    std::vector<std::string> out;
    if (line.empty() || line[0] == '#')
        return out;
    std::error_code ec;
    std::istringstream cols(line);
    std::string spvName;
    cols >> spvName;
    const auto spvT = fs::last_write_time(spvDir / spvName, ec);
    if (ec)
        return out;
    for (std::string depRel; cols >> depRel;) {
        const auto depT = fs::last_write_time(fs::path(projectRoot()) / depRel, ec);
        if (!ec && depT > spvT)
            out.push_back(depRel + " 新于 " + spvName);
    }
    return out;
}

/// 「源新于 spv」的总对数 + 要打进异常里的读数行。两者必须分开数：读数刷屏没有信息量，
/// 但总数被截成 5 就是把 N 对过期读成 5 对。
struct StaleScan {
    int pairs = 0;
    std::string lines;
};

/// 一对过期记进总账：`pairs` 照计，读数行只收头 5 条。
void noteStale(StaleScan& scan, const std::string& dep)
{
    ++scan.pairs;
    if (scan.pairs > 5)
        return;
    if (scan.pairs > 1)
        scan.lines += "\n";
    scan.lines += "  " + dep;
}

/// 逐行走完整份清单（口径 = 逐 spv 只比它自己的源闭包，见 `checkShadersFresh` 头注释）。
StaleScan scanStaleSpvs(const fs::path& spvDir, std::istream& manifest)
{
    StaleScan scan;
    for (std::string line; std::getline(manifest, line);)
        for (const auto& dep : staleDepsOfLine(spvDir, line))
            noteStale(scan, dep);
    return scan;
}

}  // namespace

/// D2（批 12.3d）：SPV 新鲜度守卫（mtime 轻版，不核内容）。**所有引擎驱动路径的
/// 统一护**（Engine 构造 + runEngineOnce 起点都调）——"改了 .slang 没构建就测量"
/// 与并行实例污染同级（探针在旧着色器上下判据 = 最贵的假线索）。
///
/// 口径：**逐 spv** 只比"它自己的源闭包"（清单 build/kdx/shader_deps.txt，由每次
/// 构建的 shader_dep_check 目标生成，见 tools/check_shader_deps.py）。刻意不是
/// "最新 .slang vs 最旧 .spv" 的全局比较——增量构建只重编受影响 spv，无关 spv
/// （如 light.mesh.spv）必然比刚改的 .slang 旧，全局口径会让每次增量构建后恒红。
/// 边界：.spv 目录不存在/为空 = 从未构建 → 跳过（后续引擎启动失败兜底）；清单缺失
/// 但 spv 在场 = 构建状态与守卫不同步 → **报错不出声**（失效静默会被读成"新鲜度已检查"）。
void checkShadersFresh()
{
    const fs::path spvDir = fs::path(buildKdxDir()) / "generated_shaders";
    if (!hasAnySpv(spvDir))
        return;

    const fs::path manifest = fs::path(buildKdxDir()) / "shader_deps.txt";
    if (!fs::exists(manifest))
        throw std::runtime_error(
            "SPV 新鲜度无法判定：build/kdx/shader_deps.txt 缺失（正常构建随 shader_dep_check "
            "目标生成）。先 just build 重新生成后重跑。");

    std::ifstream in(manifest);
    if (!in)
        throw std::runtime_error("读不到 " + manifest.string());
    const StaleScan stale = scanStaleSpvs(spvDir, in);
    if (stale.pairs) {
        std::string tail;
        if (stale.pairs > 5)
            tail = "\n  …（共 " + std::to_string(stale.pairs) + " 对）";
        throw std::runtime_error(
            "SPV 疑似过期（测量会跑在旧着色器上）：\n" + stale.lines + tail
            + "\n  修复：just build（重编 SPV；改 shader 契约/schema 再 just reflect）后重跑");
    }
}

}  // namespace Knodax::imgqa
