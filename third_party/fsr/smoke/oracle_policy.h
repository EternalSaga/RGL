// oracle_policy.h —— FSR oracle 夹具的 **concept / policy 分层**（dev-only，不进交付路径）。
//
// 为什么用 concept + policy 而不是运行期 if：
//   · 交付库 `ffx_fsr3upscaler_vk` 的 P15 缝在 `FFX_RGL_FSR_DUMP` 宏下才编译 ⟹ 交付侧
//     根本没有事件类型/sink 符号。本头是**第二个**闸门：夹具里 `installOracle<Oracle>()`
//     把真正的 vendor sink 注册放在 `if constexpr (UpscaleOracle<Oracle>)` 里；`NoOracle`
//     不满足 concept ⟹ 实例化时那段代码不存在（连符号引用都没有）。
//   · 三个档位 policy（A0 结构逐位 / A1 同表达式浮点逐位 / B 容差预算）实现同一个概念：
//     `tier()` 给档位元数据，`tierOf(pass, resource, criterion)` 给每个
//     `(pass × 资源 × 判据)` 的档位标签，`capturesRaw()` 给采集范围。
//     落盘/raw 容器/比较**只写一份**（在 fsr_oracle.cpp / imgqa 侧），policy 只回答档位与范围。
//
// 分档判据（口径 → docs/FSR纳入自身_plan.md §4.2 / 用户裁决）：
//   A0 = 结构/离散逐位：资源 manifest、dispatch 维度与顺序、clear/discard/reset 值与语义、
//        frameIndex/resourceFrameIndex 相位、1×1 原子/frame info、LUT/默认常量等精确量。
//   A1 = 同表达式浮点逐位：同设备/同 permutation/同输入/同运算顺序下 raw 逐字节相等；
//        纯空间每帧 reset 档作硬判据。
//   B  = 容差档：近似函数被可微/解析实现替换后的前向数值；预算必须显式声明（清单里为
//        null/missing 时比较器 FAIL，不给默认宽容差）。
// 阶段 3 只允许**显式记录理由**后把某条 A1 降档到 B（清单 `downgradedFrom` /
// `downgradeReason`，比较器校验理由非空）。
#pragma once

#include <concepts>
#include <cstdint>
#include <string_view>

namespace fsroracle {

enum class Tier { A0, A1, B };

inline const char* tierName(Tier t)
{
    switch (t) {
    case Tier::A0: return "A0";
    case Tier::A1: return "A1";
    case Tier::B: return "B";
    }
    return "?";
}

/// 事件视图（policy 只读它；字段是 vendor P15 事件的最小语义投影，不含任何比较逻辑）。
struct OracleEvent {
    int kind = 0;
    int passOrdinal = 0;
    int actionClass = 0;
    int resourceId = 0;
    const char* label = "";
    const char* resourceName = "";
    float clearValue[4] = {0, 0, 0, 0};
    uint32_t dims[3] = {0, 0, 0};
    int bindingSrvId = 0;
    int bindingUavId = -1;
};

/// 离散资源判据（A0 档的「精确量」面）：LUT / 默认常量 / 1×1 原子 / frame info。
inline bool isDiscreteResource(std::string_view name)
{
    return name.find("LanczosLut") != std::string_view::npos
        || name.find("DefaultReactivity") != std::string_view::npos
        || name.find("DefaultExposure") != std::string_view::npos
        || name.find("SpdAtomicCounter") != std::string_view::npos
        || name.find("FrameInfo") != std::string_view::npos
        || name.find("SpdMips") != std::string_view::npos;
}

/// clear/discard/reset 那几档是精确常量路径（值跨实现逐位相等），与浮点 pass 输出分开。
inline bool isDiscreteStage(std::string_view pass, std::string_view criterion)
{
    if (criterion == "clear-value" || criterion == "clear-state" || criterion == "descriptor"
        || criterion == "dispatch" || criterion == "binding")
        return true;
    return pass.find("clear") != std::string_view::npos
        || pass.find("reset") != std::string_view::npos
        || pass.find("discard") != std::string_view::npos;
}

/// 概念 `UpscaleOracle`：tier + 事件操作（onPassBegin/onResource/onPassEnd/onClear/onDiscard/
/// onFrameConstants）+ 档位查询 + 采集范围。
template <class O>
concept UpscaleOracle = requires(const O o, const OracleEvent& ev, const char* pass,
                             const char* resource, const char* criterion) {
    { O::tier() } -> std::convertible_to<Tier>;
    { o.onPassBegin(ev) };
    { o.onResource(ev) };
    { o.onPassEnd(ev) };
    { o.onClear(ev) };
    { o.onDiscard(ev) };
    { o.onFrameConstants(ev) };
    { o.tierOf(pass, resource, criterion) } -> std::convertible_to<Tier>;
    { o.capturesRaw(pass, resource) } -> std::convertible_to<bool>;
    { o.requiresBudget() } -> std::convertible_to<bool>;
};

/// 三个档位 policy 的共同骨架（事件钩子本身不产判据；记录与落盘住 collector 一份）。
struct PolicyBase {
    void onPassBegin(const OracleEvent&) const {}
    void onResource(const OracleEvent&) const {}
    void onPassEnd(const OracleEvent&) const {}
    void onClear(const OracleEvent&) const {}
    void onDiscard(const OracleEvent&) const {}
    void onFrameConstants(const OracleEvent&) const {}
};

/// A0：结构 / 离散逐位。只采离散资源与 clear 状态（其余浮点面不采 raw，交给 A1）。
struct ExactStructuralOracle : PolicyBase {
    static constexpr Tier tier() { return Tier::A0; }
    Tier tierOf(const char*, const char*, const char*) const { return Tier::A0; }
    bool capturesRaw(const char* pass, const char* resource) const
    {
        if (isDiscreteStage(pass, "clear-state")) return true;
        return isDiscreteResource(resource);
    }
    bool requiresBudget() const { return false; }
};

/// A1：同表达式浮点逐位。离散面仍按 A0 标，浮点输出按 A1 标；全采。
struct ExactFloatOracle : PolicyBase {
    static constexpr Tier tier() { return Tier::A1; }
    Tier tierOf(const char* pass, const char* resource, const char* criterion) const
    {
        if (isDiscreteStage(pass, criterion) || isDiscreteResource(resource)) return Tier::A0;
        return Tier::A1;
    }
    bool capturesRaw(const char*, const char*) const { return true; }
    bool requiresBudget() const { return false; }
};

/// B：容差档。离散面仍 A0，其余浮点面 B；预算由阶段 3 填清单（本 policy 不填 ⟹
/// 比较器必须 FAIL「未声明预算」，不许静默用默认容差）。
struct TolerantOracle : PolicyBase {
    static constexpr Tier tier() { return Tier::B; }
    Tier tierOf(const char* pass, const char* resource, const char* criterion) const
    {
        if (isDiscreteStage(pass, criterion) || isDiscreteResource(resource)) return Tier::A0;
        return Tier::B;
    }
    bool capturesRaw(const char*, const char*) const { return true; }
    bool requiresBudget() const { return true; }
};

/// 无 policy：**故意不满足 `UpscaleOracle`**（没有 tier()/事件操作）⟹
/// `if constexpr (UpscaleOracle<NoOracle>)` 为假，实例化后不引用任何 vendor sink 符号。
struct NoOracle {};

static_assert(UpscaleOracle<ExactStructuralOracle>, "A0 policy 必须满足 UpscaleOracle");
static_assert(UpscaleOracle<ExactFloatOracle>, "A1 policy 必须满足 UpscaleOracle");
static_assert(UpscaleOracle<TolerantOracle>, "B policy 必须满足 UpscaleOracle");
static_assert(!UpscaleOracle<NoOracle>, "NoOracle 必须不满足 UpscaleOracle（零钩子）");

}  // namespace fsroracle
