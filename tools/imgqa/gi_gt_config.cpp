// gi_gt_config.cpp —— 冻结配置语义自检的实现（缝与理由 → gi_gt_config.h）。
#include "gi_gt_config.h"

#include <cmath>
#include <stdexcept>
#include <string>

namespace RGL::imgqa {
namespace {

/// 网格 AABB 的 decimal 字面量由同一个 lua 解析器读成 double；1e-9 只吸收十进制→二进制的
/// 表示差，**不吸收**「换了一个盒子」这种米级差。
constexpr double kGiGtConfigAabbTol = 1e-9;

/// 一条布尔门位：值不同即写 `why` 并返回 false。`hint` = 这枚门为什么是量具前提。
bool checkBoolGate(const char* what, bool got, bool want, const char* hint, std::string& why)
{
    if (got == want)
        return true;
    why = std::string(what) + " 读到 " + (got ? "true" : "false") + "，期望 "
        + (want ? "true" : "false") + "（" + hint + "）";
    return false;
}

bool checkAo(const RtgiSceneFacts& f, const GiGtConfigExpect& want, std::string& why)
{
    if (!f.aoStrengthPresent) {
        why = "scene.lua 里没有 `ao.strength` 键（拼错键/被删）——本仪器不消费 SSAO，"
              "它必须在场且为 0.0";
        return false;
    }
    if (want.aoZero && std::abs(f.aoStrength) > 1e-12) {
        why = "scene.lua 的 `ao.strength` = " + std::to_string(f.aoStrength)
            + "，期望 0.0（本仪器不消费 SSAO）";
        return false;
    }
    return true;
}

bool checkGates(const RtgiSceneFacts& f, const GiGtConfigExpect& want, std::string& why)
{
    return checkBoolGate("runtime.lua 的 `rtgi.enabled`", f.rtgiEnabled, want.rtgiEnabled,
               "GT 嵌在主门内；拼错键也表现为这里读到 false", why)
        && checkBoolGate("runtime.lua 的 `rtgi.reference`", f.rtgiReference, want.rtgiReference,
            "GT 总传输 / /gt-direct 的门", why)
        && checkBoolGate("runtime.lua 的 `rtgi.surface_probes`", f.rtgiSurfaceProbes,
            want.rtgiSurfaceProbes,
            "表面档 direct 与表面 cells 的门（`per-surface-probe-total` 的输入）", why)
        && checkBoolGate("runtime.lua 的 `headless`", f.headless, want.headless,
            "RPC 驱动的前提", why)
        && checkBoolGate("diagnostics.lua 的 `rpc`", f.rpc, want.rpc,
            "/readback 与 /gt-direct 的门", why)
        && checkAo(f, want, why);
}

bool checkGrid(const RtgiSceneFacts& f, const GiGtConfigExpect& want, std::string& why)
{
    if (!f.grid.present) {
        why = "runtime.lua 里没有非空的 `rtgi.grid` 子表（AABB/res/rays_per_probe 就是量具）";
        return false;
    }
    for (int a = 0; a < 3; ++a) {
        if (f.grid.res[a] != want.res[a]) {
            why = "rtgi.grid.res[" + std::to_string(a) + "] = " + std::to_string(f.grid.res[a])
                + "，期望 " + std::to_string(want.res[a]);
            return false;
        }
        if (std::abs(f.grid.aabbMin[a] - want.aabbMin[a]) > kGiGtConfigAabbTol
            || std::abs(f.grid.aabbMax[a] - want.aabbMax[a]) > kGiGtConfigAabbTol) {
            why = "rtgi.grid 的 AABB 轴 " + std::to_string(a) + " = ["
                + std::to_string(f.grid.aabbMin[a]) + ", " + std::to_string(f.grid.aabbMax[a])
                + "]，期望 [" + std::to_string(want.aabbMin[a]) + ", "
                + std::to_string(want.aabbMax[a]) + "]";
            return false;
        }
    }
    if (f.grid.raysPerProbe != want.raysPerProbe) {
        why = "rtgi.grid.rays_per_probe = " + std::to_string(f.grid.raysPerProbe) + "，期望 "
            + std::to_string(want.raysPerProbe) + "（高档 = 4R）";
        return false;
    }
    return true;
}

}  // namespace

bool checkGiGtConfigSemantics(const RtgiSceneFacts& facts, const GiGtConfigExpect& want,
    std::string& why)
{
    why.clear();
    return checkGates(facts, want, why) && checkGrid(facts, want, why);
}

void requireGiGtConfigSemantics(const RtgiSceneFacts& facts, const GiGtConfigExpect& want)
{
    std::string why;
    if (!checkGiGtConfigSemantics(facts, want, why))
        throw std::runtime_error("gi-gt: 冻结配置 " + std::string(want.label) + " 语义不成立——"
            + why + "。这些键是量具前提，改它必须重推判据");
}

}  // namespace RGL::imgqa
