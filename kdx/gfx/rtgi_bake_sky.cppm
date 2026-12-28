module;
#include <fmt/format.h>  // 失败消息（第三方头，GMF）
#include <glm/glm.hpp>   // glm::vec3（表结构的纯类型）
export module rtgi_bake:sky;

import rtgi_bake;  // 分区 impl——clang 不给隐式 import 主接口
import kdxstd;
import kdxvk;      // vk::DeviceSize（字节数）
import kdxlogger;  // 天空表汇总行
import env_sh;         // buildIcoSkyTable / icoSkyTableFilled（均匀多面体表）
import image_codec;    // decodeHdr
import rtgi_probe_grid_types_generated;  // RtgiSkyBaseFace / RtgiSkyCell / RtgiProbeGridPlaneTexel

namespace Knodax {

/**
 * 债-172 的天空表建表（**定义**；`SkyTableData` 与 `buildSkyTableData` 的声明在主接口——
 * 跨模块复用 + 断环的理由写在声明处，先例 readFileBytes）。
 *
 * 拆成独立分区的理由 = 失效形态不同：这里坏在"表/解码/覆盖"（纯 CPU，单测够得着），
 * `prepare` 坏在"GPU 资源装配"。混在一起时 `prepare` 已到 205 行 / 复杂度 25（护栏点名）。
 */
void scaleSkyTableRadiance(SkyTableData& table, float envIntensity) {
    for (auto& cell : table.cells) {
        cell.meanR *= envIntensity;
        cell.meanG *= envIntensity;
        cell.meanB *= envIntensity;
    }
    for (auto& u : table.unocc) {
        u.r *= envIntensity;
        u.g *= envIntensity;
        u.b *= envIntensity;
    }
}

/** 契约见主接口 `buildSkyTableData`：解码/分箱/建契约 struct，并在末尾乘一次 envIntensity。 */
std::expected<SkyTableData, std::string> buildSkyTableData(const std::string& hdrPath,
	float envIntensity) {
    // 自己解码（同 rt_gt_sky）：烘焙与 env cubemap
    // 两条路互不依赖产物，改一条不会静默改另一条的输入。盒子边长 16 ⟹ 4K env 上
    // 256×128 个分箱归 1280 个面（每面 ~25 个分箱），逐块面积加权 ⟹ 能量由构造守恒。
    auto skySrc = decodeHdr(hdrPath);
    if (!skySrc)
        return std::unexpected(fmt::format("rtgi: 天空表 HDR 解码失败：{}", hdrPath));
    const auto skyTable = buildIcoSkyTable(*skySrc, 16u);
    if (!icoSkyTableFilled(skyTable))
        return std::unexpected(fmt::format(
            "rtgi: 天空表覆盖不完整（missBins={}，{}×{} 面）——定位/几何坏了，"
            "不许带病烘焙（miss 会静默退化成 0）", skyTable.missBins, kSkyTableCells,
            kSkyTableCellsPerBase));
    // 未遮挡天空的 SH9 = **精确**等距柱状投影（不经过天空表）：减法契约的第一项，逐探针共享、
    // 无采样噪声。天空表的表示误差只留在第二项（被遮挡部分）。
    const auto unoccSH = projectRadianceSH9(*skySrc);
    std::vector<RtgiProbeGridPlaneTexel> skyUnocc(kGridPlaneCount);
    for (uint32_t l = 0; l < kGridPlaneCount; ++l)
        skyUnocc[l] = RtgiProbeGridPlaneTexel{.r = unoccSH[l].x, .g = unoccSH[l].y,
            .b = unoccSH[l].z, .a = 0.0f};
    std::vector<RtgiSkyBaseFace> skyBase(kSkyTableBaseFaces);
    for (uint32_t b = 0; b < kSkyTableBaseFaces; ++b) {
        const auto& pl = skyTable.base[b];
        skyBase[b] = RtgiSkyBaseFace{
            .p0x = pl.p0.x, .p0y = pl.p0.y, .p0z = pl.p0.z,
            .p1x = pl.p1.x, .p1y = pl.p1.y, .p1z = pl.p1.z,
            .p2x = pl.p2.x, .p2y = pl.p2.y, .p2z = pl.p2.z};
    }
    std::vector<RtgiSkyCell> skyCells(kSkyTableCells);
    for (uint32_t i = 0; i < kSkyTableCells; ++i) {
        const auto& pl = skyTable.cells[i];
        const auto& m = skyTable.cellMean[i];
        skyCells[i] = RtgiSkyCell{
            .p0x = pl.p0.x, .p0y = pl.p0.y, .p0z = pl.p0.z,
            .p1x = pl.p1.x, .p1y = pl.p1.y, .p1z = pl.p1.z,
            .p2x = pl.p2.x, .p2y = pl.p2.y, .p2z = pl.p2.z,
            .meanR = m.x, .meanG = m.y, .meanB = m.z};
    }
    // cellSolid 只走 CPU 侧（天空亮格划分算通量要用；不进 shader 契约的理由 → SkyTableData 声明处）
    std::vector<float> cellSolid(skyTable.cellSolid.begin(), skyTable.cellSolid.end());
    SkyTableData out{.base = std::move(skyBase), .cells = std::move(skyCells),
        .unocc = std::move(skyUnocc), .cellSolid = std::move(cellSolid)};
    // 🔴 环境强度只在这里乘一次：cells 与 unocc SH 一起缩放 ⟹ 所有下游读到的天空表
    // 已是生效辐亮度（下游 shader 不再乘 envIntensity）。
    scaleSkyTableRadiance(out, envIntensity);
    if (auto* logger = KDXLogger::getInstance(); logger) {
        double solid = 0.0, energy = 0.0;
        float maxMean = 0.0f;
        for (uint32_t i = 0; i < kSkyTableCells && i < out.cells.size(); ++i) {
            solid += skyTable.cellSolid[i];
            const float lum = 0.2126f * out.cells[i].meanR + 0.7152f * out.cells[i].meanG
                + 0.0722f * out.cells[i].meanB;
            energy += static_cast<double>(lum) * skyTable.cellSolid[i];
            maxMean = std::max(maxMean, lum);
        }
        logger->info("rtgi: 天空表 {} 面 / missBins {} / ΣΩ {:.6f}（4π={:.6f}）/ 平均辐亮度 {:.5f}"
            "（含 envIntensity×{:.6g}）/ 最大面均值 {:.1f}", kSkyTableCells, skyTable.missBins,
            solid, 4.0 * 3.14159265358979323846, energy / 12.566370614, envIntensity, maxMean);
    }
    return out;
}

// ── 天空亮格划分（ReSTIR 生产段的启动期判据；纯 CPU，判据在 tests/test_rtgi_sky_nee.cppm）──

/** 契约见主接口 `rtgi_bake.cppm` 的声明（公式与退化形态都在那里）。本定义侧只补一条实现事实：
 *  三条平面是**大圆**平面（过原点），所以两两叉积就是它们交线的方向 = 那个顶点的方向；
 *  这也是为什么"顶点在不在单位球上"不影响结果，而**绕序**决定还原方向的符号（判据见 estimator 用例）。 */
glm::vec3 skyCellCentroid(const RtgiSkyCell& cell) {
    const glm::vec3 p0{cell.p0x, cell.p0y, cell.p0z};
    const glm::vec3 p1{cell.p1x, cell.p1y, cell.p1z};
    const glm::vec3 p2{cell.p2x, cell.p2y, cell.p2z};
    // 每两条边平面过原三角形的一个顶点 ⟹ 叉积就是那个顶点的方向（顺序见接口注释：v0 ∥ p2×p0）。
    // 退化（叉积长度 0 / 非有限）时返回零向量，由调用方按「方向无效」处理，不在这里猜。
    const auto vertex = [](glm::vec3 a, glm::vec3 b) {
        const glm::vec3 c = glm::cross(a, b);
        const float len2 = glm::dot(c, c);
        if (!std::isfinite(len2) || len2 <= 0.0f)
            return glm::vec3{0.0f};
        return c * (1.0f / std::sqrt(len2));
    };
    const glm::vec3 sum = vertex(p2, p0) + vertex(p0, p1) + vertex(p1, p2);
    const float len2 = glm::dot(sum, sum);
    if (!std::isfinite(len2) || len2 <= 0.0f)
        return glm::vec3{0.0f};
    return sum * (1.0f / std::sqrt(len2));
}

/** 契约见主接口 `rtgi_bake.cppm` 的声明（通量定义、阈值语义、坏表形态都在那里）。本定义侧只补
 *  两条读代码时一定会问的实现事实：① 通量在 **double** 域累加（1280 格 float 累加会把后加的
 *  小格吃掉，而"哪格最大"就漂了）；② 取最大用**严格大于** ⟹ 同通量并列时恒取下标最小那格，
 *  逐位确定性靠它，不靠遍历序的巧合。 */
RtgiSkyNeeSelection selectDominantSkyCell(const SkyTableData& table, float minFluxFraction) {
    RtgiSkyNeeSelection out;
    out.minFluxFraction = minFluxFraction;
    // 表自相矛盾（cells 与 cellSolid 长度不等 / 空）= 上游坏了。纯函数不抛，返回 disabled 并把
    // 读数留给日志（`enabled=false` 的两种来源在装配层的日志里分开点名）。
    if (table.cells.size() != table.cellSolid.size() || table.cells.empty())
        return out;
    double totalFlux = 0.0;
    double bestFlux = -1.0;
    uint32_t bestIndex = 0;
    for (size_t i = 0; i < table.cells.size(); ++i) {
        const glm::vec3& m = glm::vec3{table.cells[i].meanR, table.cells[i].meanG,
            table.cells[i].meanB};
        const double lum = static_cast<double>(glm::dot(kSkyLumaCoeffs, m));
        const double flux = lum * static_cast<double>(table.cellSolid[i]);
        totalFlux += flux;
        // 🔴 严格大于：同通量时取下标最小的那格（**不依赖遍历序之外的任何东西** ⟹ 两次启动、
        // 两个编译器都把同一格当 A，这是逐位确定性的前提，不是风格）。
        if (flux > bestFlux) {
            bestFlux = flux;
            bestIndex = static_cast<uint32_t>(i);
        }
    }
    const RtgiSkyCell& best = table.cells[bestIndex];
    out.cell.index = bestIndex;
    out.cell.direction = skyCellCentroid(best);
    out.cell.radiance = glm::vec3{best.meanR, best.meanG, best.meanB};
    out.cell.solidAngle = table.cellSolid[bestIndex];
    out.totalFlux = static_cast<float>(totalFlux);
    // 集中度：totalFlux ≤ 0（全黑天空 / 全零表）时**没有**「最大格占了多少」这个问题——判 disabled
    // 走原路径（此时原路径本来就是最优的：无重尾可压）。
    if (!(totalFlux > 0.0))
        return out;
    out.cell.fluxFraction = static_cast<float>(bestFlux / totalFlux);
    // 🔴 方向无效（退化格）也判 disabled：NEE 拿零方向发射线会打满整条 BVH 且语义无意义。
    const bool directionValid = glm::dot(out.cell.direction, out.cell.direction) > 0.5f;
    out.enabled = out.cell.fluxFraction >= minFluxFraction && directionValid;
    return out;
}

/** 契约见主接口 `rtgi_bake.cppm` 的声明（为什么只零 `meanRGB`、为什么原表不动都在那里）。
 *  本定义侧只补一条：返回的是**整表副本**（1280 格 × 48B ≈ 60KB，启动期一次），
 *  不是"原表 + 一张补丁表"——后者要让 shader 多查一层，而 trace 的 SPV 不在本刀授权面内。 */
std::vector<RtgiSkyCell> makeSkyCellsNoSun(const SkyTableData& table, uint32_t cellIndex) {
    std::vector<RtgiSkyCell> copy = table.cells;  // 三边平面逐字保留（两级查表仍要能定位）
    if (cellIndex < copy.size()) {
        copy[cellIndex].meanR = 0.0f;
        copy[cellIndex].meanG = 0.0f;
        copy[cellIndex].meanB = 0.0f;
    }
    return copy;
}

/** 定义见主接口声明（它存在的唯一理由 = "A 格进 shader 的三件事只准有一份实现"）。
 *  这里只补一条实测口径：`enabled` 取的是 `selection.enabled` 而**不是**"门开没开"——
 *  门开而判据说无集中亮源时，B-only 表根本没建（`skyCellsNoSun` = 0 号未分配），
 *  此时若 enabled 给 1，就是"补了一份 A 格的光，而 init 那边并没有少算它"= 双计偏亮。 */
RtgiSkyNeeSunPayload skyNeeSunPayload(const RtgiSkyNeeSelection& selection) {
	RtgiSkyNeeSunPayload out;
	const RtgiSkyNeeCell& c = selection.cell;
	out.dirX = c.direction.x;
	out.dirY = c.direction.y;
	out.dirZ = c.direction.z;
	out.r = c.radiance.x;
	out.g = c.radiance.y;
	out.b = c.radiance.z;
	out.solidAngle = c.solidAngle;
	out.enabled = selection.enabled ? 1u : 0u;
	return out;
}

/** 契约见主接口 `rtgi_bake.cppm` 的声明（三步为什么必须同生同死、门关为什么零日志都在那里）。
 *  本定义侧只补一条失效形态：日志两条分支**都会真跑一次** `logger->info`，所以它同时是日志格式串
 *  的判据落点——本仓 {fmt} v12.02 没有 `%`（百分数）presentation type，`{:.1%}` 会运行期抛
 *  `invalid format specifier`（编译期零话，且只在门开那条路上执行 ⟹ 出厂四枚锚看不见）。 */
SkyNeePartition buildSkyNeePartition(const SkyTableData& table, bool gateOn,
    float minFluxFraction) {
    SkyNeePartition out;
    if (!gateOn)
        return out;  // 门关：零判据零日志零副本（出厂锚逐位不变的构造性保证）
    out.selection = selectDominantSkyCell(table, minFluxFraction);
    if (out.selection.enabled)
        out.cellsNoSun = makeSkyCellsNoSun(table, out.selection.cell.index);
    // 出声是这条路的**交付物**之一：门开而判据判成「不值得做」时，画面与本刀无关，日志必须能说清
    // 「门开了、判据跑了、结论是不做」——否则「动态 GI 开着而划分实际什么都没发生」与
    // 「配置没生效」在画面上长得一模一样（本仓反复登记的假绿形态）。
    if (auto* logger = KDXLogger::getInstance()) {
        const glm::vec3& r = out.selection.cell.radiance;
        const glm::vec3& d = out.selection.cell.direction;
        // 🔴 百分数**必须自己乘 100 再写 `%` 字面量**：本仓的 {fmt} v12.02 **没有** `%` 这个
        // presentation type（`{:.1%}` 在运行期抛 `invalid format specifier`，编译期零话）。
        // 实测出处 = 本判据（`tests/test_rtgi_sky_nee.cppm` 的 buildSkyNeePartition 用例第一次
        // 真跑到这两行就炸了）；写这条日志的人当时以为 `%` 是标准库有的。
        const double topPercent = static_cast<double>(out.selection.cell.fluxFraction) * 100.0;
        const double thresholdPercent = static_cast<double>(minFluxFraction) * 100.0;
        if (out.selection.enabled)
            logger->info("rtgi: 天空亮格 NEE 启用 top-1 格 {} / 通量占比 {:.1f}%（阈值 {:.0f}%）/ "
                         "Ω {:.6f} sr / L ({:.4f}, {:.4f}, {:.4f}) / dir ({:.4f}, {:.4f}, {:.4f})"
                         " —— 生产段改绑 B-only 表（restir_init），"
                         "该格从余弦采样交给一根确定性阴影射线（restir_resolve）",
                out.selection.cell.index, topPercent, thresholdPercent,
                out.selection.cell.solidAngle, r.x, r.y, r.z, d.x, d.y, d.z);
        else
            logger->info("rtgi: 天空亮格 NEE **未启用**——无集中亮源，保持原路径（top-1 格 {} 的"
                         "通量占比 {:.4f}% < 阈值 {:.0f}%，Σ通量 {:.6f}）：均匀天空的重尾不存在，"
                         "单开阴影射线只多一根射线不多降噪。划分无需配置开关，本判据每次"
                         "启动重算，换 env 不需要改配置",
                out.selection.cell.index, topPercent, thresholdPercent,
                out.selection.totalFlux);
    }
    return out;
}

}  // namespace Knodax
