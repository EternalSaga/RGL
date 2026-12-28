// selftest_readback.cpp —— `readback`（同帧原始回读）**纯判据层 + 挂号**自检（无引擎）。
//
// 另立 TU 的理由与 `selftest_transparent_gi.cpp` 同一条：这台仪器的改动缝（容器契约 /
// 三个投影算子 / AO 活性阈值）与既有仪器不同——之前没有一条判据拿「raw 容器 + 同帧 PNG」
// 做逐像素对拍。跨 TU 只共享 `selftest.h` 的 Checker。
//
// ## 这几条钉的是「判据函数数的是我说的那个量」
//   ① 三个投影算子的闭式锚：position {-1,0,0.5,2} → {0,0,128,255}；
//      normal {-32768,0,32767} → {0,128,255}；ao {0,128,255} 直出。
//   ② J2 变异红线：合成 PNG 改一个字节 → 纯函数判据**必须红**（maxDiff 变正）。
//   ③ J1 变异红线：容器 width 改大 1 → 解析/契约**必须红或抛**（payloadBytes 与文件长度
//      都不再自洽）。
//   ④ J3 两侧：全 255 → 红；`{0,64,192,255}` 的**范围**半边 → 绿，但 distinct=4 不够
//      ≥16 ⟹ 完整 J3 仍红（这条边界本身要写出来，否则「四个锚点值 = 绿」会被读成契约）。
//   ⑤ 四条判据已挂号 + 子命令进 CLI 注册表。
//
// ## 变异红线（哪个变异让我红）
//   · 投影算子抄成 sRGB（toSrgb 而不是 raw8）→ ① 的 0.5 → 128 锚点变成 188，红。
//   · normal 除数写成 32768 → -32768 精确落到 0（不变），但 16384 那格会从 191 变 192，红。
//   · J2 只比有效通道（不比 A）→ ② 的 A 变异不被发现；本轮刻意比四通道。
//   · J1 用 `>` 而不是 `==` → ③ 的 width+1 契约红不了。
#include "selftest.h"

#include "cli.h"
#include "imgqa.h"
#include "readback.h"

#include <array>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>

// 合成容器用引擎的**同一个编码器**（磁盘格式契约）；不手抄头偏移。
import raw_image;

namespace Knodax::imgqa {
namespace {

ReadbackLayer makeLayer(const std::string& name, const std::string& tag, uint32_t width,
    uint32_t height, const std::vector<uint8_t>& payload)
{
    ReadbackLayer l;
    l.name = name;
    l.formatTag = tag;
    l.width = width;
    l.height = height;
    l.bytesPerPixel = readbackFormatBpp(tag);
    l.payload = payload;
    l.payloadBytes = payload.size();
    l.fileBytes = Knodax::kRawImageHeaderBytes + payload.size();
    return l;
}

ReadbackManifestEntry makeEntry(const std::string& name, const std::string& tag,
    uint32_t width, uint32_t height)
{
    return ReadbackManifestEntry{name, tag, width, height, readbackFormatBpp(tag)};
}

ReadbackPng makePng(int width, int height, const std::vector<uint8_t>& rgba)
{
    return ReadbackPng{width, height, rgba};
}

/// 三个附件都合法的成套夹具（后续只改一处，看契约是否点名改的那一处）。
std::vector<ReadbackLayer> validLayers()
{
    return {
        makeLayer("ao", "r8_unorm", 2, 2, {0, 64, 192, 255}),
        makeLayer("gbuffer_position", "rgba32_sfloat", 2, 2, std::vector<uint8_t>(2 * 2 * 16, 0)),
        makeLayer("gbuffer_normal", "rg16_snorm", 2, 2, std::vector<uint8_t>(2 * 2 * 4, 0)),
    };
}

std::vector<ReadbackManifestEntry> validEntries()
{
    return {
        makeEntry("ao", "r8_unorm", 2, 2),
        makeEntry("gbuffer_position", "rgba32_sfloat", 2, 2),
        makeEntry("gbuffer_normal", "rg16_snorm", 2, 2),
    };
}

void putFloat(std::vector<uint8_t>& out, float v)
{
    const size_t at = out.size();
    out.resize(at + sizeof(float));
    std::memcpy(out.data() + at, &v, sizeof v);
}

void putI16(std::vector<uint8_t>& out, int16_t v)
{
    const size_t at = out.size();
    out.resize(at + sizeof v);
    std::memcpy(out.data() + at, &v, sizeof v);
}

}  // namespace

/// `readback` 的投影层：三个算子的闭式锚 + J2 纯函数 + PNG 单字节变异。
void testReadbackProjection(Checker& c)
{
    // ── ① 三个算子的闭式锚（从 raw8 定义手算，不抄仪器输出）──────────────────────
    c.chk("readback 投影 ao：raw 直出（0/128/255 不动）",
        readbackProjectAoByte(0) == 0 && readbackProjectAoByte(128) == 128
            && readbackProjectAoByte(255) == 255);
    c.chk("readback 投影 position：{-1,0,0.5,2} → {0,0,128,255}（clamp + floor(v*255+0.5)）",
        readbackProjectPositionByte(-1.0f) == 0 && readbackProjectPositionByte(0.0f) == 0
            && readbackProjectPositionByte(0.5f) == 128
            && readbackProjectPositionByte(2.0f) == 255);
    c.chk("readback 投影 normal：{-32768,0,32767} → {0,128,255}（除数 32767 不是 32768）",
        readbackProjectNormalByte(-32768) == 0 && readbackProjectNormalByte(0) == 128
            && readbackProjectNormalByte(32767) == 255);
    c.chk("readback 投影 normal：16384 → 191（0.75*255+0.5=191.75 取整；32768 除数会变 192）",
        readbackProjectNormalByte(16384) == 191);

    // ── ② J2 纯函数：AO 四通道精确 == 合成 PNG ──────────────────────────────────
    {
        const ReadbackLayer ao = makeLayer("ao", "r8_unorm", 3, 1, {0, 128, 255});
        const ReadbackPng png = makePng(3, 1,
            {0, 0, 0, 255, 128, 128, 128, 255, 255, 255, 255, 255});
        const auto ok = compareReadbackProjection(ao, png);
        c.chk("readback J2：AO 三像素 == PNG（maxDiff=0）", ok.exact && ok.maxDiff == 0);
        ReadbackPng mutated = png;
        mutated.rgba[5] = 127;  // 第二像素的 G：只有比四通道才抓得到
        const auto bad = compareReadbackProjection(ao, mutated);
        c.chk("readback J2 变异：PNG 改一个字节 → 红（maxDiff=1，不只比 R 通道）",
            !bad.exact && bad.maxDiff == 1);
    }
    // ── position / normal 的通道序也要钉（写反会「值对但落错通道」）─────────────
    {
        std::vector<uint8_t> payload;
        putFloat(payload, 0.0f);
        putFloat(payload, 0.5f);
        putFloat(payload, 2.0f);
        putFloat(payload, -1.0f);
        const ReadbackLayer pos = makeLayer("gbuffer_position", "rgba32_sfloat", 1, 1, payload);
        c.chk("readback J2：position 的 RGB 落 PNG 的 R/G/B（{0,128,255}, A=255）",
            compareReadbackProjection(pos, makePng(1, 1, {0, 128, 255, 255})).exact);
    }
    {
        std::vector<uint8_t> payload;
        putI16(payload, -32768);
        putI16(payload, 0);
        putI16(payload, 32767);
        putI16(payload, 16384);
        const ReadbackLayer nrm = makeLayer("gbuffer_normal", "rg16_snorm", 1, 2, payload);
        c.chk("readback J2：normal 的 xy 落 PNG 的 R/G（{0,128}/{255,191}，B/A=255）",
            compareReadbackProjection(nrm, makePng(1, 2, {0, 128, 255, 255, 255, 191, 255, 255}))
                .exact);
    }
}

/// `readback` 的容器层：J1 纯函数 + 三处变异（width / 名字顺序 / format）+ J4。
void testReadbackContainer(Checker& c)
{
    // ── ③ 合法成套 → 契约通过；然后每次只改一处，看它是否点名 ───────────────────
    {
        std::string why;
        c.chk("readback J1：合法成套（3 附件 2x2）通过",
            checkReadbackContainer(validLayers(), validEntries(), {2, 2}, why));
    }
    {
        auto layers = validLayers();
        layers[0].width = 3;  // width 改大 1
        std::string why;
        c.chk("readback J1 变异：width 改大 1 → 契约红（payloadBytes 不再等于 w*h*bpp）",
            !checkReadbackContainer(layers, validEntries(), {2, 2}, why));
    }
    {
        auto entries = validEntries();
        std::swap(entries[1].name, entries[2].name);
        std::string why;
        c.chk("readback J1 变异：manifest 附件名字换序 → 契约红（顺序 = kRawReadbackAttachments）",
            !checkReadbackContainer(validLayers(), entries, {2, 2}, why));
    }
    {
        auto entries = validEntries();
        entries[2].format = "rgba32_sfloat";
        std::string why;
        c.chk("readback J1 变异：manifest format 与容器不符 → 契约红",
            !checkReadbackContainer(validLayers(), entries, {2, 2}, why));
    }

    // ── ③b 真容器字节：width+1 必须被 raw_image 解析器拒（或由契约拒）────────────
    {
        const std::vector<uint8_t> payload{0, 64, 192, 255};
        std::vector<uint8_t> bytes = Knodax::encodeRawImage(2, 2, "r8_unorm", payload);
        c.chk("readback J1：encodeRawImage 产物可被 parseReadbackLayer 解析",
            [&] {
                try {
                    return parseReadbackLayer(bytes, "ao").width == 2;
                } catch (...) {
                    return false;
                }
            }());
        // offset 8 = u32 width（raw_image 头布局契约；解析器对它做逐字段校验）。
        bytes[8] = 3;
        c.chk("readback J1 变异：容器 width 字节改大 1 → parseReadbackLayer 抛",
            throwsStd([&] { (void)parseReadbackLayer(bytes, "ao"); }));
    }

    // ── ④ J4：逐字节相同 / 差一个字节 ────────────────────────────────────────────
    {
        const std::vector<uint8_t> a{1, 2, 3, 4};
        std::vector<uint8_t> b = a;
        c.chk("readback J4：逐字节相同 → true", readbackBinsIdentical(a, b));
        b[2] = 9;
        c.chk("readback J4 变异：改一个字节 → false", !readbackBinsIdentical(a, b));
        c.chk("readback J4：长度不同 → false（不是前缀比较）",
            !readbackBinsIdentical(a, std::vector<uint8_t>{1, 2, 3}));
    }
}

/// `readback` 的 AO 活性层（J3 两侧）+ 判据/CLI 挂号。
void testReadbackAoAndRegistration(Checker& c)
{
    // ── ⑤ J3：全 255 → 红；范围半边 + distinct 门槛要分开说 ─────────────────────
    {
        const ReadbackLayer flat = makeLayer("ao", "r8_unorm", 8, 8,
            std::vector<uint8_t>(64, 255));
        const auto s = readbackAoStats(flat);
        c.chk("readback J3：全 255 → distinct=1/min=255/max=255（统计口径）",
            s.distinct == 1 && s.min == 255 && s.max == 255 && std::abs(s.mean - 255.0) < 1e-12);
        c.chk("readback J3：全 255 → 红（开放区不产生遮蔽量，J1/J2 却会全绿）",
            !readbackAoAlive(s));
    }
    {
        // 任务要求的四个锚点值：范围半边（min≤64 且 max≥192）成立，但 distinct=4。
        const ReadbackLayer four = makeLayer("ao", "r8_unorm", 4, 1, {0, 64, 192, 255});
        const auto s = readbackAoStats(four);
        c.chk("readback J3：{0,64,192,255} 的**范围**半边成立（min≤64 且 max≥192）",
            readbackAoRangeAlive(s));
        c.chk("readback J3：{0,64,192,255} 的 distinct=4 < 16 ⟹ 完整 J3 **仍红**（distinct 是独立条件）",
            !readbackAoAlive(s));
    }
    {
        // 绿例：四个锚点值 + 补足 16 个不同取值（三条同时成立）。
        const std::vector<uint8_t> mixed{0, 17, 34, 51, 64, 85, 102, 119, 136, 153, 170,
            187, 192, 204, 221, 255};
        const auto s = readbackAoStats(makeLayer("ao", "r8_unorm", 16, 1, mixed));
        c.chk("readback J3：含 0/64/192/255 且 distinct=16 → 绿（三条同时成立）",
            s.distinct == 16 && readbackAoAlive(s));
    }
    {
        const ReadbackLayer black = makeLayer("ao", "r8_unorm", 8, 8,
            std::vector<uint8_t>(64, 0));
        c.chk("readback J3：全 0 → 红（max 够不到 192）", !readbackAoAlive(readbackAoStats(black)));
    }

    // ── ⑥ 挂号：四条判据 + CLI 子命令（漏挂 = verdictFor 运行期才炸）─────────────
    for (const char* name : {"readback-container", "readback-projection", "readback-ao-alive",
             "readback-repeatable"}) {
        bool found = false;
        for (const auto& j : registeredJudgments())
            found = found || std::string(j.name) == name;
        c.chk("readback 判据已挂号进注册表", found, name);
    }
    const SubcommandSpec* spec = findSubcommand("readback");
    c.chk("readback 子命令已进 CLI 注册表", spec != nullptr);
    c.chk("readback 无 flag（阈值/目录都是量具的组成部分）",
        spec != nullptr && spec->flags.empty());
}

}  // namespace Knodax::imgqa
