// gi_ab_config.cpp —— 2AFC 冻结配置语义自检的实现（缝与理由 → gi_ab_config.h）。
#include "gi_ab_config.h"

#include "gi_ab_poses.h"
#include "imgqa.h"

#include <cmath>
#include <stdexcept>

namespace RGL::imgqa {
namespace {

/// fov 对账的容差：只吸收「十进制字面量 → 二进制」的表示差（camera.lua 写 45.0），
/// **不吸收**任何取景改动（改 1 度就是 1 度，这条界不会替它说话）。
constexpr double kGiAbFovTol = 1e-9;

/// 一条布尔门位：值不同即写 `why` 并返回 false。`hint` = 这枚门为什么是 2AFC 的前提。
bool checkBoolGate(const char* what, bool got, bool want, const char* hint, std::string& why)
{
    if (got == want)
        return true;
    why = std::string(what) + " 读到 " + (got ? "true" : "false") + "，期望 "
        + (want ? "true" : "false") + "（" + hint + "）";
    return false;
}

/// `rtgi.direct_gt` 的臂位要求（三种形态三种说法，`why` 必须各自指对人）。
bool checkDirectGt(const RtgiSceneFacts& f, GiAbArm arm, std::string& why)
{
    if (f.rtgiDirectGtKeys > 1) {
        why = "runtime.lua 的 `rtgi` 表里有 " + std::to_string(f.rtgiDirectGtKeys)
            + " 枚 `direct_gt` 同名键——GT 臂是工具**插**一行得到的，源里再写一枚就变成"
              "「后写覆盖前写」：这张图属于哪一臂没有唯一答案（lua 不报错，画面照跑）";
        return false;
    }
    const bool wantOn = arm == GiAbArm::Gt;
    if (f.rtgiDirectGt == wantOn)
        return true;
    why = wantOn
        ? std::string("副本的 `rtgi.direct_gt` 不是 true（GT 臂的注入没生效 = 两臂同源，"
                      "出的是两张一样的图）；键在场次数 = ")
            + std::to_string(f.rtgiDirectGtKeys)
        : "冻结配置的 `rtgi.direct_gt` 是 true（bake 臂必须缺省或 false = 出厂交付态；"
          "写成 true 就没有 bake 臂了）";
    return false;
}

bool checkFov(const RtgiSceneFacts& f, std::string& why)
{
    if (!f.cameraFovPresent) {
        why = "camera.lua 没有 `fovDegrees` 键——工具写死的 fov 是 "
            + std::to_string(kGiAbFovDegrees) + "，而取景确认过的那张图吃的是配置默认值；"
              "两者必须显式对上，不许靠「RPC 不传就沿用」的猜测";
        return false;
    }
    if (std::abs(f.cameraFovDegrees - kGiAbFovDegrees) > kGiAbFovTol) {
        why = "camera.lua 的 `fovDegrees` = " + std::to_string(f.cameraFovDegrees)
            + "，与工具写死的 kGiAbFovDegrees = " + std::to_string(kGiAbFovDegrees)
            + " 不符（`/camera` 的 RPC 必带 fov ⟹ 改哪一侧都会换视角，机位表就不再是"
              "「已渲图确认取景」的那一份）";
        return false;
    }
    return true;
}

}  // namespace

const char* giAbArmName(GiAbArm arm)
{
    return arm == GiAbArm::Gt ? "gt" : "bake";
}

bool checkGiAbConfigSemantics(const RtgiSceneFacts& f, GiAbArm arm, std::string& why)
{
    why.clear();
    return checkBoolGate("diagnostics.lua 的 `rpc`", f.rpc, true,
               "钉机位与出图全靠 RPC，关 = 一台仪器都跑不动", why)
        && checkBoolGate("runtime.lua 的 `headless`", f.headless, true, "RPC 驱动的前提", why)
        && checkBoolGate("runtime.lua 的 `rtgi.enabled`", f.rtgiEnabled, true,
               "bake 臂 = 出厂交付态，而交付态的 GI 就是探针网格 bake（关了就变成「无 GI vs 真 GT」，"
               "量的不是交付画面）", why)
        && checkBoolGate("runtime.lua 的 `rtgi.reference`", f.rtgiReference, true,
               "`/gt-direct` 的前置；两臂都开它，bake 臂不读那张纹理", why)
        && checkFov(f, why) && checkDirectGt(f, arm, why);
}

void requireGiAbConfigSemantics(const RtgiSceneFacts& facts, GiAbArm arm,
    const std::string& label)
{
    std::string why;
    if (!checkGiAbConfigSemantics(facts, arm, why))
        throw std::runtime_error(std::string("gi-ab: 配置 ") + label + "（"
            + giAbArmName(arm) + " 臂）语义不成立——" + why
            + "。这些键是 2AFC 的量具前提，改它必须重推判据");
}

RtgiSceneFacts loadGiAbConfigFacts(const std::string& configDir)
{
    return loadRtgiSceneFacts(configDir);
}

std::string giAbFrozenConfigDir()
{
    return projectRoot() + "/qa/configs/gi_ab";
}

}  // namespace RGL::imgqa
