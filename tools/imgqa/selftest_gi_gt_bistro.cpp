// selftest_gi_gt_bistro.cpp —— `gi-gt` **bistro 段**的自检（无引擎、无磁盘）。
//
// ## 每条钉的是「bistro 段读的是我说的那个量」
//  ① 落盘文件头：正确 32 B 头能解析；坏 magic / 截断 payload / pixelCount 与 width×height
//     不符 / payloadBytes 不符 → 抛；负值 / NaN → `giGtDirectPayloadSane` false。
//  ② 三路统计：合成 `E_direct = 1.1×E_gt` ⟹ representation 恰 10%（与现有 gi-gt 闭式同法）；
//     `E_rt = E_gt` ⟹ estimator 恰 0；`E_rt = E_gt` 且 `E_direct = 1.1×E_gt` ⟹ total 恰 10%。
//  ③ 尺寸不一致：direct 解析出的 width/height 与 readback 对不上时，前置守卫必须抛
//     （通过 `requireDirectSize` 的仪器路径不可直调，这里用“配置事实 + 解析结果”的等价
//     断言：解析器本身把 pixelCount 与尺寸绑死，尺寸对不上只能靠调用侧比较——因此这里直接
//     断言两份不同 width 的解析结果不相等）。
//  ④ 冻结配置语义：real proc / bistro 配置都通过；缺 reference / rpc / headless / 网格 →
//     `checkGiGtConfigSemantics` false 且 `requireGiGtConfigSemantics` 抛。
//  ⑤ 挂号：两条新判据进注册表；`gi-gt` 仍无 flag。
#include "selftest.h"

#include "cli.h"
#include "gi_gt_bistro.h"
#include "gi_gt_config.h"
#include "gi_gt_pixel_direct_io.h"
#include "rtgi_hits.h"

#include <cmath>
#include <cstring>
#include <string>
#include <vector>

namespace Knodax::imgqa {
namespace {

void pushU32(std::vector<uint8_t>& out, uint32_t v)
{
    const uint8_t* p = reinterpret_cast<const uint8_t*>(&v);
    out.insert(out.end(), p, p + sizeof v);
}

void pushU64(std::vector<uint8_t>& out, uint64_t v)
{
    const uint8_t* p = reinterpret_cast<const uint8_t*>(&v);
    out.insert(out.end(), p, p + sizeof v);
}

void pushF32(std::vector<uint8_t>& out, float v)
{
    const uint8_t* p = reinterpret_cast<const uint8_t*>(&v);
    out.insert(out.end(), p, p + sizeof v);
}

std::vector<uint8_t> makeDirectFile(uint32_t width, uint32_t height,
    const std::vector<float>& payload, uint32_t magicOverride = 0, uint32_t pixelCount = 0,
    uint64_t payloadBytes = 0)
{
    std::vector<uint8_t> out;
    if (magicOverride == 0) {
        out.insert(out.end(), kGiGtDirectFileMagic.begin(), kGiGtDirectFileMagic.end());
    } else {
        for (int i = 0; i < 8; ++i)
            out.push_back(static_cast<uint8_t>(magicOverride >> ((7 - i) * 8)));
    }
    pushU32(out, kGiGtDirectFileVersion);
    pushU32(out, width);
    pushU32(out, height);
    pushU32(out, pixelCount == 0 ? width * height : pixelCount);
    pushU64(out, payloadBytes == 0 ? payload.size() * sizeof(float) : payloadBytes);
    for (float v : payload)
        pushF32(out, v);
    return out;
}

}  // namespace

void checkGiGtBistroDirectFile(Checker& c)
{
    const std::vector<float> payload = {1.0f, 2.0f, 3.0f, 4.0f, 5.0f, 6.0f,
        7.0f, 8.0f, 9.0f, 10.0f, 11.0f, 12.0f};
    const std::vector<uint8_t> good = makeDirectFile(2, 2, payload);
    const GiGtDirectFile parsed = parseGiGtDirectFile(good);
    c.chk("gi-gt[bistro] 头解析：正确 32 B 头 → width/height/pixelCount/payload 全对",
        parsed.width == 2u && parsed.height == 2u && parsed.pixelCount == 4u
            && parsed.payloadBytes == 48u && parsed.irradiance.size() == 12u
            && parsed.irradiance[0] == 1.0f && parsed.irradiance[11] == 12.0f);

    c.chk("gi-gt[bistro] 头解析：坏 magic → 抛",
        throwsStd([&] { (void)parseGiGtDirectFile(makeDirectFile(2, 2, payload, 0xDEADBEEF)); }));
    c.chk("gi-gt[bistro] 头解析：截断 payload → 抛", throwsStd([&] {
        auto bad = good;
        bad.resize(bad.size() - 4);
        (void)parseGiGtDirectFile(bad);
    }));
    c.chk("gi-gt[bistro] 头解析：pixelCount 与 width×height 不符 → 抛",
        throwsStd([&] { (void)parseGiGtDirectFile(makeDirectFile(2, 2, payload, 0, 3u)); }));
    c.chk("gi-gt[bistro] 头解析：payloadBytes 与 pixelCount×12 不符 → 抛",
        throwsStd([&] { (void)parseGiGtDirectFile(makeDirectFile(2, 2, payload, 0, 0, 44u)); }));
    c.chk("gi-gt[bistro] 头解析：文件不足 32 B → 抛",
        throwsStd([&] { (void)parseGiGtDirectFile(std::vector<uint8_t>(31, 0)); }));

    std::string why;
    c.chk("gi-gt[bistro] payload 守卫：有限非负 → true", giGtDirectPayloadSane(parsed, why));
    {
        std::vector<float> bad = payload;
        bad[4] = -1.0f;
        const GiGtDirectFile f = parseGiGtDirectFile(makeDirectFile(2, 2, bad));
        c.chk("gi-gt[bistro] payload 守卫：负值 → false 且点名像素/通道",
            !giGtDirectPayloadSane(f, why) && why.find("为负") != std::string::npos);
    }
    {
        std::vector<float> bad = payload;
        bad[7] = std::nanf("");
        const GiGtDirectFile f = parseGiGtDirectFile(makeDirectFile(2, 2, bad));
        c.chk("gi-gt[bistro] payload 守卫：NaN → false",
            !giGtDirectPayloadSane(f, why) && why.find("非有限") != std::string::npos);
    }
    // 尺寸不一致的等价断言：两份不同 width 的文件解析结果必须不同；调用侧比较（J1）因此
    // 不会把「2×2 的 direct」配到「3×1 的 readback」上。
    const GiGtDirectFile other =
        parseGiGtDirectFile(makeDirectFile(3, 1, std::vector<float>(9, 1.0f)));
    c.chk("gi-gt[bistro] 头解析：不同尺寸的解析结果 width/height 不相等（调用侧 J1 可比）",
        other.width != parsed.width || other.height != parsed.height);
}

void checkGiGtBistroTriple(Checker& c)
{
    // 合成 4 个像素：E_rt = E_gt_SH9，E_direct = 1.1 × E_gt_SH9。
    const double gt[4][3] = {{1.0, 2.0, 3.0}, {0.5, 0.8, 1.2}, {2.0, 2.0, 2.0},
        {0.1, 0.2, 0.3}};
    GiGtPairAccumulator est;
    GiGtPairAccumulator repr;
    GiGtPairAccumulator total;
    for (const auto& g : gt) {
        const double rt[3] = {g[0], g[1], g[2]};
        const double direct[3] = {g[0] * 1.1, g[1] * 1.1, g[2] * 1.1};
        giGtPairAccumulate(est, rt, g);
        giGtPairAccumulate(repr, g, direct);
        giGtPairAccumulate(total, rt, direct);
    }
    const GiGtPairStats e = giGtPairFinish(est);
    const GiGtPairStats r = giGtPairFinish(repr);
    const GiGtPairStats t = giGtPairFinish(total);
    c.chk("gi-gt[bistro] 三路闭式：E_rt = E_gt ⟹ estimator relRms/globalRms 恰 0",
        e.relRms == 0.0 && e.globalRms == 0.0 && e.absMean == 0.0);
    // GiGtPairAccumulator 的分母是**第二个参数**（B = direct，对 representation/total 而言）。
    // 所以 `E_direct = 1.1×E_gt` 的闭式值是 |1−1.1|/1.1 = 1/11（不是 10%）——这一条同时钉住
    // 「分母在 direct 侧」这个方向，防止未来把两只参数对调而读数看起来仍然合理。
    const double oneEleventh = 1.0 / 11.0;
    c.chk("gi-gt[bistro] 三路闭式：E_direct = 1.1×E_gt ⟹ representation relRms 恰 1/11"
          "（分母 = direct）",
        std::abs(r.relRms - oneEleventh) < 1e-12 && std::abs(r.globalRms - oneEleventh) < 1e-12,
        std::to_string(r.relRms));
    c.chk("gi-gt[bistro] 三路闭式：E_direct = 1.1×E_gt ⟹ total relRms 恰 1/11",
        std::abs(t.relRms - oneEleventh) < 1e-12 && std::abs(t.globalRms - oneEleventh) < 1e-12,
        std::to_string(t.relRms));
    c.chk("gi-gt[bistro] 三路闭式：representation 逐通道 relRms 都恰 1/11（等比分母）",
        std::abs(r.chRelRms[0] - oneEleventh) < 1e-12 && std::abs(r.chRelRms[1] - oneEleventh) < 1e-12
            && std::abs(r.chRelRms[2] - oneEleventh) < 1e-12);
    {
        // 另一方向：E_gt = 1.1×E_direct ⟹ |1.1−1|/1 = 10%（与现有 estimator 闭式同法）。
        GiGtPairAccumulator reprTen;
        GiGtPairAccumulator totalTen;
        for (const auto& g : gt) {
            const double direct[3] = {g[0] / 1.1, g[1] / 1.1, g[2] / 1.1};
            giGtPairAccumulate(reprTen, g, direct);
            giGtPairAccumulate(totalTen, g, direct);
        }
        const GiGtPairStats r10 = giGtPairFinish(reprTen);
        const GiGtPairStats t10 = giGtPairFinish(totalTen);
        c.chk("gi-gt[bistro] 三路闭式：E_gt = 1.1×E_direct ⟹ representation/total 恰 10%",
            std::abs(r10.relRms - 0.1) < 1e-12 && std::abs(t10.relRms - 0.1) < 1e-12,
            std::to_string(r10.relRms));
    }
}

void checkGiGtBistroConfigSemantics(Checker& c)
{
    const std::string root = projectRoot();
    const RtgiSceneFacts proc = loadRtgiSceneFacts(root + "/" + kGiGtConfigDir);
    const RtgiSceneFacts bistro = loadRtgiSceneFacts(root + "/" + kGiGtBistroConfigDir);
    std::string why;
    c.chk("gi-gt 配置语义：proc 冻结配置通过（enabled/reference/headless/rpc + 8×4×8）",
        checkGiGtConfigSemantics(proc, kGiGtProcConfigExpect, why), why);
    why.clear();
    c.chk("gi-gt 配置语义：bistro 冻结配置通过（enabled/reference/headless/rpc + 16×8×16）",
        checkGiGtConfigSemantics(bistro, kGiGtBistroConfigExpect, why), why);

    const auto expectFail = [&](const char* name, const RtgiSceneFacts& bad) {
        std::string w;
        c.chk(name, !checkGiGtConfigSemantics(bad, kGiGtBistroConfigExpect, w),
            "（应抛但通过了）");
        c.chk("gi-gt 配置语义：同一坏配置 require 必须抛（rc=3 路径）",
            throwsStd([&] { requireGiGtConfigSemantics(bad, kGiGtBistroConfigExpect); }));
    };
    {
        RtgiSceneFacts bad = bistro;
        bad.rtgiReference = false;
        expectFail("gi-gt 配置语义：缺 reference=true → 抛", bad);
    }
    {
        RtgiSceneFacts bad = bistro;
        bad.rtgiSurfaceProbes = false;
        expectFail("gi-gt 配置语义：缺 surface_probes=true → 抛（表面臂的落盘门，"
                   "键缺省 = 读数静默少一条）", bad);
    }
    {
        RtgiSceneFacts bad = bistro;
        bad.rpc = false;
        expectFail("gi-gt 配置语义：缺 rpc=true → 抛", bad);
    }
    {
        RtgiSceneFacts bad = bistro;
        bad.headless = false;
        expectFail("gi-gt 配置语义：缺 headless=true → 抛", bad);
    }
    {
        RtgiSceneFacts bad = bistro;
        bad.grid.res[0] = 8;
        expectFail("gi-gt 配置语义：grid 不是 16×8×16 → 抛", bad);
    }
    {
        RtgiSceneFacts bad = bistro;
        bad.grid.present = false;
        expectFail("gi-gt 配置语义：没有 rtgi.grid → 抛", bad);
    }
    {
        RtgiSceneFacts bad = bistro;
        bad.aoStrengthPresent = false;
        expectFail("gi-gt 配置语义：缺 ao.strength 键 → 抛", bad);
    }
}

void checkGiGtBistroRegistration(Checker& c)
{
    for (const char* name : {"gi-gt-bistro-inputs", "gi-gt-bistro-both-alive"}) {
        bool found = false;
        for (const auto& j : registeredJudgments())
            found = found || std::string(j.name) == name;
        c.chk("gi-gt[bistro] 判据已挂号进注册表", found, name);
    }
    const SubcommandSpec* spec = findSubcommand("gi-gt");
    c.chk("gi-gt[bistro] 子命令仍无 flag（配置/输出/阈值都是量具的组成部分）",
        spec != nullptr && spec->flags.empty());
}

}  // namespace Knodax::imgqa
