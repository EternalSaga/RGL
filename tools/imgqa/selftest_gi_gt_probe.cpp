// selftest_gi_gt_probe.cpp —— `gi-gt` bistro **同探针臂**（2a：bistro 的纯 SH9 截断）的自检
// （无引擎、无磁盘）。
//
// ## 每条钉的是「同探针臂读的是我说的那个量」
//  ① 文件头：正确 32 B 头能解析；坏 magic / version / 截断 payload / 文件总长不符 /
//     normalCount ≠ 共享法向集条数 / floatsPerPair ≠ 6 / payloadBytes 与 probeCount×normalCount
//     不符 / 计数为 0 → 抛；负值 / NaN → `giGtProbePayloadSane` false。
//  ② 两路统计闭式（与 bistro 三路同一个 `GiGtPair*`）：direct = 1.1×SH9 ⟹ 恰 1/11（分母 =
//     direct，方向钉死）；SH9 = 1.1×direct ⟹ 恰 10%；direct = SH9 ⟹ 恰 0。
//  ③ 常数天空：cell = 只 l0 非零（c0 = 2L√π）⟹ E_SH9 = πL（与 n 无关，夹具自证）；direct 同值
//     ⟹ 两路 ≈ 0（"E_SH9 ≈ E_direct ≈ πL"）。
//  ④ 半球阶跃天空（强部分遮挡的形态）：direct = 真余弦积分、cell = 同一张求积格的 SH9 投影
//     ⟹ 截断**非零**（阳性锚：臂不是把 SH9 求值换个名字再算一遍）。
//  ⑤ 挂号：两条新判据进注册表；`gi-gt` 仍无 flag。
//
// 🔴 名字是 `check...` 不是 `test...`：挂在既有 `testGiGtDirectRangeGate` 体内跑（同
// `checkGiGtBistro*` 先例），不占 `cmdSelftest` 的路由位。
#include "selftest.h"

#include "cli.h"
#include "gi_gt.h"
#include "gi_gt_probe_direct.h"
#include "rtgi_grid.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <numbers>
#include <string>
#include <vector>

namespace RGL::imgqa {
namespace {

constexpr double kProbeTestPi = std::numbers::pi_v<double>;

void pushU32P(std::vector<uint8_t>& out, uint32_t v)
{
    const uint8_t* p = reinterpret_cast<const uint8_t*>(&v);
    out.insert(out.end(), p, p + sizeof v);
}

void pushU64P(std::vector<uint8_t>& out, uint64_t v)
{
    const uint8_t* p = reinterpret_cast<const uint8_t*>(&v);
    out.insert(out.end(), p, p + sizeof v);
}

void pushF32P(std::vector<uint8_t>& out, float v)
{
    const uint8_t* p = reinterpret_cast<const uint8_t*>(&v);
    out.insert(out.end(), p, p + sizeof v);
}

/// 合成一份同探针 direct 文件（覆盖头字段的变异参数：0 = 用合法值）。
std::vector<uint8_t> makeProbeFile(uint32_t probeCount, uint32_t normalCount,
    const std::vector<float>& payload, uint32_t magicOverride = 0, uint32_t versionOverride = 0,
    uint32_t floatsOverride = 0, uint64_t payloadBytesOverride = 0)
{
    std::vector<uint8_t> out;
    if (magicOverride == 0) {
        out.insert(out.end(), kGiGtProbeFileMagic.begin(), kGiGtProbeFileMagic.end());
    } else {
        for (int i = 0; i < 8; ++i)
            out.push_back(static_cast<uint8_t>(magicOverride >> ((7 - i) * 8)));
    }
    pushU32P(out, versionOverride == 0 ? kGiGtProbeFileVersion : versionOverride);
    pushU32P(out, probeCount);
    pushU32P(out, normalCount);
    pushU32P(out, floatsOverride == 0 ? kGiGtProbeFloatsPerPair : floatsOverride);
    pushU64P(out, payloadBytesOverride == 0
        ? static_cast<uint64_t>(payload.size()) * sizeof(float) : payloadBytesOverride);
    for (float v : payload)
        pushF32P(out, v);
    return out;
}

/// 2×2×2 网格（AABB [0,1]³）+ 与 rtgi_bake 落盘同式的 probes 字节（格点守卫的合法输入）。
ProbeGrid probeTestGrid()
{
    ProbeGrid grid;
    for (int a = 0; a < 3; ++a) {
        grid.aabbMin[a] = 0.0;
        grid.aabbMax[a] = 1.0;
        grid.res[a] = 2;
    }
    return grid;
}

/// 一枚探针一轴的格点值（公式与 rtgi_bake 落盘同式：含两端点；本夹具 res=2 ⟹ i/(res−1)=i）。
double probeTestLatticeCoord(const ProbeGrid& grid, uint32_t ix, uint32_t iy, uint32_t iz, int a)
{
    const uint32_t idx = a == 0 ? ix : (a == 1 ? iy : iz);
    const double lo = grid.aabbMin[a];
    const double hi = grid.aabbMax[a];
    const double res = static_cast<double>(grid.res[a]);
    return lo + (hi - lo) * static_cast<double>(idx) / (res - 1.0);
}

std::vector<uint8_t> probeTestBytes(const ProbeGrid& grid)
{
    std::vector<uint8_t> bytes;
    for (uint32_t iz = 0; iz < grid.res[2]; ++iz)
        for (uint32_t iy = 0; iy < grid.res[1]; ++iy)
            for (uint32_t ix = 0; ix < grid.res[0]; ++ix)
                for (int a = 0; a < 3; ++a)
                    pushF32P(bytes, static_cast<float>(
                        probeTestLatticeCoord(grid, ix, iy, iz, a)));
    return bytes;
}

/// 常数天空 cell（只 l0 非零）：radiance L ⟹ c0 = 2L√π，`rtgiIrradianceAt` 给 πL（夹具自证）。
void constantSkyCell(std::vector<float>& cells, size_t probe, double l)
{
    float* cell = cells.data() + probe * kGiGtCellFloats;
    for (int i = 0; i < 27; ++i)
        cell[i] = 0.0f;
    const double c0 = 2.0 * l * std::sqrt(kProbeTestPi);
    for (int ch = 0; ch < 3; ++ch)
        cell[ch] = static_cast<float>(c0);
}

/// 经纬求积格（与烘焙/仪器的采样方式无关的独立格；本测试里两侧共用**同一张**，
/// 于是「SH9 投影的余弦卷积」与「真函数的余弦积分」之差 = 纯 SH9 截断，格误差相消）。
struct StepSkyRuler {
    static constexpr int nLat = 128;
    static constexpr int nLon = 256;
    static double dOmega() { return 2.0 * kProbeTestPi / static_cast<double>(nLat) * kProbeTestPi
        / static_cast<double>(nLon); }
    /// θ ∈ (0,π]（lat 行中心），φ ∈ [0,2π)。返回单位方向。
    static void dirAt(int lat, int lon, double d[3])
    {
        const double theta = (static_cast<double>(lat) + 0.5) * kProbeTestPi / nLat;
        const double phi = static_cast<double>(lon) * 2.0 * kProbeTestPi / nLon;
        d[0] = std::sin(theta) * std::cos(phi);
        d[1] = std::sin(theta) * std::sin(phi);
        d[2] = std::cos(theta);
    }
};

/// 半球阶跃天空（d_z>0 处 radiance = L）的 SH9 投影系数（同一张求积格）。
void stepSkyCell(std::vector<float>& cells, size_t probe, double l)
{
    float* cell = cells.data() + probe * kGiGtCellFloats;
    const double dw = StepSkyRuler::dOmega();
    for (int k = 0; k < 27; ++k)
        cell[k] = 0.0f;
    double d[3];
    for (int lat = 0; lat < StepSkyRuler::nLat; ++lat)
        for (int lon = 0; lon < StepSkyRuler::nLon; ++lon) {
            StepSkyRuler::dirAt(lat, lon, d);
            if (d[2] <= 0.0)
                continue;  // 阶跃：下半球 radiance = 0
            for (int m = 0; m < 9; ++m) {
                const double y = rtgiSh9Basis(m, d) * l * dw;
                for (int ch = 0; ch < 3; ++ch)
                    cell[static_cast<size_t>(m) * 3u + static_cast<size_t>(ch)] +=
                        static_cast<float>(y);
            }
        }
}

/// 半球阶跃天空的真余弦积分 E(n)（同一张求积格；direct 侧的"真值"）。
void stepSkyIrradiance(const double n[3], double l, double out[3])
{
    const double dw = StepSkyRuler::dOmega();
    double acc = 0.0;
    double d[3];
    for (int lat = 0; lat < StepSkyRuler::nLat; ++lat)
        for (int lon = 0; lon < StepSkyRuler::nLon; ++lon) {
            StepSkyRuler::dirAt(lat, lon, d);
            if (d[2] <= 0.0)
                continue;
            const double cosT = n[0] * d[0] + n[1] * d[1] + n[2] * d[2];
            acc += cosT > 0.0 ? cosT * l * dw : 0.0;
        }
    for (int ch = 0; ch < 3; ++ch)
        out[ch] = acc;
}

/// 合成一份「direct 与两份 SH9 cell 按谓词配对」的完整输入集（8 探针 × 10 法向）。
/// `scale` = direct 相对 SH9 的倍数（1.0 = 同位置零差；1.1 = 变异方向钉死用）。
struct ProbeFixture {
    ProbeGrid grid;
    std::vector<uint8_t> probesBytes;
    std::vector<float> totalCells;  ///< 8×27
    std::vector<float> skyCells;    ///< 8×27
    std::vector<uint8_t> fileBytes;
};

ProbeFixture makeConstantFixture(double scale, bool stepSky = false)
{
    ProbeFixture f;
    f.grid = probeTestGrid();
    f.probesBytes = probeTestBytes(f.grid);
    const uint32_t probes = 8;
    const auto normals = rtgiL1Normals();
    f.totalCells.assign(static_cast<size_t>(probes) * kGiGtCellFloats, 0.0f);
    f.skyCells = f.totalCells;
    std::vector<float> values;
    for (uint32_t p = 0; p < probes; ++p) {
        const double l = 1.0 + 0.5 * static_cast<double>(p);  // 空间变化（J2 的两侧都靠它）
        if (stepSky) {
            stepSkyCell(f.totalCells, p, l);
            stepSkyCell(f.skyCells, p, l);
        } else {
            constantSkyCell(f.totalCells, p, l);
            constantSkyCell(f.skyCells, p, l);
        }
        for (size_t j = 0; j < normals.size(); ++j) {
            double eTotal[3];
            rtgiIrradianceAt(f.totalCells.data() + static_cast<size_t>(p) * kGiGtCellFloats,
                normals[j].data(), eTotal);
            if (stepSky)
                stepSkyIrradiance(normals[j].data(), l, eTotal);
            // 天空子场 = 总场（本夹具没有命中面），direct 按 scale 缩放。
            const double eSky[3] = {eTotal[0], eTotal[1], eTotal[2]};
            for (int ch = 0; ch < 3; ++ch)
                values.push_back(static_cast<float>(eSky[ch] * scale));
            for (int ch = 0; ch < 3; ++ch)
                values.push_back(0.0f);  // E_bounce = 0（总 E = E_sky）
        }
    }
    f.fileBytes = makeProbeFile(probes, static_cast<uint32_t>(normals.size()), values);
    return f;
}

std::vector<uint8_t> toBytes(const std::vector<float>& cells)
{
    std::vector<uint8_t> bytes(cells.size() * sizeof(float));
    std::memcpy(bytes.data(), cells.data(), bytes.size());
    return bytes;
}

}  // namespace

void checkGiGtProbeFile(Checker& c)
{
    const std::vector<float> payload(2u * 10u * kGiGtProbeFloatsPerPair, 1.5f);
    const std::vector<uint8_t> good = makeProbeFile(2, 10, payload);
    const GiGtProbeFile parsed = parseGiGtProbeFile(good);
    c.chk("gi-gt[probe] 头解析：正确 32 B 头 → probeCount/normalCount/floatsPerPair/payload 全对",
        parsed.probeCount == 2u && parsed.normalCount == 10u
            && parsed.floatsPerPair == kGiGtProbeFloatsPerPair && parsed.payloadBytes == 480u
            && parsed.values.size() == 120u && parsed.values[0] == 1.5f);
    c.chk("gi-gt[probe] 头解析：坏 magic → 抛", throwsStd([&] {
        (void)parseGiGtProbeFile(makeProbeFile(2, 10, payload, 0xDEADBEEF));
    }));
    c.chk("gi-gt[probe] 头解析：version ≠ 1 → 抛", throwsStd([&] {
        (void)parseGiGtProbeFile(makeProbeFile(2, 10, payload, 0, 2u));
    }));
    c.chk("gi-gt[probe] 头解析：截断 payload → 抛", throwsStd([&] {
        auto bad = good;
        bad.resize(bad.size() - 4);
        (void)parseGiGtProbeFile(bad);
    }));
    c.chk("gi-gt[probe] 头解析：normalCount ≠ 共享法向集（10）→ 抛", throwsStd([&] {
        (void)parseGiGtProbeFile(makeProbeFile(2, 8, std::vector<float>(2u * 8u * 6u, 1.0f)));
    }));
    c.chk("gi-gt[probe] 头解析：floatsPerPair ≠ 6 → 抛", throwsStd([&] {
        (void)parseGiGtProbeFile(makeProbeFile(2, 10, payload, 0, 0, 3u));
    }));
    c.chk("gi-gt[probe] 头解析：payloadBytes 与 probeCount×normalCount×24 不符 → 抛",
        throwsStd([&] {
            (void)parseGiGtProbeFile(makeProbeFile(2, 10, payload, 0, 0, 0, 484u));
        }));
    c.chk("gi-gt[probe] 头解析：probeCount = 0 → 抛", throwsStd([&] {
        (void)parseGiGtProbeFile(makeProbeFile(0, 10, {}));
    }));
    c.chk("gi-gt[probe] 头解析：文件不足 32 B → 抛",
        throwsStd([&] { (void)parseGiGtProbeFile(std::vector<uint8_t>(31, 0)); }));

    std::string why;
    c.chk("gi-gt[probe] payload 守卫：有限非负 → true", giGtProbePayloadSane(parsed, why));
    {
        std::vector<float> bad = payload;
        bad[4] = -1.0f;
        const GiGtProbeFile f = parseGiGtProbeFile(makeProbeFile(2, 10, bad));
        c.chk("gi-gt[probe] payload 守卫：负值 → false 且点名对/分量",
            !giGtProbePayloadSane(f, why) && why.find("为负") != std::string::npos);
    }
    {
        std::vector<float> bad = payload;
        bad[7] = std::nanf("");
        const GiGtProbeFile f = parseGiGtProbeFile(makeProbeFile(2, 10, bad));
        c.chk("gi-gt[probe] payload 守卫：NaN → false 且点名非有限",
            !giGtProbePayloadSane(f, why) && why.find("非有限") != std::string::npos);
    }
}

void checkGiGtProbeArmStats(Checker& c)
{
    // ── ② 闭式：direct = SH9 ⟹ 两路 ≈ 0；direct = 1.1×SH9 ⟹ 恰 1/11（分母 = direct）；
    //    SH9 = 1.1×direct（direct = SH9/1.1）⟹ 恰 10%。三路统计与 bistro 段同一个 GiGtPair*。
    //    容差 1e-6：payload 走 float32（写侧收窄一次、读侧回展一次），1/11 与 10% 相差 0.009
    //    ≫ 容差 ⟹ 方向钉死不受影响（bistro 段喂 double 才有 1e-12 的口径，这里不装得比它更准）。──
    const double tol = 1e-6;
    {
        const ProbeFixture f = makeConstantFixture(1.0);
        const GiGtProbeArm arm = giGtRunProbeArm(parseGiGtProbeFile(f.fileBytes),
            toBytes(f.totalCells), toBytes(f.skyCells), f.probesBytes, f.grid);
        c.chk("gi-gt[probe] 闭式：direct = SH9（同位置）⟹ per-probe-total/sky ≈ 0（float 往返内）",
            arm.total.relRms < tol && arm.total.globalRms < tol && arm.sky.relRms < tol,
            std::to_string(arm.total.relRms));
        c.chk("gi-gt[probe] 常数天空夹具：80 对全可比 + J1/J2 绿（E_SH9 ≈ E_direct ≈ πL 的载体）",
            arm.pairs == 80u && arm.comparable == 80u && arm.j1Ok && arm.j2Ok);
        // 常数天空的**绝对**钉（不只是"两侧相消"）：cell = 只 l0 非零 ⟹ E_SH9 = πL 与 n 无关；
        // direct 侧同值。卷积因子错一个 π/3/4，这里先红，轮不到"两路都 0"来掩盖。
        const GiGtProbeFile file = parseGiGtProbeFile(f.fileBytes);
        double worstPi = 0.0;
        for (const auto& n : rtgiL1Normals()) {
            double e[3];
            rtgiIrradianceAt(f.totalCells.data(), n.data(), e);
            worstPi = std::max(worstPi, std::abs(e[0] - kProbeTestPi));
        }
        c.chk("gi-gt[probe] 常数天空：E_SH9 ≈ πL（L=1，10 法向逐条）", worstPi < 1e-4,
            std::to_string(worstPi));
        c.chk("gi-gt[probe] 常数天空：E_direct ≈ πL（payload 第 0 对的 E_sky.r）",
            std::abs(static_cast<double>(file.values[0]) - kProbeTestPi) < 1e-4,
            std::to_string(file.values[0]));
    }
    {
        const ProbeFixture f = makeConstantFixture(1.1);
        const GiGtProbeArm arm = giGtRunProbeArm(parseGiGtProbeFile(f.fileBytes),
            toBytes(f.totalCells), toBytes(f.skyCells), f.probesBytes, f.grid);
        const double oneEleventh = 1.0 / 11.0;
        c.chk("gi-gt[probe] 闭式：direct = 1.1×SH9 ⟹ per-probe-total relRms 恰 1/11"
              "（分母 = direct，方向钉死）",
            std::abs(arm.total.relRms - oneEleventh) < tol
                && std::abs(arm.total.globalRms - oneEleventh) < tol,
            std::to_string(arm.total.relRms));
        c.chk("gi-gt[probe] 闭式：同变异下 per-probe-sky 也恰 1/11（天空子场同口径）",
            std::abs(arm.sky.relRms - oneEleventh) < tol, std::to_string(arm.sky.relRms));
    }
    {
        const ProbeFixture f = makeConstantFixture(1.0 / 1.1);
        const GiGtProbeArm arm = giGtRunProbeArm(parseGiGtProbeFile(f.fileBytes),
            toBytes(f.totalCells), toBytes(f.skyCells), f.probesBytes, f.grid);
        c.chk("gi-gt[probe] 闭式：SH9 = 1.1×direct ⟹ per-probe-total 恰 10%",
            std::abs(arm.total.relRms - 0.1) < tol && std::abs(arm.sky.relRms - 0.1) < tol,
            std::to_string(arm.total.relRms));
    }
    // ── ④ 阳性锚：半球阶跃天空（强部分遮挡）——direct = 真余弦积分、cell = 同格 SH9 投影
    //    ⟹ 截断非零。常数场上 SH9 无截断，所以这条**必须**用非平稳场，否则臂退化成摆设。──
    {
        const ProbeFixture f = makeConstantFixture(1.0, /*stepSky = */ true);
        const GiGtProbeArm arm = giGtRunProbeArm(parseGiGtProbeFile(f.fileBytes),
            toBytes(f.totalCells), toBytes(f.skyCells), f.probesBytes, f.grid);
        c.chk("gi-gt[probe] 阳性锚：半球阶跃天空（强部分遮挡）⟹ per-probe-total 截断非零",
            arm.total.relRms > 1e-3, std::to_string(arm.total.relRms));
        c.chk("gi-gt[probe] 阳性锚：同夹具 per-probe-sky 也非零（天空子场同判）",
            arm.sky.relRms > 1e-3, std::to_string(arm.sky.relRms));
    }
    // ── J1 反例：文件 probeCount 与网格不符 ⟹ 抛（拒出分布读数，不是"少算点"）。──
    {
        const ProbeFixture f = makeConstantFixture(1.0);
        const std::vector<uint8_t> lying = makeProbeFile(3, 10,
            std::vector<float>(3u * 10u * kGiGtProbeFloatsPerPair, 1.0f));
        c.chk("gi-gt[probe] J1：文件 probeCount ≠ 配置 res 乘积 → 抛", throwsStd([&] {
            (void)giGtRunProbeArm(parseGiGtProbeFile(lying), toBytes(f.totalCells),
                toBytes(f.skyCells), f.probesBytes, f.grid);
        }));
    }
    // ── J2 反例：两侧同乘 1e-3（形状不变、亮度地板下）→ direct/GT 的 p95−p5 掉到 0.1 以下。──
    {
        ProbeFixture f = makeConstantFixture(1.0);
        // 把 cell 与 payload 全缩到 1e-3 量级：p95−p5 ≈ 3.5π×1e-3 < 0.1（可比仍 100%）。
        for (float& v : f.totalCells)
            v *= 1e-3f;
        for (float& v : f.skyCells)
            v *= 1e-3f;
        GiGtProbeFile file = parseGiGtProbeFile(f.fileBytes);
        for (float& v : file.values)
            v *= 1e-3f;
        const GiGtProbeArm arm = giGtRunProbeArm(file, toBytes(f.totalCells),
            toBytes(f.skyCells), f.probesBytes, f.grid);
        std::string why;
        c.chk("gi-gt[probe] J2 反例：两侧亮度分布塌到地板下 → probeBothAlive false 且点名 direct",
            !probeBothAlive(arm, why) && why.find("direct") != std::string::npos, why);
    }
    // ── ⑤ 挂号 ──
    for (const char* name : {"gi-gt-probe-inputs", "gi-gt-probe-both-alive"}) {
        bool found = false;
        for (const auto& j : registeredJudgments())
            found = found || std::string(j.name) == name;
        c.chk("gi-gt[probe] 判据已挂号进注册表", found, name);
    }
    const SubcommandSpec* spec = findSubcommand("gi-gt");
    c.chk("gi-gt[probe] 子命令仍无 flag（配置/输出/阈值都是量具的组成部分）",
        spec != nullptr && spec->flags.empty());
}

}  // namespace RGL::imgqa
