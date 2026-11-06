// 判据契约表 · **同帧原始回读**（`readback-*`，4 条）。
//
// 另立 TU 的理由与 cutout / grain / blend_lit / transparent_gi 逐字相同：本段四条全部属于
// `readback` 这一台仪器（切法 = 缝按**仪器**选）。族全是 **Foundation**：单进程、无时域比值
// 口径（J4 比的是两次静态请求，不是相邻帧）。
// ⚠ 拼接顺序只在 `judgments_table.cpp` 的 registeredJudgments()，本文件不抄条数。
//
// 四条的分工（缺一条就退化成假绿，逐条正文里各写着这句）：J1 容器契约（同一份解析器 +
// 三方尺寸对账 + 名单顺序）；J2 主判据（工具侧独立投影 vs 同帧 PNG，逐像素零容差）；
// J3 阳性锚点（AO 真的量到了遮蔽量，否则 J1/J2 在全 255 上也会全绿）；J4 可重复性
// （同进程第二次请求逐字节相同）。算子自检在 `selftest_readback.cpp`，不占注册表。
#include "judgments_table.h"

namespace RGL::imgqa {

const std::vector<JudgmentInfo>& readbackJudgments()
{
    static const std::vector<JudgmentInfo> kPart = {
        {"readback-container", JudgmentFamily::Foundation,
            "**无容差：契约断言，不是相似度**。三个 `.bin` 都必须被 `raw_image::parseRawImageHeader`\n"
            "解析（工具侧不抄头偏移）；`width/height` 三方一致（容器头 == manifest == `/state` 的\n"
            "renderWidth/renderHeight）；`payloadBytes == width*height*bytesPerPixel`；文件长度\n"
            "`== 64 + payloadBytes`；`formatTag` == manifest 的 `format` 且与该格式应有的 bpp 自洽；\n"
            "附件名字与顺序 == `kRawReadbackAttachments`（ao / gbuffer_position / gbuffer_normal）。\n"
            "· **为什么零容差**：容器不会「差不多解析成功」——头偏移错一格就会读到垃圾宽度/长度，\n"
            "  而只要长度凑巧对得上，下游投影会拿错位字节继续算出「看起来合理」的数。要么整份\n"
            "  契约成立，要么当场点名哪一条不成立（文案给修复命令：重跑 `/readback` / 检查写盘）。\n"
            "· **为什么必须 import raw_image 而不是抄偏移**：引擎写、工具读的是同一个磁盘格式；\n"
            "  抄一份偏移 = 第二份会漂的真相（AGENTS 哲学第 1 条），而且漂了只会静默读错位字节。\n"
            "· **它红的形态**：写盘截断、staging 行距/偏移串道、manifest 与文件不同帧、附件顺序\n"
            "  被改（例如把 normal 与 position 对调）。",
            {"rgl/raw_image.cppm 头布局注释（64 字节头 + 行紧凑 payload；parseRawImageHeader 逐字段校验）",
             "rgl/capture_sink_impl.cppm writeOneRawAttachment（encodeRawImage → 自解析 → manifest 条目）",
             "自检变异：把合成容器的 width 改大 1 → payloadBytes/文件长度对不上，解析即抛/契约红"}},
        {"readback-projection", JudgmentFamily::Foundation,
            "**主判据：逐像素逐通道零容差**（`maxDiff == 0`）。工具侧用**独立第二实现**把每个\n"
            "payload 投影成 8-bit，与**同帧** PNG 比较：\n"
            "· ao（r8_unorm）：PNG 的 R/G/B 都 == raw 字节，A == 255；\n"
            "· position（rgba32_sfloat）：`floor(clamp01(float32 值) * 255 + 0.5)` == PNG 的 R/G/B，A == 255；\n"
            "· normal（rg16_snorm）：`floor(clamp01((int16/32767)*0.5+0.5) * 255 + 0.5)` == PNG 的 R/G，B/A == 255。\n"
            "· **为什么零容差能从闭式推出来**：PNG 就是引擎对同一份原格式像素调用同一套转换的\n"
            "  结果——不是「另一次渲染」也不是「另一个采样时刻」。两侧只要公式一致、输入一致，\n"
            "  8-bit 取整后的字节必须**逐位相同**；任何非零都指向四件事之一：staging 偏移串道、\n"
            "  PNG 与 .bin 来自不同帧、转换公式漂了（例如把 raw8 换成 sRGB）、像素打包顺序错。\n"
            "· **为什么是独立第二实现而不是 import 引擎**：与闭式解判据同一条纪律——被拍的对象\n"
            "  不能同时当尺子。工具侧照 `capture_sink_impl.cppm` 的口径重写公式，只共享磁盘容器格式\n"
            "  （raw_image），两侧同式不同源才有对拍意义。\n"
            "· **它红的形态（实测变异）**：把某个附件写 PNG 时的捕获换成另一件（`cap` →\n"
            "  `captures->front()`）⟹ 该附件的 PNG 是 ao 的投影，J2 的 maxDiff 变正；J1/J3/J4\n"
            "  不受影响（容器与两次请求都没动）。",
            {"rgl/capture_sink_impl.cppm convR8Unorm（RGB 都写 raw 字节、A 保持预填 255）",
             "rgl/capture_sink_impl.cppm convRgba32Sfloat（raw8(v) = clamp(v,0,1)*255+0.5 取整）",
             "rgl/capture_sink_impl.cppm convRg16Snorm（int16/32767*0.5+0.5 再 raw8）",
             "自检变异：合成 PNG 改一个字节 → 纯函数判据红；实机变异 cap→front → J2 红而 J1/J3/J4 绿"}},
        {"readback-ao-alive", JudgmentFamily::Foundation,
            "**阳性锚点：AO 原始字节必须 `distinct ≥ 16` 且 `min ≤ 64` 且 `max ≥ 192`。**\n"
            "· **这条钉的是什么形态**：开放区 AO = 1.0（字节 255）、接触/遮蔽区 < 0.5（字节 < 128，\n"
            "  这里用更宽的 64）；`distinct ≥ 16` 钉「不是常数场」——SSAO 的 12 样本螺旋在遮蔽\n"
            "  梯度上会产生离散台阶，一个真跑起来的 AO 场不可能只有一两个取值。\n"
            "· **为什么必须有它**：J1 与 J2 在**全 255 的 AO** 上也全绿——容器合法、投影逐像素相等，\n"
            "  什么都抓不到。而 `ao.strength = 0` 恰好就是那个形态（`ao.frag.slang` 早退写全 1，\n"
            "  交付场景 proc_scene 的冻结配置正用 0.0）。所以本条把「仪器真的量到了遮蔽量」单独\n"
            "  钉住；它红时 J1/J2 的绿不许被读成「AO 路径没问题」。\n"
            "· **为什么是三条而不是一条**：只看 `max ≥ 192` 会被「全 255」骗过；只看 `min ≤ 64`\n"
            "  会被「全黑」骗过；只看 distinct 会被「只有两个取值的抖动」骗过。三条一起才排除\n"
            "  这两种退化形态。\n"
            "· **它红的形态**：`ao.strength = 0`（全 255）、AO pass 没跑/被旁路（全 255 或全 0）、\n"
            "  读错附件（读到 position 的字节，distinct 可能很高但 min/max 形态不符时同样要查）。",
            {"rgl/shaders/ao.frag.slang strength≤0 的位级早退（全 1）——proc_scene 的 ao.strength=0 即此形态",
             "docs/archive/phase11_plan.md §8.4：开阔地面 AO 恒 1.000 是 depth-only 的契约",
             "自检两侧：全 255 → 红；含 {0,64,192,255} 且补足 16 个不同值的混合场 → 绿"}},
        {"readback-repeatable", JudgmentFamily::Foundation,
            "**无容差：同一进程内第二次 `/readback` 的三份 `.bin` 与第一次逐字节相同（含 64 字节头）。**\n"
            "· **为什么这是恒等式而不是相似度**：冻结配置是静态场景（`spin = false`）、无 TAA / FSR /\n"
            "  RTGI、无帧驱动相机运动 ⟹ 同一进程内两次请求之间唯一变化的是帧号，画面内容不变。\n"
            "  因此 raw 容器（头 + payload）必须逐字节相同。\n"
            "· **它抓两种真实缺陷**：① staging 偏移/行距在两次请求之间漂（第一次读得对、第二次\n"
            "  读错位）——这种缺陷在单次请求上看起来完全正常；② 某附件其实读了未初始化内存\n"
            "  （两次内容不同 = 读的是上一帧/未写区域，而不是本帧几何）。\n"
            "· **为什么不比 PNG 编码字节相等**：PNG 编码器可能带时间戳/压缩差异，逐字节相同不是\n"
            "  契约；.bin 是 raw 字节，才是「同一帧数据」的可判证据。\n"
            "· **它红的形态**：双缓冲/staging 没同步、回读附件列表在某次请求里少了一张、场景里\n"
            "  意外开了时域状态（TAA/FSR）或自转。",
            {"AGENTS.md 测量纪律：同配置重跑必须逐位相同（determinism 判据同源）",
             "qa/configs/readback/runtime.lua：headless=true + 默认 aa/fsr/rtgi 全关 + scene.spin=false",
             "自检变异：把合成 payload 改一个字节 → `readbackBinsIdentical` 红"}},
    };
    return kPart;
}

}  // namespace RGL::imgqa
