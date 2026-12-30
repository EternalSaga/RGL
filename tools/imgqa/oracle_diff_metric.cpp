// oracle_diff_metric.cpp —— `imgqa fsr-oracle` 的**纯判据层**（不碰磁盘/引擎/OpenCV）。
//
// 档位分派与预算纪律（口径 → oracle_diff.h 头注与 docs/FSR纳入自身_plan.md §4.2）：
//   A0/A1 = raw 逐字节相等（A1 在 nonBitExact 时降级为 INFO，不判 FAIL）；
//   B     = maxAbs / maxUlp / diffPixelRatio 三项必须显式预算（+ 可选 energyRatio /
//           centroidPx）。预算缺失 = FAIL（绝不静默给默认宽容差）。
// A0 结构面（resources/actions/passes/pingPong/constantsBits/inputs）由
// `oracleStructuralDiff` 逐节比对；有差即 FAIL。
#include "oracle_diff.h"

#include "half_bits.h"  // halfBitsToFloat（全仓唯一 half 解码）

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <string>

namespace Knodax::imgqa {
namespace {

uint32_t scalarBytesOf(const std::string& tag)
{
    if (tag == "r8_unorm" || tag == "r8_uint" || tag == "rgba8_unorm"
        || tag == "rgba8_srgb")
        return 1;
    if (tag == "r16_sfloat" || tag == "r16_snorm") return 2;
    if (tag == "rg16_sfloat" || tag == "r32_sfloat" || tag == "r32_uint"
        || tag == "rg32_sfloat")
        return 4;
    if (tag == "rgba16_sfloat" || tag == "rgba32_sfloat") return 8;  // handled per scalar below
    return 0;
}

/// 标量字节数（多通道格式按单 scalar 通道算；rgba32_sfloat = 4 字节/通道）。
uint32_t channelBytesOf(const std::string& tag)
{
    if (tag == "r8_unorm" || tag == "r8_uint" || tag == "rgba8_unorm"
        || tag == "rgba8_srgb")
        return 1;
    if (tag == "r16_sfloat" || tag == "r16_snorm" || tag == "rg16_sfloat"
        || tag == "rgba16_sfloat")
        return 2;
    if (tag == "r32_sfloat" || tag == "r32_uint" || tag == "rg32_sfloat"
        || tag == "rgba32_sfloat")
        return 4;
    return 0;
}

uint32_t channelsOf(const std::string& tag)
{
    if (tag == "rgba8_unorm" || tag == "rgba8_srgb" || tag == "rgba16_sfloat"
        || tag == "rgba32_sfloat")
        return 4;
    if (tag == "rg16_sfloat" || tag == "rg32_sfloat") return 2;
    return 1;
}

bool isFloatTag(const std::string& tag)
{
    return tag == "r16_sfloat" || tag == "r16_snorm" || tag == "rg16_sfloat"
        || tag == "rgba16_sfloat" || tag == "r32_sfloat" || tag == "rg32_sfloat"
        || tag == "rgba32_sfloat" || tag == "rgba8_srgb";
}

uint64_t readLE(const uint8_t* p, uint32_t n)
{
    uint64_t v = 0;
    for (uint32_t i = 0; i < n; ++i) v |= uint64_t(p[i]) << (8 * i);
    return v;
}

double decodeScalar(const uint8_t* p, uint32_t chBytes, const std::string& tag)
{
    if (chBytes == 2) {
        const uint16_t bits = uint16_t(readLE(p, 2));
        if (tag == "r16_sfloat" || tag == "rg16_sfloat" || tag == "rgba16_sfloat")
            return double(halfBitsToFloat(bits));
        // r16_snorm
        return double(int16_t(bits)) / 32767.0;
    }
    if (chBytes == 4) {
        const uint32_t bits = uint32_t(readLE(p, 4));
        if (tag == "r32_sfloat" || tag == "rg32_sfloat" || tag == "rgba32_sfloat") {
            float f = 0.0f;
            std::memcpy(&f, &bits, sizeof f);
            return double(f);
        }
        return double(bits);  // r32_uint
    }
    const uint8_t b = p[0];
    return double(b) / 255.0;
}

bool scalarFinite(const uint8_t* p, uint32_t chBytes, const std::string& tag)
{
    if (!isFloatTag(tag)) return true;
    if (chBytes == 2) return std::isfinite(decodeScalar(p, 2, tag));
    if (chBytes == 4) return std::isfinite(decodeScalar(p, 4, tag));
    return true;
}

uint64_t scalarSignBit(const uint8_t* p, uint32_t chBytes, const std::string& tag)
{
    if (!isFloatTag(tag)) return 0;
    if (chBytes == 2) return (readLE(p, 2) >> 15) & 1u;
    if (chBytes == 4) return (readLE(p, 4) >> 31) & 1u;
    return 0;
}

/// 同符号有限浮点标量的位模式整数差（ULP）；非浮点格式恒 0（不适用）。
uint64_t scalarUlpDiff(const uint8_t* pa, const uint8_t* pb, uint32_t chBytes,
    const std::string& tag)
{
    if (!isFloatTag(tag)) return 0;
    const uint64_t a = readLE(pa, chBytes);
    const uint64_t b = readLE(pb, chBytes);
    return a >= b ? a - b : b - a;
}

double scalarAbsDiff(const uint8_t* pa, const uint8_t* pb, uint32_t chBytes,
    const std::string& tag)
{
    if (!isFloatTag(tag)) return 0.0;
    return std::abs(decodeScalar(pa, chBytes, tag) - decodeScalar(pb, chBytes, tag));
}

void accountScalar(const uint8_t* pa, const uint8_t* pb, uint32_t chBytes,
    const std::string& tag, OracleMetrics& m)
{
    const bool fa = scalarFinite(pa, chBytes, tag);
    const bool fb = scalarFinite(pb, chBytes, tag);
    if (!fa || !fb) {
        if (std::memcmp(pa, pb, chBytes) != 0) ++m.nonFiniteMismatch;
        return;
    }
    m.maxAbs = std::max(m.maxAbs, scalarAbsDiff(pa, pb, chBytes, tag));
    if (scalarSignBit(pa, chBytes, tag) != scalarSignBit(pb, chBytes, tag)) {
        ++m.signMismatch;
        return;
    }
    m.maxUlp = std::max(m.maxUlp, scalarUlpDiff(pa, pb, chBytes, tag));
}

std::string tierMismatch(const std::string& refTier, const std::string& candTier)
{
    return "tier 不一致（ref=" + refTier + " cand=" + candTier
        + "；只允许显式记录 downgradedFrom=A1 + 非空 downgradeReason 后 A1→B 降档）";
}

std::string budgetFailText(const std::string& what, double got, double limit)
{
    std::ostringstream os;
    os << what << "=" << got << " > budget=" << limit;
    return os.str();
}

/// B 档单条预算越界检查；空串 = 全部在预算内。
std::string firstBudgetViolation(const OracleMetrics& m, const OracleLayer& b)
{
    if (m.maxAbs > b.budgetMaxAbs)
        return budgetFailText("maxAbs", m.maxAbs, b.budgetMaxAbs);
    if (double(m.maxUlp) > b.budgetMaxUlp)
        return budgetFailText("maxUlp", double(m.maxUlp), b.budgetMaxUlp);
    if (m.diffPixelRatio > b.budgetDiffPixelRatio)
        return budgetFailText("diffPixelRatio", m.diffPixelRatio, b.budgetDiffPixelRatio);
    if (b.hasBudgetEnergyRatio && std::abs(m.energyRatio - 1.0) > b.budgetEnergyRatio)
        return budgetFailText("|energyRatio-1|", std::abs(m.energyRatio - 1.0),
            b.budgetEnergyRatio);
    if (b.hasBudgetCentroidPx && m.centroidPx > b.budgetCentroidPx)
        return budgetFailText("centroidPx", m.centroidPx, b.budgetCentroidPx);
    return {};
}

/// B 档预算裁决；预算来源 = cand 优先，其次 ref；两者皆无/非法 = FAIL。
OracleVerdict judgeBudgeted(const OracleFacts& ref, const OracleLayer& ra,
    const OracleLayer& ca, const OracleMetrics& m)
{
    (void)ref;
    OracleVerdict v;
    v.metrics = m;
    v.tierUsed = "B";
    const OracleLayer* budget = ca.hasBudget ? &ca : (ra.hasBudget ? &ra : nullptr);
    if (budget == nullptr) {
        v.pass = false;
        v.why = !ca.budgetError.empty() ? ca.budgetError
            : (!ra.budgetError.empty() ? ra.budgetError : "未声明预算（B 档 budget 缺失）");
        return v;
    }
    const std::string why = firstBudgetViolation(m, *budget);
    v.pass = why.empty();
    v.why = v.pass ? "within budget" : why;
    return v;
}

std::string exactFailText(const OracleMetrics& m)
{
    std::ostringstream os;
    os << "逐位不等: cells=" << m.cellsDiff << " ulp=" << m.maxUlp << " abs=" << m.maxAbs
       << " sign=" << m.signMismatch << " nonFinite=" << m.nonFiniteMismatch;
    return os.str();
}

}  // namespace

uint32_t oracleScalarBytes(const std::string& tag) { return scalarBytesOf(tag); }

bool oracleIsFloatFormat(const std::string& tag) { return isFloatTag(tag); }

/// 单像素：字节差计数 + 逐标量指标 + 该像素的 |v| 权重（浮点面能量/质心用）。
bool accountPixel(const OracleLayer& a, const OracleLayer& b, size_t pxIndex,
    uint32_t chBytes, uint32_t channels, OracleMetrics& m, double& wpA, double& wpB)
{
    const bool isFloat = isFloatTag(a.format);
    bool pixelDiff = false;
    wpA = 0.0;
    wpB = 0.0;
    size_t off = pxIndex * channels * chBytes;
    for (uint32_t c = 0; c < channels; ++c) {
        const uint8_t* pa = a.payload.data() + off;
        const uint8_t* pb = b.payload.data() + off;
        if (std::memcmp(pa, pb, chBytes) != 0) pixelDiff = true;
        accountScalar(pa, pb, chBytes, a.format, m);
        if (isFloat) {
            wpA += std::abs(decodeScalar(pa, chBytes, a.format));
            wpB += std::abs(decodeScalar(pb, chBytes, b.format));
        }
        off += chBytes;
    }
    return pixelDiff;
}

/// 浮点面（能量比 + 质心位移）的累积量。
struct EnergyAccum {
    double sumA = 0.0, sumB = 0.0;
    double cxA = 0.0, cyA = 0.0, cxB = 0.0, cyB = 0.0;
};

void finishEnergy(const OracleLayer& a, const EnergyAccum& e, OracleMetrics& m)
{
    if (!isFloatTag(a.format)) return;
    m.energyRatio = e.sumA > 1e-30 ? (e.sumB / e.sumA)
        : (e.sumB > 1e-30 ? std::numeric_limits<double>::infinity() : 1.0);
    if (e.sumA > 1e-30 && e.sumB > 1e-30) {
        const double dx = e.cxB / e.sumB - e.cxA / e.sumA;
        const double dy = e.cyB / e.sumB - e.cyA / e.sumA;
        m.centroidPx = std::sqrt(dx * dx + dy * dy);
    }
}

OracleMetrics oracleCompareLayers(const OracleLayer& a, const OracleLayer& b)
{
    if (a.width != b.width || a.height != b.height || a.format != b.format)
        throw std::runtime_error("oracle 比较前置失败：尺寸/格式不一致");
    const uint32_t chBytes = channelBytesOf(a.format);
    const uint32_t channels = channelsOf(a.format);
    if (chBytes == 0)
        throw std::runtime_error("oracle 比较：未知格式 tag '" + a.format + "'");
    const size_t px = size_t(a.width) * a.height;
    const size_t need = px * channels * chBytes;
    if (a.payload.size() != need || b.payload.size() != need)
        throw std::runtime_error("oracle 比较：payload 长度 != width*height*channels*chbytes");
    OracleMetrics m;
    EnergyAccum e;
    const bool isFloat = isFloatTag(a.format);
    for (uint32_t y = 0; y < a.height; ++y) {
        for (uint32_t x = 0; x < a.width; ++x) {
            double wpA = 0.0, wpB = 0.0;
            const size_t idx = size_t(y) * a.width + x;
            if (accountPixel(a, b, idx, chBytes, channels, m, wpA, wpB)) ++m.cellsDiff;
            if (isFloat) {
                e.sumA += wpA; e.sumB += wpB;
                e.cxA += double(x) * wpA; e.cyA += double(y) * wpA;
                e.cxB += double(x) * wpB; e.cyB += double(y) * wpB;
            }
        }
    }
    m.diffPixelRatio = px ? double(m.cellsDiff) / double(px) : 0.0;
    finishEnergy(a, e, m);
    return m;
}

const OracleLayer* findLayerByName(const std::vector<OracleLayer>& layers, const std::string& name)
{
    for (const auto& l : layers)
        if (l.name == name) return &l;
    return nullptr;
}

std::string layerGeometryError(const OracleLayer& ra, const OracleLayer& ca)
{
    if (ca.width != ra.width || ca.height != ra.height)
        return ra.name + " 尺寸不一致：" + std::to_string(ra.width) + "x"
            + std::to_string(ra.height) + " vs " + std::to_string(ca.width) + "x"
            + std::to_string(ca.height);
    if (ca.format != ra.format)
        return ra.name + " format 不一致：'" + ra.format + "' vs '" + ca.format + "'";
    if (ca.bytesPerPixel != ra.bytesPerPixel)
        return ra.name + " bytesPerPixel 不一致";
    return {};
}

std::string precheckScalarFacts(const OracleFacts& ref, const OracleFacts& cand,
    bool structureOnly)
{
    if (ref.schema != cand.schema)
        return "schema 不一致：ref='" + ref.schema + "' cand='" + cand.schema + "'";
    if (ref.schema != "fsr-oracle-v1")
        return "未知 schema '" + ref.schema + "'（只认 fsr-oracle-v1）";
    if (ref.scenario != cand.scenario)
        return "scenario 不一致：ref='" + ref.scenario + "' cand='" + cand.scenario + "'";
    if (ref.nonBitExact != cand.nonBitExact)
        return "nonBitExact 不一致（逐位档与时域 smoke 档不能互判）";
    // A0 结构面跨设备/跨排列成立（oracle_diff.h 头注）；structure-only 跳过这两条，
    // 默认判据（A1/B）的设备/排列一致性仍逐字不变。
    if (!structureOnly) {
        if (ref.deviceName != cand.deviceName)
            return "device 不一致：ref='" + ref.deviceName + "' cand='" + cand.deviceName
                + "'（A1 只在同设备可判）";
        if (ref.permutationJson != cand.permutationJson)
            return "permutation 不一致（A1 只在同 permutation 可判）：ref=" + ref.permutationJson
                + " cand=" + cand.permutationJson;
    }
    return {};
}

std::string oraclePreconditionError(const OracleFacts& ref, const OracleFacts& cand,
    bool structureOnly)
{
    const std::string scalar = precheckScalarFacts(ref, cand, structureOnly);
    if (!scalar.empty()) return scalar;
    if (ref.layers.empty())
        return "manifest attachments 为空——没有可判的 raw";
    for (const auto& ra : ref.layers) {
        const OracleLayer* ca = findLayerByName(cand.layers, ra.name);
        if (!ca)
            return "cand 缺附件 '" + ra.name + "'（跑的不是同一 dump 配置）";
        const std::string geom = layerGeometryError(ra, *ca);
        if (!geom.empty()) return geom;
    }
    for (const auto& ca : cand.layers)
        if (!findLayerByName(ref.layers, ca.name))
            return "ref 缺附件 '" + ca.name + "'（cand 多出来的不能静默忽略）";
    return {};
}

std::string oneWaySectionDiff(const OracleFacts& from, const OracleFacts& to)
{
    for (const auto& [key, val] : from.structuralSections) {
        bool found = false;
        for (const auto& [ck, cv] : to.structuralSections) {
            if (ck != key) continue;
            found = true;
            if (cv != val) return "A0 结构面不等：节 '" + key + "'";
            break;
        }
        if (!found) return "缺 A0 结构节 '" + key + "'";
    }
    return {};
}

std::string oracleStructuralDiff(const OracleFacts& ref, const OracleFacts& cand)
{
    const std::string fwd = oneWaySectionDiff(ref, cand);
    if (!fwd.empty()) return fwd;
    return oneWaySectionDiff(cand, ref);
}

OracleVerdict oracleJudge(const OracleFacts& ref, const OracleLayer& ra,
    const OracleFacts& cand, const OracleLayer& ca)
{
    OracleVerdict v;
    (void)cand;
    v.metrics = oracleCompareLayers(ra, ca);
    if (ca.tier == "UNVERIFIED") {
        // 未实现 pass 的诚实占位：显式 SKIP，不参与 A0/A1/B 判据（绝不当作 PASS）。
        v.skipped = true;
        v.informational = true;
        v.tierUsed = "UNVERIFIED";
        v.pass = false;
        v.why = "cand 标 UNVERIFIED（未实现 pass，不计入 PASS 判据）";
        return v;
    }
    std::string tier = ra.tier;
    if (ra.tier != ca.tier) {
        const bool explicitDowngrade = ra.tier == "A1" && ca.tier == "B"
            && ca.downgradedFrom == "A1" && !ca.downgradeReason.empty();
        if (!explicitDowngrade) {
            v.tierUsed = ra.tier + "->" + ca.tier;
            v.pass = false;
            v.why = tierMismatch(ra.tier, ca.tier);
            return v;
        }
        tier = "B";
        v.why = "显式降档 A1→B：" + ca.downgradeReason;
    }
    v.tierUsed = tier;
    if (tier == "B")
        return judgeBudgeted(ref, ra, ca, v.metrics);
    if (tier != "A0" && tier != "A1") {
        v.pass = false;
        v.why = "未知档位 tag '" + tier + "'";
        return v;
    }
    const bool exact = ra.payload == ca.payload;
    v.pass = exact;
    v.informational = ref.nonBitExact;
    if (!exact) {
        v.why = exactFailText(v.metrics);
        if (v.informational) {
            v.pass = true;
            v.why = "nonBitExact（时域 smoke）：仅报告 " + v.why;
        }
    } else {
        v.why = "逐位相等";
    }
    return v;
}

std::string oracleRowText(const OracleLayer& refLayer, const OracleVerdict& v)
{
    std::ostringstream os;
    if (v.skipped) {
        os << "SKIP [" << v.tierUsed << "] " << refLayer.name << " " << refLayer.format
           << " " << refLayer.width << "x" << refLayer.height << " — " << v.why;
        return os.str();
    }
    os << (v.informational ? "INFO" : (v.pass ? "PASS" : "FAIL")) << " [" << v.tierUsed
       << "] " << refLayer.name << " " << refLayer.format << " " << refLayer.width << "x"
       << refLayer.height << " cells=" << v.metrics.cellsDiff << " ratio="
       << v.metrics.diffPixelRatio << " ulp=" << v.metrics.maxUlp << " abs="
       << v.metrics.maxAbs;
    if (oracleIsFloatFormat(refLayer.format))
        os << " energy=" << v.metrics.energyRatio << " centroid=" << v.metrics.centroidPx;
    os << " — " << v.why;
    return os.str();
}

}  // namespace Knodax::imgqa
