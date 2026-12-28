// selftest_rawdiff.cpp —— `rawdiff`（债-199）纯判据层的自检段。
//
// ## 缝与纪律（照 selftest_readback.cpp 的先例）
// 全部合成字节直打 `rawdiff_metric.cpp`，**不启引擎、不读盘**（临时目录都不碰）。容器由
// `raw_image::encodeRawImage` 合成并经 `parseRawImageHeader` 回读——合成器与解析器是同一份契约，
// 不会有"测试自己造了个解析器"的第二份真相。
//
// ## 每条测试的变异红线（实测红过才配进断言数）
//   · `testRawdiffDeterministic` / `testRawdiffOneUlp`：把 rawdiffJudge 的 deterministic 跨臂
//     "必须逐位相同"那行改成恒真（或删掉）→ 用例 2（1 ULP）当场红。读数 → 本轮报告 §变异。
//   · `testRawdiffFramePrecondition`：删掉 rawdiffPreconditionError 里的 checkFrames 调用 →
//     "四份 frame 差 1 必须抛"当场红。
//   · `testRawdiffCodec`：把共用解码器 `half_bits.cpp` 的次正规分支改成 0 → 最小次正规锚红
//     （0.5/1.0/最大有限不动，正好证明那一条是独立的一档，不是被别的锚捎带）。⚠ 同一处变异也会
//     连带红 `checkHalfDecode`（`selftest_region_geom.cpp`，含与 OpenCV 的全 65536 对拍）——
//     合并成一份实现后这是**预期**，不是本用例失去独立性。
//   · 地板与缺附件两条用例的变异形态同族（把 max 改成 min / 把缺附件文案里的目录点名删掉），
//     由同一夹具覆盖，不逐条单买变异（先例 = selftest.h 头注的机制说明）。
#include "selftest.h"
#include "half_bits.h"  // halfBitsToFloat（用例 6 现在测的是这台量具与共用的解码器）
#include "rawdiff.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

import raw_image;  // encodeRawImage / parseRawImageHeader / kRawImageHeaderBytes（合成容器）

namespace Knodax::imgqa {
namespace {

constexpr uint16_t kHalfHalf = 0x3800;  // 0.5（bit pattern，期望值写死不抄实现）
constexpr uint16_t kHalfOne = 0x3C00;   // 1.0
constexpr uint16_t kHalfMinSub = 0x0001;  // 最小次正规 = 2^-24
constexpr uint16_t kHalfMaxFinite = 0x7BFF;  // 65504

/// 合成一枚 rgba16_sfloat 层：两个 texel，ch0 给指定 half 位模式，其余通道恒 0。
RawDiffLayer mkLayer(const std::string& name, uint16_t ch0a, uint16_t ch0b)
{
    const uint32_t width = 2;
    const uint32_t height = 1;
    std::vector<uint8_t> payload(width * height * 8, 0);
    payload[0] = static_cast<uint8_t>(ch0a & 0xff);
    payload[1] = static_cast<uint8_t>(ch0a >> 8);
    payload[8] = static_cast<uint8_t>(ch0b & 0xff);
    payload[9] = static_cast<uint8_t>(ch0b >> 8);
    const auto bytes = Knodax::encodeRawImage(width, height, "rgba16_sfloat", payload);
    const auto header = Knodax::parseRawImageHeader(bytes);
    if (!header)
        throw std::runtime_error("selftest rawdiff: 合成容器 parse 失败（合成器与解析器不是同一份契约）");
    RawDiffLayer layer;
    layer.name = name;
    layer.width = header->width;
    layer.height = header->height;
    layer.bytesPerPixel = header->bytesPerPixel;
    layer.formatTag = header->formatTag;
    layer.payload.assign(bytes.begin() + Knodax::kRawImageHeaderBytes, bytes.end());
    return layer;
}

RawDiffAttachmentMeta mkMeta(const std::string& name = "rtgi_diffuse")
{
    return RawDiffAttachmentMeta{name, "raw_" + name + ".bin", "rgba16_sfloat", 2, 1, 8};
}

/// 四份同构事实；frameA 给臂 A（a1/a2），frameB 给臂 B（b1/b2）。
std::array<RawDiffManifestFacts, 4> mkFacts(uint32_t frameA, uint32_t frameB)
{
    std::array<RawDiffManifestFacts, 4> runs;
    for (size_t i = 0; i < runs.size(); ++i) {
        runs[i].frame = i < 2 ? frameA : frameB;
        runs[i].attachments.push_back(mkMeta());
    }
    return runs;
}

/// 前置"必须抛"的断言形态：纯函数返回空串即视为没有拦住（= 变异后该红）。
void chkPrecondition(Checker& c, const char* name, const std::string& err,
    const std::string& needle)
{
    c.chk(name, !err.empty() && err.find(needle) != std::string::npos, err);
}

}  // namespace

/// 用例 1（阳性锚点）+ 行文本：四份逐位相同 → deterministic 真被识别并 PASS。
void testRawdiffDeterministic(Checker& c)
{
    const auto a1 = mkLayer("a1", kHalfHalf, kHalfHalf);
    const auto a2 = mkLayer("a2", kHalfHalf, kHalfHalf);
    const auto b1 = mkLayer("b1", kHalfHalf, kHalfHalf);
    const auto b2 = mkLayer("b2", kHalfHalf, kHalfHalf);
    const RawDiffVerdict v = rawdiffJudge(rawdiffCompare(a1, a2), rawdiffCompare(b1, b2),
        rawdiffCompare(a1, b1));
    c.chk("rawdiff 确定性：两臂同构建对逐位相同且跨臂逐位相同 → deterministic",
        v.cls == RawDiffClass::Deterministic);
    c.chk("rawdiff 确定性：判 PASS", v.pass);
    c.chk("rawdiff 确定性：臂 A 逐位相同（cellsDiff==0）", v.armA.cellsDiff == 0);
    c.chk("rawdiff 确定性：跨臂逐位相同（cellsDiff==0）", v.cross.cellsDiff == 0);
    const std::string row = rawdiffRowText("rtgi_diffuse", "rgba16_sfloat", 2, 1, v);
    c.chk("rawdiff 行文本含 deterministic 与 PASS",
        row.find("deterministic") != std::string::npos
            && row.find("PASS") != std::string::npos, row);
}

/// 用例 2（债-199 最小复现）：确定性附件跨臂改 1 个 fp16 最低有效位 → FAIL，maxUlp==1、
/// cellsDiff==1。这是"15 texel × 1 ULP 而 PNG 锚照样命中"的最小可机器化版本。
void testRawdiffOneUlp(Checker& c)
{
    const auto a1 = mkLayer("a1", kHalfHalf, kHalfHalf);
    const auto a2 = mkLayer("a2", kHalfHalf, kHalfHalf);
    const auto b1 = mkLayer("b1", kHalfHalf + 1, kHalfHalf);  // 只动 1 个 ULP
    const auto b2 = mkLayer("b2", kHalfHalf + 1, kHalfHalf);  // 臂 B 自身仍逐位相同
    const RawDiffVerdict v = rawdiffJudge(rawdiffCompare(a1, a2), rawdiffCompare(b1, b2),
        rawdiffCompare(a1, b1));
    c.chk("rawdiff 1 ULP：仍是 deterministic（两臂各自稳定）",
        v.cls == RawDiffClass::Deterministic);
    c.chk("rawdiff 1 ULP：跨臂判 FAIL", !v.pass, v.why);
    c.chk("rawdiff 1 ULP：cellsDiff == 1", v.cross.cellsDiff == 1,
        std::to_string(v.cross.cellsDiff));
    c.chk("rawdiff 1 ULP：maxUlp == 1", v.cross.maxUlp == 1,
        std::to_string(v.cross.maxUlp));
    // 0.5 的 1 ULP = 2^-11 = 0.00048828125（期望写死，不抄解码器）。
    c.chk("rawdiff 1 ULP：maxAbs == 2^-11",
        std::abs(v.cross.maxAbs - 0.00048828125) < 1e-12,
        std::to_string(v.cross.maxAbs));
}

/// 用例 3：jittery 地板放行（跨臂差异 ≤ 地板）与越界（多 1 格）两侧。
void testRawdiffJitterFloor(Checker& c)
{
    // 放行：a1 抖 texel0、b2 抖 texel0，两臂地板都是 1 格；跨臂 a1↔b1 也是 1 格。
    {
        const auto a1 = mkLayer("a1", kHalfHalf + 1, kHalfHalf);
        const auto a2 = mkLayer("a2", kHalfHalf, kHalfHalf);
        const auto b1 = mkLayer("b1", kHalfHalf, kHalfHalf);
        const auto b2 = mkLayer("b2", kHalfHalf, kHalfHalf + 1);
        const RawDiffVerdict v = rawdiffJudge(rawdiffCompare(a1, a2), rawdiffCompare(b1, b2),
            rawdiffCompare(a1, b1));
        c.chk("rawdiff 抖动地板：两臂同构建对不逐位相同 → jittery",
            v.cls == RawDiffClass::Jittery);
        c.chk("rawdiff 抖动地板：跨臂 1 格 == 地板 1 格 → PASS", v.pass, v.why);
        c.chk("rawdiff 抖动地板：地板取两臂最大 = 1 格", v.floor.cellsDiff == 1,
            std::to_string(v.floor.cellsDiff));
    }
    // 越界：a1 抖 texel0、b1 抖 texel1，跨臂两格而两臂地板各 1 格 → FAIL。
    {
        const auto a1 = mkLayer("a1", kHalfHalf + 1, kHalfHalf);
        const auto a2 = mkLayer("a2", kHalfHalf, kHalfHalf);
        const auto b1 = mkLayer("b1", kHalfHalf, kHalfHalf + 1);
        const auto b2 = mkLayer("b2", kHalfHalf, kHalfHalf);
        const RawDiffVerdict v = rawdiffJudge(rawdiffCompare(a1, a2), rawdiffCompare(b1, b2),
            rawdiffCompare(a1, b1));
        c.chk("rawdiff 抖动地板：仍是 jittery（分类只看两臂同构建对）",
            v.cls == RawDiffClass::Jittery);
        c.chk("rawdiff 抖动地板：跨臂 2 格 > 地板 1 格 → FAIL", !v.pass, v.why);
        c.chk("rawdiff 抖动地板：跨臂 cellsDiff == 2", v.cross.cellsDiff == 2,
            std::to_string(v.cross.cellsDiff));
    }
    // 地板不能"按第一臂截断"：只有臂 B 抖时地板仍须取到那一格。rawdiffJudge 里的
    // "jittery 但地板三 0 = 自相矛盾则抛"是一条防御守卫（按构造不可达：两臂都逐位相同
    // 一定分类成 deterministic），这里钉的是它旁边那条真正可达的地板口径。
    {
        const auto a1 = mkLayer("a1", kHalfHalf, kHalfHalf);
        const auto a2 = mkLayer("a2", kHalfHalf, kHalfHalf);
        const auto b1 = mkLayer("b1", kHalfHalf, kHalfHalf);
        const auto b2 = mkLayer("b2", kHalfHalf + 1, kHalfHalf);
        const RawDiffVerdict v = rawdiffJudge(rawdiffCompare(a1, a2), rawdiffCompare(b1, b2),
            rawdiffCompare(a1, b1));
        c.chk("rawdiff 抖动地板：仅一臂抖时地板仍取非零（不是按第一臂截断）",
            v.floor.cellsDiff == 1 && v.cls == RawDiffClass::Jittery,
            std::to_string(v.floor.cellsDiff));
    }
}

/// 用例 4（负向）：四份 frame 差 1 → 前置抛（不同落帧会被读成"逐位相同"）。
void testRawdiffFramePrecondition(Checker& c)
{
    const auto runs = mkFacts(256, 257);
    const std::string err = rawdiffPreconditionError(runs, {});
    chkPrecondition(c, "rawdiff 前置：四份 frame 差 1 必须抛并点名落帧不等", err, "frame");
    const auto same = mkFacts(256, 256);
    c.chk("rawdiff 前置：四份 frame 相等放行（反向用例，不是恒抛）",
        rawdiffPreconditionError(same, {}).empty(),
        rawdiffPreconditionError(same, {}));
}

/// 用例 5：格式/尺寸不一致 → 抛；缺附件 → 抛并点名目录与附件。
void testRawdiffMismatchAndMissing(Checker& c)
{
    {
        auto runs = mkFacts(256, 256);
        runs[3].attachments[0].format = "rgba32_sfloat";  // 第四份才不一致
        chkPrecondition(c, "rawdiff 前置：format 第四份不一致也必须抛",
            rawdiffPreconditionError(runs, {}), "format");
    }
    {
        auto runs = mkFacts(256, 256);
        runs[3].attachments[0].width = 4;  // 第四份尺寸不同
        chkPrecondition(c, "rawdiff 前置：尺寸第四份不一致也必须抛（不按第一份截断）",
            rawdiffPreconditionError(runs, {}), "尺寸");
    }
    {
        const auto runs = mkFacts(256, 256);
        const std::string err = rawdiffPreconditionError(runs, {"rtgi_diffuse", "rtgi_missing"});
        chkPrecondition(c, "rawdiff 前置：缺附件必须抛并点名附件与目录",
            err, "rtgi_missing");
        c.chk("rawdiff 前置：缺附件文案点名首个缺它的目录 --a1",
            err.find("--a1") != std::string::npos, err);
    }
    {
        const auto runs = mkFacts(256, 256);
        chkPrecondition(c, "rawdiff 前置：--attachments 重复点名必须抛",
            rawdiffPreconditionError(runs, {"rtgi_diffuse", "rtgi_diffuse"}), "重复");
    }
}

/// 用例 6（解码器阳性锚）：已知 half 位模式解码值期望写死，不抄实现；含次正规与最大有限。
/// ⚠ 现在测的是**共用解码器** `half_bits.{h,cpp}`（rawdiff 那台量具吃的就是它），不是第二实现；
///   `half_bits` 另有全 65536 位模式与 OpenCV `convertFp16` 的逐位对拍（`checkHalfDecode`，
///   见 `selftest_region_geom.cpp`）。这五枚 half 闭式锚留在本用例的理由不变：rawdiff 的
///   `maxAbs` 直接吃这个解码器，期望值写死才钉得住（用例名保留 `rawdiff ...` 是为台账可查）。
///   本用例共 7 枚断言：5 枚 half + 1 枚 float 解码 + 1 枚格式 bpp 表，**一条没删**（断言总数
///   由 `tools/checks/rules_text.py` 按静态调用点三口径对账，删一条就红）。
void testRawdiffCodec(Checker& c)
{
    c.chk("rawdiff half 解码 0x3800 == 0.5", halfBitsToFloat(kHalfHalf) == 0.5f);
    c.chk("rawdiff half 解码 0x3C00 == 1.0", halfBitsToFloat(kHalfOne) == 1.0f);
    c.chk("rawdiff half 解码 0xB800 == -0.5",
        halfBitsToFloat(0xB800) == -0.5f);
    c.chk("rawdiff half 解码最小次正规 0x0001 == 2^-24",
        halfBitsToFloat(kHalfMinSub) == 5.9604644775390625e-8f,
        std::to_string(halfBitsToFloat(kHalfMinSub)));
    c.chk("rawdiff half 解码最大有限 0x7BFF == 65504",
        halfBitsToFloat(kHalfMaxFinite) == 65504.0f);
    c.chk("rawdiff float 解码 0x3F800000 == 1.0",
        rawdiffFloatBitsToFloat(0x3F800000) == 1.0f);
    c.chk("rawdiff 格式 bpp 表：rgba16_sfloat=8 / rgba32_sfloat=16 / r8_unorm=1",
        rawdiffScalarBytes("rgba16_sfloat") == 2
            && rawdiffScalarBytes("rgba32_sfloat") == 4
            && rawdiffScalarBytes("r8_unorm") == 1
            && rawdiffIsFloatFormat("rgba16_sfloat")
            && !rawdiffIsFloatFormat("rg16_snorm"));
}

/// 用例 7（主 agent 复核补的洞）：两个特殊档必须真参与判决，不能只计数。三条各有独立
/// 变异红线；最后一条手搓 metrics 钉住 deterministic 分支里显式写出的那两档（防止将来
/// 有人放宽 cellsDiff 时把特殊档顺手丢掉）。
void testRawdiffSpecialBuckets(Checker& c)
{
    // ① 抖动附件 + 跨臂 +0 → −0：地板 1 格，但 signMismatch 从 0 跳到 1。
    //    旧实现三指标全在地板内（cells 1≤1、ulp 0≤1、abs 0≤2^-24）会 PASS；新实现必须 FAIL。
    {
        const auto a1 = mkLayer("a1", 0x0000, 0x0000);  // +0
        const auto a2 = mkLayer("a2", 0x0001, 0x0000);  // 最小次正规（臂 A 抖 1 格）
        const auto b1 = mkLayer("b1", 0x8000, 0x0000);  // −0
        const auto b2 = mkLayer("b2", 0x8000, 0x0000);  // 臂 B 自身逐位相同
        const RawDiffVerdict v = rawdiffJudge(rawdiffCompare(a1, a2), rawdiffCompare(b1, b2),
            rawdiffCompare(a1, b1));
        c.chk("rawdiff 特殊档：+0→−0 时仍是 jittery（分类只看两臂同构建对）",
            v.cls == RawDiffClass::Jittery);
        c.chk("rawdiff 特殊档：跨臂 +0→−0 必须 FAIL（sign 1 > 地板 0）", !v.pass, v.why);
        c.chk("rawdiff 特殊档：cross.signMismatch == 1", v.cross.signMismatch == 1,
            std::to_string(v.cross.signMismatch));
        c.chk("rawdiff 特殊档：地板 signMismatch == 0（两臂都没翻符号）",
            v.floor.signMismatch == 0, std::to_string(v.floor.signMismatch));
        c.chk("rawdiff 特殊档：+0→−0 的 FAIL 文案点名 signMismatch",
            v.why.find("signMismatch") != std::string::npos, v.why);
    }

    // ② 抖动附件 + 跨臂引入 NaN：地板 1 格，nonFiniteMismatch 从 0 跳到 1。
    //    accountScalar 一遇非有限就 return，maxUlp/maxAbs 都不记 —— 旧实现必然 PASS。
    {
        const auto a1 = mkLayer("a1", 0x0000, 0x0000);
        const auto a2 = mkLayer("a2", 0x0001, 0x0000);  // 臂 A 抖 1 格
        const auto b1 = mkLayer("b1", 0x7E00, 0x0000);  // quiet NaN
        const auto b2 = mkLayer("b2", 0x7E00, 0x0000);
        const RawDiffVerdict v = rawdiffJudge(rawdiffCompare(a1, a2), rawdiffCompare(b1, b2),
            rawdiffCompare(a1, b1));
        c.chk("rawdiff 特殊档：跨臂引入 NaN 时仍是 jittery",
            v.cls == RawDiffClass::Jittery);
        c.chk("rawdiff 特殊档：跨臂引入 NaN 必须 FAIL（nonFinite 1 > 地板 0）", !v.pass, v.why);
        c.chk("rawdiff 特殊档：cross.nonFiniteMismatch == 1", v.cross.nonFiniteMismatch == 1,
            std::to_string(v.cross.nonFiniteMismatch));
        c.chk("rawdiff 特殊档：地板 nonFiniteMismatch == 0（两臂各自同构建对里是同一位模式）",
            v.floor.nonFiniteMismatch == 0, std::to_string(v.floor.nonFiniteMismatch));
        c.chk("rawdiff 特殊档：NaN 的 FAIL 文案点名 nonFiniteMismatch",
            v.why.find("nonFiniteMismatch") != std::string::npos, v.why);
    }

    // ③ 两臂各自同构建对都含同一位模式的 NaN：不存在分歧，两档都必须为 0，判决不受影响。
    //    旧实现无条件 ++nonFiniteMismatch 会把这枚"相同的 NaN"误记成 mismatch。
    {
        const auto a1 = mkLayer("a1", 0x7E00, 0x0000);
        const auto a2 = mkLayer("a2", 0x7E00, 0x0000);
        const auto b1 = mkLayer("b1", 0x7E00, 0x0000);
        const auto b2 = mkLayer("b2", 0x7E00, 0x0000);
        const RawDiffVerdict v = rawdiffJudge(rawdiffCompare(a1, a2), rawdiffCompare(b1, b2),
            rawdiffCompare(a1, b1));
        c.chk("rawdiff 特殊档：同一位模式 NaN 不算 mismatch（armA.nonFiniteMismatch==0）",
            v.armA.nonFiniteMismatch == 0, std::to_string(v.armA.nonFiniteMismatch));
        c.chk("rawdiff 特殊档：同一位模式 NaN 不影响分类 → deterministic",
            v.cls == RawDiffClass::Deterministic);
        c.chk("rawdiff 特殊档：同一位模式 NaN 不误判 FAIL", v.pass, v.why);
        c.chk("rawdiff 特殊档：cross.nonFiniteMismatch == 0", v.cross.nonFiniteMismatch == 0,
            std::to_string(v.cross.nonFiniteMismatch));
    }

    // ④ deterministic 分支里两档是**显式**条款，不靠 cellsDiff 兜底。这里手搓一份
    //    cellsDiff==0 但 signMismatch==1 的 cross（compare 产不出此形态：符号翻了必伴随字节差），
    //    专门钉住那条将来可能被删的显式 &&。
    {
        RawDiffMetrics special;
        special.signMismatch = 1;
        const RawDiffVerdict v = rawdiffJudge(RawDiffMetrics{}, RawDiffMetrics{}, special);
        c.chk("rawdiff 特殊档：deterministic 分支显式挡 signMismatch（不靠 cellsDiff）",
            !v.pass, v.why);
    }
}

}  // namespace Knodax::imgqa
