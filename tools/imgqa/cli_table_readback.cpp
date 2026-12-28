// imgqa CLI 注册表 · **readback 段**（同帧原始回读的四条常驻判据）。
//
// 从 `cli_table.cpp` 另立 TU 的理由与 `cli_table_transparent_gi.cpp` / `cli_table_cutout.cpp`
// 逐字相同：主表撞「单文件 < 500 代码行」，缝按**仪器**切。规矩与主表一致：默认值只准写
// 在这里（本条**无 flag 是设计**）；拼接顺序只在 `cli_table.cpp` 的 allSpecs()。
// help 只从既有权威散文（`readback.cpp` 头注、`tools/imgqa/data/judgments.lua`、冻结配置头注）
// 里摘，**不许新写事实**。
#include "cli.h"

#include <vector>

namespace Knodax::imgqa {

std::vector<SubcommandSpec> readbackSpecs()
{
    return {
        /* readback */
        SubcommandSpec{
            "readback",
            "同帧原始回读：RPC `/readback` 取 ao / gbuffer_position / gbuffer_normal 的 raw 容器"
            " + 同帧 8-bit PNG；四条判据 = 容器契约 / 工具侧独立投影逐像素对拍 / AO 阳性锚点 /"
            " 两次请求逐字节相同",
            {
            },
            {
                "为什么需要：`/readback` 把同帧原始字节以 `raw_image` 容器落盘（64 字节头 + 行紧凑"
                " payload），同时写同帧 8-bit 投影 PNG + manifest。引擎写得对不代表工具读得对："
                "头偏移抄错、staging 偏移串道、PNG 与 .bin 不同帧、某附件读未初始化内存——这四种"
                "失效都会产出「看起来有文件、数值也像那么回事」的读数。本命令把它们变成常驻判据。",
                "四条判决线（容差理由与 guard 出处见 `imgqa check`）：J1 `readback-container`"
                "（无容差契约：走 `raw_image::parseRawImageHeader`，尺寸三方对账，名字/顺序 =="
                " `kRawReadbackAttachments`）· J2 `readback-projection`（**主判据**：工具侧独立"
                "第二实现投影，与同帧 PNG 逐像素逐通道零容差）· J3 `readback-ao-alive`（**阳性"
                "锚点**：distinct ≥ 16、min ≤ 64、max ≥ 192；J1/J2 在全 255 的 AO 上也会全绿，"
                "这条钉「仪器真的量到了遮蔽量」）· J4 `readback-repeatable`（同进程第二次请求的"
                "三份 .bin 与第一次逐字节相同）。",
                "运行形态：RPC 驱动（`diagnostics.rpc = true`），输出目录固定 `build/kdx/readback_qa/"
                "r1` 与 `.../r2`，**每次起跑前整棵删除**（陈旧文件能长得和新鲜产物一模一样，删除是"
                "唯一可靠的「这次真跑了」证据）。冻结配置 = `qa/configs/readback/`（proc_scene 的"
                "副本，三处差异：rpc=true / ao.strength=0.5 / headless=true；TAA/FSR/RTGI 全关是"
                " J4 的前提）。",
                "前置自检一律抛 rc=3（不出 PASS，先例 = blend-lit / shadow-cutout / transparent-gi）："
                "缺 manifest / 任一 .bin 或 .png / manifest 缺字段 / attachments 名字或顺序不对 /"
                " 尺寸不一致 / 引擎日志里没有 RPC 监听痕迹或出现 [error] / `/readback` 返回非 200。",
                "**无 flag 是设计**（同 blend-lit / transparent-gi）：配置目录 / 输出目录 / 帧号 /"
                " 阈值都是量具的组成部分，能调 = 能调绿。变异红线：把 `capture_sink_impl.cppm` 里某个"
                "附件写 PNG 的捕获换成另一件（`cap` → `captures->front()`）→ J2 红、J1/J3/J4 绿。",
            },
            false,
            "",
        },
    };
}

}  // namespace Knodax::imgqa
