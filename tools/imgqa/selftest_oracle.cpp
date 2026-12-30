// selftest_oracle.cpp —— `fsr-oracle` 纯判据层的自检段（A0/A1 逐位、B 预算强制、结构面、降档）。
//
// 全部合成字节直打 `oracle_diff_metric.cpp`，不启引擎、不读盘（临时文件都不碰）。
// 变异红线（实测含义）：
//   · 把 B 档"预算缺失 = FAIL"改成默认宽容差 → `B 缺预算` 断言红；
//   · 把 A1 逐位比较改成只比 cellsDiff==0 却不比 payload → 本条仍会红（字节改 1 格）；
//   · 把显式降档理由守卫删掉 → `无理由降档` 断言红；
//   · 把 A0 结构面逐节比较改成恒真 → `结构面不等` 断言红。
#include "selftest.h"
#include "oracle_diff.h"

#include <string>
#include <vector>

namespace Knodax::imgqa {
namespace {

OracleLayer mkLayer(const std::string& name, const std::string& tier, uint16_t v0)
{
    OracleLayer l;
    l.name = name;
    l.pass = "spatial_static";
    l.resource = "res";
    l.criterion = "content";
    l.format = "rgba16_sfloat";
    l.width = 2;
    l.height = 1;
    l.bytesPerPixel = 8;
    l.tier = tier;
    l.payload.assign(16, 0);
    // 前两个通道各放一个 half 值（0.5 位模式 0x3800；线性差 = 1 ULP）
    l.payload[0] = uint8_t(v0 & 0xff);
    l.payload[1] = uint8_t(v0 >> 8);
    return l;
}

OracleFacts mkFacts(const std::string& device, const std::string& secVal)
{
    OracleFacts f;
    f.schema = "fsr-oracle-v1";
    f.scenario = "spatial_static";
    f.deviceName = device;
    f.permutationJson = "{}";
    f.structuralSections.emplace_back("resources", "[\"a\"]");
    f.structuralSections.emplace_back("section", secVal);
    return f;
}

void setValidBudget(OracleLayer& l, double maxAbs, double maxUlp, double ratio)
{
    l.hasBudget = true;
    l.budgetMaxAbs = maxAbs;
    l.budgetMaxUlp = maxUlp;
    l.budgetDiffPixelRatio = ratio;
}

}  // namespace

void checkOracleAll(Checker& c)
{
    // ── A1 逐位：同一份字节 PASS；改一个字节 FAIL；nonBitExact 时 INFO 放行 ──
    const OracleLayer a = mkLayer("a", "A1", 0x3800);
    const OracleLayer b = mkLayer("b", "A1", 0x3800);
    const OracleLayer bBad = mkLayer("b", "A1", 0x3801);
    const OracleFacts fa = mkFacts("GPU-A", "same");
    OracleFacts faTemporal = fa;
    faTemporal.nonBitExact = true;
    OracleVerdict v = oracleJudge(fa, a, fa, b);
    c.chk("fsr-oracle A1 逐位相等 → PASS", v.pass, v.why);
    v = oracleJudge(fa, a, fa, bBad);
    c.chk("fsr-oracle A1 改 1 ULP → FAIL", !v.pass, v.why);
    c.chk("fsr-oracle A1 改 1 ULP：maxUlp == 1", v.metrics.maxUlp == 1,
        std::to_string(v.metrics.maxUlp));
    c.chk("fsr-oracle A1 改 1 ULP：cellsDiff == 1", v.metrics.cellsDiff == 1,
        std::to_string(v.metrics.cellsDiff));
    v = oracleJudge(faTemporal, a, faTemporal, bBad);
    c.chk("fsr-oracle nonBitExact A1 差异 → INFO 放行（不进 rc）", v.pass && v.informational,
        v.why);

    // ── B 档：缺预算必须 FAIL；预算覆盖 PASS；超预算 FAIL ──
    const OracleLayer refB = mkLayer("a", "B", 0x3800);
    const OracleLayer candB = mkLayer("b", "B", 0x3801);
    v = oracleJudge(fa, refB, fa, candB);
    c.chk("fsr-oracle B 缺预算 → FAIL", !v.pass && v.why.find("未声明预算") != std::string::npos,
        v.why);
    OracleLayer candBudge = candB;
    setValidBudget(candBudge, 0.01, 4, 0.5);
    v = oracleJudge(fa, refB, fa, candBudge);
    c.chk("fsr-oracle B 预算覆盖 → PASS", v.pass, v.why);
    OracleLayer candTight = candBudge;
    candTight.budgetMaxUlp = 0;
    v = oracleJudge(fa, refB, fa, candTight);
    c.chk("fsr-oracle B maxUlp 超预算 → FAIL", !v.pass, v.why);
    OracleLayer candBadBudget = candBudge;
    candBadBudget.hasBudget = false;
    candBadBudget.budgetError = "budget 缺字段/非法 `maxAbs`";
    v = oracleJudge(fa, refB, fa, candBadBudget);
    c.chk("fsr-oracle B 预算非法字段 → FAIL", !v.pass
            && v.why.find("缺字段") != std::string::npos, v.why);

    // ── 显式降档：A1→B 无理由 FAIL；带理由 + 预算 PASS ──
    const OracleLayer refA1 = mkLayer("a", "A1", 0x3800);
    OracleLayer candBdg = mkLayer("b", "B", 0x3801);
    setValidBudget(candBdg, 0.01, 4, 0.5);
    v = oracleJudge(fa, refA1, fa, candBdg);
    c.chk("fsr-oracle A1→B 无降档理由 → FAIL", !v.pass, v.why);
    candBdg.downgradedFrom = "A1";
    candBdg.downgradeReason = "analytic approximation（阶段 3 显式记录）";
    v = oracleJudge(fa, refA1, fa, candBdg);
    c.chk("fsr-oracle A1→B 带理由+预算 → PASS", v.pass, v.why);

    // ── A0 结构面与前置 ──
    OracleFacts s1 = mkFacts("GPU-A", "same");
    OracleFacts s2 = mkFacts("GPU-A", "diff");
    c.chk("fsr-oracle A0 结构面相等 → 无差", oracleStructuralDiff(s1, s1).empty());
    const std::string sd = oracleStructuralDiff(s1, s2);
    c.chk("fsr-oracle A0 结构面不等 → 点名节", !sd.empty() && sd.find("section") != std::string::npos,
        sd);
    OracleLayer sample = mkLayer("a", "A0", 0x3800);
    s1.layers = {sample};
    OracleFacts otherDev = mkFacts("GPU-B", "same");
    otherDev.layers = {sample};
    c.chk("fsr-oracle 前置：设备不一致 → 抛（返回非空）",
        !oraclePreconditionError(s1, otherDev).empty());
    c.chk("fsr-oracle structure-only：A0 结构面跨设备（跳过设备/排列一致性）",
        oraclePreconditionError(s1, otherDev, true).empty());
    OracleFacts temporalOnly = s1;
    temporalOnly.nonBitExact = true;
    c.chk("fsr-oracle structure-only：nonBitExact 不一致仍拒",
        !oraclePreconditionError(s1, temporalOnly, true).empty());

    // ── UNVERIFIED（未实现 pass 的诚实占位）：显式 SKIP，不得被算作 PASS 判据 ──
    const OracleLayer refA1u = mkLayer("a", "A1", 0x3800);
    const OracleLayer candUnv = mkLayer("b", "UNVERIFIED", 0x3800);
    v = oracleJudge(fa, refA1u, fa, candUnv);
    c.chk("fsr-oracle cand UNVERIFIED → SKIP（不参与 PASS 判据）",
        v.skipped && !v.pass && v.tierUsed == "UNVERIFIED", v.why);
    c.chk("fsr-oracle UNVERIFIED 默认口径不因 ref 档位改判（A0 ref 同样 SKIP）",
        oracleJudge(fa, sample, fa, mkLayer("b", "UNVERIFIED", 0x3800)).skipped, "A0 ref");
    const OracleLayer unvDataDiff = mkLayer("b", "UNVERIFIED", 0x3801);
    v = oracleJudge(fa, refA1u, fa, unvDataDiff);
    c.chk("fsr-oracle UNVERIFIED 数据有差也仍是 SKIP、不伪造 PASS",
        v.skipped && !v.pass, v.why);
}

}  // namespace Knodax::imgqa
