// gi_gt_direct_io.cpp —— 直接辐照度 GT 臂的**输入布局层**实现（缝与理由 → gi_gt_direct_io.h）。
//
// 这一层只做「字节 → 类型化记录 + 布局守卫」，不做任何积分/可见性算术。五张表的文件名与
// 记录尺寸的唯一出处：`kdx/rt_gt_dump.cppm`（samples / probes / sky cells / total cells）与
// `kdx/rtgi_bake_dump.cppm`（rays）；本文件按字段偏移读，尺寸守卫在入口处逐条点名。
#include "gi_gt_direct_io.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>

namespace Knodax::imgqa {
namespace fs = std::filesystem;

namespace {

constexpr size_t kSkySampleBytes = 24u;  ///< RtGtSkySample = 6×float32
constexpr size_t kRayBytes = 24u;        ///< RtgiProbeRay = 6×float32
constexpr size_t kGtProbeBytes = 12u;    ///< RtGtSkyProbe = 3×float32

float readF32(const std::vector<uint8_t>& bytes, size_t off)
{
    float v = 0.0f;
    std::memcpy(&v, bytes.data() + off, sizeof(float));
    return v;
}

std::vector<uint8_t> readBytes(const fs::path& path, const char* what)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
        throw std::runtime_error(std::string("读不到 ") + path.string() + "——" + what);
    return std::vector<uint8_t>{std::istreambuf_iterator<char>{in},
        std::istreambuf_iterator<char>{}};
}

std::vector<RtgiGtSkySample> parseSkySamples(const std::vector<uint8_t>& bytes)
{
    if (bytes.empty() || bytes.size() % kSkySampleBytes != 0u)
        throw std::runtime_error("rt_gt_sky_samples.bin 字节数 " + std::to_string(bytes.size())
            + " 不是 24 的正整数倍（GT 天空项没落盘 / 文件来自旧布局？）");
    std::vector<RtgiGtSkySample> out(bytes.size() / kSkySampleBytes);
    for (size_t i = 0; i < out.size(); ++i) {
        const size_t o = i * kSkySampleBytes;
        out[i] = RtgiGtSkySample{{readF32(bytes, o), readF32(bytes, o + 4),
                                     readF32(bytes, o + 8)},
            {readF32(bytes, o + 12), readF32(bytes, o + 16), readF32(bytes, o + 20)}};
    }
    return out;
}

/// 校验方向表布局（探针主序 × R）并取探针 0 的方向。probe0 与 probe1 的方向必须逐位相同：
/// 引擎侧 `gridGenerateRays` 对每个探针都调同一个 `gridGoldenRay(i)`，布局一变这里先炸。
std::vector<RtgiRay> parseBounceRays(const std::vector<uint8_t>& bytes, uint32_t probes,
    uint32_t rays, bool& checkSkipped)
{
    if (probes == 0u || rays == 0u)
        throw std::runtime_error("直接臂：探针数/方向数为 0（配置不对）");
    const size_t want = static_cast<size_t>(probes) * rays * kRayBytes;
    if (bytes.size() != want)
        throw std::runtime_error("rtgi_grid_rays.bin 字节数 " + std::to_string(bytes.size())
            + " ≠ 探针×R×24（" + std::to_string(want) + "）——不是同一次 run 的产物");
    checkSkipped = probes < 2u;
    for (uint32_t p = 1; p < probes; ++p)
        for (uint32_t i = 0; i < rays; ++i) {
            const size_t a = (static_cast<size_t>(0) * rays + i) * kRayBytes + 12u;
            const size_t b = (static_cast<size_t>(p) * rays + i) * kRayBytes + 12u;
            if (std::memcmp(bytes.data() + a, bytes.data() + b, 12u) != 0)
                throw std::runtime_error("rtgi_grid_rays.bin 的探针 0 与探针 "
                    + std::to_string(p) + " 方向不逐位相同（第 " + std::to_string(i)
                    + " 条）——方向表按探针各自生成？直接臂只许用一张共用方向表");
        }
    std::vector<RtgiRay> out(rays);
    for (uint32_t i = 0; i < rays; ++i) {
        const size_t o = static_cast<size_t>(i) * kRayBytes;
        out[i] = RtgiRay{readF32(bytes, o), readF32(bytes, o + 4), readF32(bytes, o + 8),
            readF32(bytes, o + 12), readF32(bytes, o + 16), readF32(bytes, o + 20)};
    }
    return out;
}

/// GT 落盘的探针坐标必须与烘焙那份同格点（同一次 run 的产物；1e-5 只盖 float32 收窄）。
void verifyGtProbes(const std::vector<uint8_t>& gtProbes, std::span<const uint8_t> probesBytes,
    uint32_t probes)
{
    if (gtProbes.size() != static_cast<size_t>(probes) * kGtProbeBytes)
        throw std::runtime_error("rt_gt_sky_probes.bin 字节数 " + std::to_string(gtProbes.size())
            + " ≠ 探针数×12（" + std::to_string(probes * 12) + "）");
    if (probesBytes.size() != static_cast<size_t>(probes) * kGtProbeBytes)
        throw std::runtime_error("rtgi_grid_probes.bin 字节数与直接臂的探针数不符");
    for (uint32_t p = 0; p < probes; ++p)
        for (int a = 0; a < 3; ++a) {
            const size_t o = static_cast<size_t>(p) * kGtProbeBytes + static_cast<size_t>(a) * 4u;
            float g = 0.0f, b = 0.0f;
            std::memcpy(&g, gtProbes.data() + o, sizeof(float));
            std::memcpy(&b, probesBytes.data() + o, sizeof(float));
            if (std::abs(static_cast<double>(g) - static_cast<double>(b)) > kGiGtLatticeTol)
                throw std::runtime_error("rt_gt_sky_probes.bin 与 rtgi_grid_probes.bin 的探针 ["
                    + std::to_string(p) + "." + std::to_string(a)
                    + "] 不一致——两份不是同一个网格/同一次 run");
        }
}

std::vector<std::array<double, 3>> buildSlotColors(const RtgiSceneFacts& facts)
{
    uint32_t maxSlot = 0;
    for (const auto& inst : facts.instances)
        maxSlot = std::max(maxSlot, inst.slot);
    std::vector<std::array<double, 3>> colors(static_cast<size_t>(maxSlot) + 1u);
    for (const auto& inst : facts.instances)
        colors[inst.slot] = {inst.cr, inst.cg, inst.cb};
    return colors;
}

/// `rt_gt_sky_probes.bin` → probes×3 绝对坐标（尺寸守卫已在 verifyGtProbes 里做过一遍，这里
/// 再按记录数切分；`probes×12` 是落盘契约，漂了就是读错文件）。
std::vector<std::array<double, 3>> parseProbePos(const std::vector<uint8_t>& bytes, uint32_t probes)
{
    if (bytes.size() != static_cast<size_t>(probes) * kGtProbeBytes)
        throw std::runtime_error("rt_gt_sky_probes.bin 字节数 " + std::to_string(bytes.size())
            + " ≠ 探针数×12（" + std::to_string(static_cast<size_t>(probes) * kGtProbeBytes)
            + "）——不是同一次 run 的产物");
    std::vector<std::array<double, 3>> out(probes);
    for (uint32_t p = 0; p < probes; ++p) {
        const size_t o = static_cast<size_t>(p) * kGtProbeBytes;
        for (int a = 0; a < 3; ++a)
            out[p][static_cast<size_t>(a)] = static_cast<double>(readF32(bytes, o
                + static_cast<size_t>(a) * 4u));
    }
    return out;
}

/// `rt_gt_sky_cells.bin` / `rt_gt_cells.bin` → probes×27 float（同一 `RtgiProbeGridCell`
/// 布局；sky 档只含天空项，total 档 = 天空 + 命中面）。
std::vector<float> parseGtCells(const std::vector<uint8_t>& bytes, uint32_t probes,
    const char* what)
{
    const size_t want = static_cast<size_t>(probes) * 27u * 4u;
    if (bytes.size() != want)
        throw std::runtime_error(std::string(what) + " 字节数 " + std::to_string(bytes.size())
            + " ≠ 探针数×108（" + std::to_string(want) + "）——不是同一次 run 的产物");
    std::vector<float> out(static_cast<size_t>(probes) * 27u);
    for (size_t i = 0; i < out.size(); ++i)
        out[i] = readF32(bytes, i * 4u);
    return out;
}

}  // namespace

GiGtDirectTables giGtReadDirectTables(const RtgiSceneFacts& facts, uint32_t probes, uint32_t rays,
    std::span<const uint8_t> probesBytes)
{
    const fs::path root = fs::path(buildKdxDir());
    const std::vector<uint8_t> skyBytes =
        readBytes(root / "rt_gt_sky_samples.bin", "GT 天空采样表没落盘（rtgi.reference 没开？）");
    const std::vector<uint8_t> rayBytes =
        readBytes(root / kGridRaysName, "烘焙方向表没落盘（网格烘焙没跑？）");
    const std::vector<uint8_t> gtProbes =
        readBytes(root / "rt_gt_sky_probes.bin", "GT 探针坐标没落盘（rtgi.reference 没开？）");
    const std::vector<uint8_t> gtSkyCells =
        readBytes(root / "rt_gt_sky_cells.bin", "GT 天空 cells 没落盘（rtgi.reference 没开？）");
    const std::vector<uint8_t> gtTotalCells =
        readBytes(root / "rt_gt_cells.bin", "GT 总传输没落盘（rtgi.reference 没开？）");
    GiGtDirectTables out;
    out.sky = parseSkySamples(skyBytes);
    out.rays = parseBounceRays(rayBytes, probes, rays, out.probeDirCheckSkipped);
    verifyGtProbes(gtProbes, probesBytes, probes);
    out.probePos = parseProbePos(gtProbes, probes);
    out.gtSkyCells = parseGtCells(gtSkyCells, probes, "rt_gt_sky_cells.bin");
    out.gtTotalCells = parseGtCells(gtTotalCells, probes, "rt_gt_cells.bin");
    out.geom = rtgiBuildGeomView(facts);
    out.colors = buildSlotColors(facts);
    out.skyBytes = skyBytes.size();
    out.rayBytes = rayBytes.size();
    out.gtProbeBytes = gtProbes.size();
    out.gtSkyCellsBytes = gtSkyCells.size();
    out.gtTotalCellsBytes = gtTotalCells.size();
    return out;
}

}  // namespace Knodax::imgqa
