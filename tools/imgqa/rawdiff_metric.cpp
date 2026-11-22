// rawdiff_metric.cpp —— `imgqa rawdiff` 的**纯判据层**（容器字节 → 差 / ULP / 线性差 → 分类裁决）。
//
// ## 为什么与仪器层分 TU（照 readback_metric.cpp 的先例）
// 这一层**不碰引擎、不碰磁盘、不碰 OpenCV**：输入 = 已解析的 raw 容器与四份 manifest 事实，输出 =
// 布尔/统计读数与归因文案。`imgqa selftest` 用 encodeRawImage 合成容器直接打它（六个场景全覆盖，
// 不启引擎、不碰 /tmp）。仪器层（rawdiff.cpp）只做读盘 / 前置装配 / 出表 / JSON / 退码。
//
// ## 三个读数的口径（各自独立，缺一个就漏掉债-199 的某一面）
//   · `cellsDiff` = 逐 texel，任一字节不同即算 1 格（与 PNG 的 8-bit 粒度无关，半分辨率面照判）。
//   · `maxUlp`   = 逐标量**原始位模式**的整数差最大值。同符号有限值直接按无符号位模式相减 ⟹
//     1 个 fp16 ULP 恰读出 1（债-199 那个 15 texel×1 ULP 的最小复现）。符号不同（+0 vs −0）与
//     NaN/Inf 参与**不进**这一档，而是各进一个单独计数并点名——把它们折进 ULP 会读出一个位数
//     极大的"ULP"，把"符号翻了"这件完全不同的事伪装成"差了很多档"。
//   · `maxAbs`   = 浮点格式**本地解码**成线性值后 |a−b| 的最大值；rg16_snorm / rgba8_* 是整数
//     量化域，没有线性语义，留 0 并在输出打印 n/a（不硬解码出假数）。
//
// ## 分类为什么必须自校准（不是固定名单里的零容差）
// 同构建同落帧的 raw 面自己会抖（P4c/P5a 实测 0–187 格、≤3e-4），所以「逐位相同才算绿」会把
// 正常抖动判红；而固定容差名单又会把新出现的附件放过去。两臂各自的同构建两跑既是**分类器**
// （逐位相同 → deterministic，否则 jittery）又是**地板**（jittery 时五项逐项取两臂最大）。
// 地板五项全 0 却分类成 jittery = 自相矛盾，抛（不许静默把 0 当地板放行一切）。
// 🔴 特殊档 signMismatch / nonFiniteMismatch 与三个常规读数同权：+0→−0 的 maxAbs 恰为 0、
//   NaN 参与时 maxUlp/maxAbs 都不记，只靠格数地板会把这两类真分歧放过去。
#include "rawdiff.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <cstdint>
#include <limits>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace RGL::imgqa {

uint32_t rawdiffScalarBytes(const std::string& tag)
{
    if (tag == "r8_unorm" || tag == "rgba8_srgb" || tag == "rgba8_unorm")
        return 1;
    if (tag == "rg16_snorm" || tag == "rg16_sfloat" || tag == "rgba16_sfloat")
        return 2;
    if (tag == "rgba32_sfloat")
        return 4;
    return 0;
}

bool rawdiffIsFloatFormat(const std::string& tag)
{
    return tag == "rg16_sfloat" || tag == "rgba16_sfloat" || tag == "rgba32_sfloat";
}

float rawdiffHalfBitsToFloat(uint16_t bits)
{
    const uint32_t sign = (bits >> 15) & 1u;
    const uint32_t exp = (bits >> 10) & 0x1fu;
    const uint32_t mant = bits & 0x3ffu;
    float mag = 0.0f;
    if (exp == 31) {
        // Inf / NaN：NaN 保持 NaN，Inf 保持 Inf（次正规与这两个分支吞掉就会把"没写"读成 0，
        // 与 raw_view.h 的口径同源，但 Here 是工具侧本地实现，selftest 用写死位模式钉）。
        mag = mant != 0 ? std::numeric_limits<float>::quiet_NaN()
                        : std::numeric_limits<float>::infinity();
    } else if (exp == 0) {
        // 次正规：2^-14 · mant/1024 = mant · 2^-24（最小次正规 = 2^-24）。
        mag = std::ldexp(static_cast<float>(mant), -24);
    } else {
        // 正规：(1 + mant/1024) · 2^(exp-15) = (1024+mant) · 2^(exp-25)。
        mag = std::ldexp(static_cast<float>(1024u + mant), static_cast<int>(exp) - 25);
    }
    return sign ? -mag : mag;
}

float rawdiffFloatBitsToFloat(uint32_t bits)
{
    float out = 0.0f;
    std::memcpy(&out, &bits, sizeof out);
    return out;
}

namespace {

/// 取一个标量在两种格式下的有限性 + 符号位；非浮点格式不走这里。
template <class Bits>
bool scalarFiniteAndSign(Bits ba, Bits bb, uint64_t& sa, uint64_t& sb)
{
    if constexpr (sizeof(Bits) == 2) {
        const float fa = rawdiffHalfBitsToFloat(static_cast<uint16_t>(ba));
        const float fb = rawdiffHalfBitsToFloat(static_cast<uint16_t>(bb));
        if (!std::isfinite(fa) || !std::isfinite(fb))
            return false;
        sa = (ba >> 15) & 1u;
        sb = (bb >> 15) & 1u;
        return true;
    } else {
        const float fa = rawdiffFloatBitsToFloat(static_cast<uint32_t>(ba));
        const float fb = rawdiffFloatBitsToFloat(static_cast<uint32_t>(bb));
        if (!std::isfinite(fa) || !std::isfinite(fb))
            return false;
        sa = (ba >> 31) & 1u;
        sb = (bb >> 31) & 1u;
        return true;
    }
}

/// 浮点格式的线性差（在 double 域相减，先扩宽再减，避免两个大 fp32 相减溢出 float）。
double scalarLinearDiff(uint64_t ba, uint64_t bb, uint32_t scalarBytes)
{
    const double a = scalarBytes == 2
        ? static_cast<double>(rawdiffHalfBitsToFloat(static_cast<uint16_t>(ba)))
        : static_cast<double>(rawdiffFloatBitsToFloat(static_cast<uint32_t>(ba)));
    const double b = scalarBytes == 2
        ? static_cast<double>(rawdiffHalfBitsToFloat(static_cast<uint16_t>(bb)))
        : static_cast<double>(rawdiffFloatBitsToFloat(static_cast<uint32_t>(bb)));
    return std::abs(a - b);
}

std::string dirLabel(size_t i)
{
    return i < kRawDiffDirLabels.size() ? std::string(kRawDiffDirLabels[i])
                                        : std::string("<目录" + std::to_string(i) + ">");
}

const RawDiffAttachmentMeta* findMeta(const RawDiffManifestFacts& run, const std::string& name)
{
    for (const auto& m : run.attachments)
        if (m.name == name)
            return &m;
    return nullptr;
}

std::set<std::string> namesOf(const RawDiffManifestFacts& run, std::string& duplicate)
{
    std::set<std::string> out;
    for (const auto& m : run.attachments)
        if (!out.insert(m.name).second)
            duplicate = dirLabel(0) + " 的 attachments 重复点名 '" + m.name + "'";
    return out;
}

/// ① 同落帧前置（P5b：四份 frame 差 1 会被读成"逐位相同"）。
std::string checkFrames(const std::array<RawDiffManifestFacts, 4>& runs)
{
    for (size_t i = 1; i < runs.size(); ++i)
        if (runs[i].frame != runs[0].frame)
            return "同落帧前置不满足：" + dirLabel(0) + " frame=" + std::to_string(runs[0].frame)
                + " 但 " + dirLabel(i) + " frame=" + std::to_string(runs[i].frame)
                + "（不同落帧的四份 manifest 不能互判，先按绝对帧锚重采）";
    return {};
}

/// ② 四份附件集合相等（缺一枚就把"没采到"读成"逐位相同"了）。
std::string checkSets(const std::array<RawDiffManifestFacts, 4>& runs,
    const std::set<std::string>& base)
{
    if (base.empty())
        return "四份 manifest 的 attachments 都是空集——没有附件可判";
    for (size_t i = 1; i < runs.size(); ++i) {
        std::string dup;
        const auto other = namesOf(runs[i], dup);
        if (!dup.empty())
            return dup;
        if (other != base)
            return "四份 manifest 的附件集合不等：" + dirLabel(0) + " 有 "
                + std::to_string(base.size()) + " 枚，" + dirLabel(i) + " 有 "
                + std::to_string(other.size()) + " 枚（先让四次的采集名单一致）";
    }
    return {};
}

/// ③ selected 在四份里都在，缺 = 点名目录与附件。
std::string checkSelectedPresent(const std::array<RawDiffManifestFacts, 4>& runs,
    const std::vector<std::string>& selected)
{
    for (size_t i = 0; i < runs.size(); ++i)
        for (const auto& name : selected)
            if (findMeta(runs[i], name) == nullptr)
                return "缺附件 '" + name + "'（目录 " + dirLabel(i) + "）——四份都必须有";
    return {};
}

/// ④ 每枚 selected 的几何与格式四份一致（第四份不一致也要抛，不许按第一份截断）。
std::string checkSelectedGeometry(const std::array<RawDiffManifestFacts, 4>& runs,
    const std::vector<std::string>& selected)
{
    for (const auto& name : selected) {
        const auto* m0 = findMeta(runs[0], name);
        for (size_t i = 1; i < runs.size(); ++i) {
            const auto* mi = findMeta(runs[i], name);
            if (mi->width != m0->width || mi->height != m0->height)
                return name + " 尺寸四份不一致：" + dirLabel(0) + "="
                    + std::to_string(m0->width) + "x" + std::to_string(m0->height)
                    + " 但 " + dirLabel(i) + "=" + std::to_string(mi->width) + "x"
                    + std::to_string(mi->height);
            if (mi->format != m0->format)
                return name + " format 四份不一致：" + dirLabel(0) + "='" + m0->format
                    + "' 但 " + dirLabel(i) + "='" + mi->format + "'";
            if (mi->bytesPerPixel != m0->bytesPerPixel)
                return name + " bytesPerPixel 四份不一致：" + dirLabel(0) + "="
                    + std::to_string(m0->bytesPerPixel) + " 但 " + dirLabel(i) + "="
                    + std::to_string(mi->bytesPerPixel);
        }
    }
    return {};
}

std::string metricsText(const RawDiffMetrics& m, bool isFloat)
{
    std::ostringstream os;
    os << "cells=" << m.cellsDiff << " ulp=" << m.maxUlp << " abs=";
    if (isFloat)
        os << m.maxAbs;
    else
        os << "n/a";
    // 两个特殊档全 0 时不打印，保持既有输出不噪音；一旦非零就必须进正文（它们现在参与判决）。
    if (m.signMismatch > 0 || m.nonFiniteMismatch > 0)
        os << " sign=" << m.signMismatch << " nonFinite=" << m.nonFiniteMismatch;
    return os.str();
}

/// jittery 分支的失败文案：**只列真正超了的那几项**（全列会把 `cellsDiff=1>1` 这种假不等式
/// 也打出来，读者反而要逐项找哪条成立），超了哪一项一眼可读，不必去对 JSON。
std::string jitteryExceedText(const RawDiffMetrics& cross, const RawDiffMetrics& floor)
{
    std::ostringstream os;
    os << "跨臂超出地板：";
    bool first = true;
    const auto add = [&](const char* name, const auto a, const auto b) {
        if (a <= b)
            return;
        if (!first)
            os << " ";
        first = false;
        os << name << "=" << a << ">" << b;
    };
    add("cellsDiff", cross.cellsDiff, floor.cellsDiff);
    add("maxUlp", cross.maxUlp, floor.maxUlp);
    add("maxAbs", cross.maxAbs, floor.maxAbs);
    add("signMismatch", cross.signMismatch, floor.signMismatch);
    add("nonFiniteMismatch", cross.nonFiniteMismatch, floor.nonFiniteMismatch);
    return os.str();
}

}  // namespace

/// 一个标量（half/float/整数量化字节）的记账。三个读数各走各的一档：非有限 → 单独计数，
/// 符号不同 → 单独计数，其余才进 maxUlp；浮点额外记线性差。拆出来的缝 = **标量 vs texel vs
/// 整图**三层：原函数把三层控制流叠在一起，认知复杂度 37 > 30 ERROR 线（护栏逼的一刀，
/// 按数据流粒度切，不压行数）。
void accountScalar(uint64_t ba, uint64_t bb, uint32_t scalarBytes, bool isFloat,
    RawDiffMetrics& m)
{
    if (isFloat) {
        uint64_t sa = 0;
        uint64_t sb = 0;
        const bool finite = scalarBytes == 2
            ? scalarFiniteAndSign<uint16_t>(static_cast<uint16_t>(ba),
                static_cast<uint16_t>(bb), sa, sb)
            : scalarFiniteAndSign<uint32_t>(static_cast<uint32_t>(ba),
                static_cast<uint32_t>(bb), sa, sb);
        if (!finite) {
            // 🔴 同一位模式的 NaN/Inf 不是"两边不同"：两侧字节相同就没有分歧可报（原实现无条件 +
            // 1，把"两臂都写同一枚 NaN"误判成 mismatch，地板因此虚高、反而放过真分歧）。
            if (ba != bb)
                ++m.nonFiniteMismatch;
            return;
        }
        m.maxAbs = std::max(m.maxAbs, scalarLinearDiff(ba, bb, scalarBytes));
        if (sa != sb) {
            ++m.signMismatch;
            return;
        }
    }
    m.maxUlp = std::max(m.maxUlp, ba > bb ? ba - bb : bb - ba);
}

/// 一个 texel：先记"任一字节不同即 1 格"，再逐标量走 accountScalar。
void accountTexel(const uint8_t* pa, const uint8_t* pb, uint32_t bpp,
    uint32_t scalarBytes, bool isFloat, RawDiffMetrics& m)
{
    bool cell = false;
    for (uint32_t by = 0; by < bpp; ++by)
        if (pa[by] != pb[by]) {
            cell = true;
            break;
        }
    if (cell)
        ++m.cellsDiff;
    for (uint32_t off = 0; off < bpp; off += scalarBytes) {
        uint64_t ba = 0;
        uint64_t bb = 0;
        for (uint32_t by = 0; by < scalarBytes; ++by) {
            ba |= static_cast<uint64_t>(pa[off + by]) << (8 * by);
            bb |= static_cast<uint64_t>(pb[off + by]) << (8 * by);
        }
        accountScalar(ba, bb, scalarBytes, isFloat, m);
    }
}

RawDiffMetrics rawdiffCompare(const RawDiffLayer& a, const RawDiffLayer& b)
{
    if (a.width != b.width || a.height != b.height || a.bytesPerPixel != b.bytesPerPixel
        || a.formatTag != b.formatTag)
        throw std::runtime_error("rawdiff: 比对两层不同构（" + a.name + " "
            + std::to_string(a.width) + "x" + std::to_string(a.height) + " " + a.formatTag
            + " vs " + b.name + " " + std::to_string(b.width) + "x" + std::to_string(b.height)
            + " " + b.formatTag + "）——前置失效时判据不许在错位字节上出数");
    const uint32_t bpp = a.bytesPerPixel;
    const uint32_t scalarBytes = rawdiffScalarBytes(a.formatTag);
    if (bpp == 0 || scalarBytes == 0 || scalarBytes > bpp || bpp % scalarBytes != 0)
        throw std::runtime_error("rawdiff: 未知容器格式 `" + a.formatTag
            + "`（bpp=" + std::to_string(bpp) + "）——拒绝猜标量宽度");
    const size_t pixels = static_cast<size_t>(a.width) * a.height;
    if (a.payload.size() != pixels * bpp || b.payload.size() != pixels * bpp)
        throw std::runtime_error("rawdiff: payload 长度 ≠ width*height*bpp（" + a.name + "）");

    RawDiffMetrics m;
    const bool isFloat = rawdiffIsFloatFormat(a.formatTag);
    for (size_t p = 0; p < pixels; ++p)
        accountTexel(a.payload.data() + p * bpp, b.payload.data() + p * bpp,
            bpp, scalarBytes, isFloat, m);
    return m;
}

RawDiffVerdict rawdiffJudge(const RawDiffMetrics& armA, const RawDiffMetrics& armB,
    const RawDiffMetrics& cross)
{
    RawDiffVerdict v;
    v.armA = armA;
    v.armB = armB;
    v.cross = cross;
    const bool detA = armA.cellsDiff == 0;
    const bool detB = armB.cellsDiff == 0;
    if (detA && detB) {
        v.cls = RawDiffClass::Deterministic;
        // 🔴 这一行就是变异红线：删掉它 / 改成恒真，债-199 的 1 ULP 最小复现（自检用例 2）必红。
        // 两个特殊档显式写进同一条：将来谁把 cellsDiff 放宽，也不许把"+0→−0 / NaN"顺手放过去
        // （这两类在 maxUlp / maxAbs 上都可能读成 0，只有本条拦得住）。
        v.pass = cross.cellsDiff == 0 && cross.maxUlp == 0 && cross.maxAbs == 0
            && cross.signMismatch == 0 && cross.nonFiniteMismatch == 0;
        v.why = v.pass ? "两臂同构建对逐位相同，跨臂也逐位相同"
            : "跨臂逐位不同：cellsDiff=" + std::to_string(cross.cellsDiff)
            + " maxUlp=" + std::to_string(cross.maxUlp)
            + " maxAbs=" + std::to_string(cross.maxAbs)
            + " signMismatch=" + std::to_string(cross.signMismatch)
            + " nonFiniteMismatch=" + std::to_string(cross.nonFiniteMismatch);
        return v;
    }

    v.cls = RawDiffClass::Jittery;
    // 地板五项全部来自"两臂各自的同构建两跑"，逐指标取 max。特殊档也必须进地板：否则跨臂
    // 引入一个 NaN 只要 cellsDiff 没超过抖动格数就会绿——债-199 的 raw 面带符号、会出 NaN。
    v.floor.cellsDiff = std::max(armA.cellsDiff, armB.cellsDiff);
    v.floor.maxUlp = std::max(armA.maxUlp, armB.maxUlp);
    v.floor.maxAbs = std::max(armA.maxAbs, armB.maxAbs);
    v.floor.signMismatch = std::max(armA.signMismatch, armB.signMismatch);
    v.floor.nonFiniteMismatch = std::max(armA.nonFiniteMismatch, armB.nonFiniteMismatch);
    if (v.floor.cellsDiff == 0 && v.floor.maxUlp == 0 && v.floor.maxAbs == 0
        && v.floor.signMismatch == 0 && v.floor.nonFiniteMismatch == 0)
        throw std::runtime_error("rawdiff: 自相矛盾——分类为 jittery 但两臂同构建对地板五项全为 0"
            "（要么两臂其实逐位相同，要么 compare 算错了）");
    // 🔴 变异红线：删掉后面两项（恢复旧的三指标行为）→ "跨臂 +0→−0" 自检必须红。
    v.pass = cross.cellsDiff <= v.floor.cellsDiff && cross.maxUlp <= v.floor.maxUlp
        && cross.maxAbs <= v.floor.maxAbs && cross.signMismatch <= v.floor.signMismatch
        && cross.nonFiniteMismatch <= v.floor.nonFiniteMismatch;
    v.why = v.pass ? "跨臂差异未超出两臂同构建自校准地板"
        : jitteryExceedText(cross, v.floor);
    return v;
}

std::string rawdiffPreconditionError(const std::array<RawDiffManifestFacts, 4>& runs,
    const std::vector<std::string>& selected)
{
    // 🔴 下面的 checkFrames 调用就是变异红线：删掉它，自检用例 4（四份 frame 差 1）必红。
    if (const std::string e = checkFrames(runs); !e.empty())
        return e;

    std::string dup;
    const std::set<std::string> base = namesOf(runs[0], dup);
    if (!dup.empty())
        return dup;
    if (const std::string e = checkSets(runs, base); !e.empty())
        return e;

    std::vector<std::string> eff = selected;
    if (eff.empty())
        eff.assign(base.begin(), base.end());
    std::set<std::string> seen;
    for (const auto& name : eff)
        if (!seen.insert(name).second)
            return "--attachments 重复点名 '" + name + "'（同一附件判两遍没有意义）";
    if (const std::string e = checkSelectedPresent(runs, eff); !e.empty())
        return e;
    return checkSelectedGeometry(runs, eff);
}

std::string rawdiffRowText(const std::string& name, const std::string& format,
    uint32_t width, uint32_t height, const RawDiffVerdict& v)
{
    const bool isFloat = rawdiffIsFloatFormat(format);
    const char* cls = v.cls == RawDiffClass::Deterministic ? "deterministic" : "jittery";
    std::string s = name + "  " + format + " " + std::to_string(width) + "x"
        + std::to_string(height) + "  " + cls
        + "  A{" + metricsText(v.armA, isFloat) + "} B{" + metricsText(v.armB, isFloat) + "}";
    if (v.cls == RawDiffClass::Jittery)
        s += " floor{" + metricsText(v.floor, isFloat) + "}";
    s += " cross{" + metricsText(v.cross, isFloat) + "}";
    // 特殊档现在由 metricsText 按"非零才打印"的规则统一出；这里不再另加一份中文后缀
    // （两份同一信息 = 输出噪音，而且将来容易一处改一处漏）。
    s += "  " + std::string(v.pass ? "PASS" : "FAIL") + "  " + v.why;
    return s;
}

}  // namespace RGL::imgqa
