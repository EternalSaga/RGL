# AO 双通道（SSAO / RTAO）

> **状态**：现行（2026-11-06 落地验收；同日 `ao.mode` 翻出厂默认 = `rtao`，见 §0；取代同日的“RTAO 作为 `ao` pass 的 SPV 变体”那一版）。
> 上游：`docs/rtgi_realtime_plan.md`（TLAS / ray query 与实时链）、`docs/rtgi_gt_参考路径追踪.md`
> §3.2（AO 与 GI 的组合口径）、`docs/还债总账.md` 债-184 / 债-185。
>
> 本文记**两条通道的形状、验收机位、读数与已知残余**；实现细节以源码文件头为准。

## 0. 当前状态

- 已落地并验收：配置键 `ao.mode = "ssao" | "rtao"`（**回落值 `"ssao"`**，两档**互斥**）。
- 🔴 **2026-11-06 转正：出厂默认 = `rtao`**（`configs/runtime.lua` 显式写 `mode = "rtao"`；
  `RuntimeConfig::aoMode` 成员默认**刻意仍留 ssao**，理由同 `rtgi.enabled` 那条——`qa/configs/`
  各场景目录实测无一处写 `ao.mode`，翻成员默认会把它们一并翻成 rtao，而那些判据按 ssao 档标定）。
  转正的动机不是「rtao 更好看」，是 **`ssao` 档在出厂 GI 下按设计无贡献**（§4）：出厂图里的 AO
  此前实际为零，转正才让 AO 真的上屏。
- 转正前的出厂态（`ssao`）下四枚截图锚逐位不变（`224096bd…` / `d9a9a65a…` / `a6244747…` /
  `3688f666…`，各两轮）——这条仍是真的，只是那四枚现在要显式补 `--set ao.mode="ssao"` 才到得了。
- `rtao` 档：门开冒烟零 VVL；成片与 `ssao` 档**不同**（变暗 10.2% 像素，全部是变暗）——
  这是“AO 终于作用到成片上”的机器证据。
- 两档在 `ao.strength = 0` 时**逐位相同**（同一哈希）：说明两条通道只差“AO 乘在哪一项”。
- 🔴 **更正本文早先一句**：§「rtao 档不做逐位锚」那条的理由是「它是另一套 AO、与四枚 ssao 档锚
  语义不同」，**不是**「它不可复现」。实测 rtao 档样本按**像素哈希**取低差异序列、不吃帧号
  ⟹ 逐帧同图、跨进程逐位可复现（实时关时两次独立进程同为 `f2de982afcf545d6`）。
  rtao 档**有**逐位锚；出厂默认锚（当代 `a7f66306…`，上一版 `40fc6a8d…`）之所以要钉绝对帧号，是因为**实时 RTGI** 吃帧号，
  与 AO 通道无关——同日两次换代（转正、噪声修复）动的都是实时链那两枚常量，本档自身形态没变（上面那枚实时关态的
  `f2de982afcf545d6` 按机制不受影响，本轮**未复测**，要引用就先复测）。口径与配方 → `docs/还债总账.md` 开头的验收锚声明块。

## 1. 形态：一枚枚举，两条完整通道

| 层 | `ssao`（**回落值**） | `rtao`（🔴 **出厂态**） |
|---|---|---|
| 配置 | `ao.mode = "ssao"` | `ao.mode = "rtao"` |
| pass 身份 | state / name = `"ao"` | state / name = `"rtao"`（`applyRtaoChannel` 改名） |
| 管线条目 | `ao`（`ao.frag.spv`） | `rtao`（`rtao.frag.spv`，多绑 gbuffer_normal + TLAS） |
| 出口附件 | `ao`（r8_unorm） | 同一张 `ao` |
| 施加点 | **IBL 漫反射**（`shadeAmbient`） | **GI 间接漫反射**（light + 透明段同口径） |
| 依赖 | 深度图 | 深度图 + gbuffer_normal + 启动期 TLAS（蕴含 `rtgi.enabled`） |

- **互斥靠一枚枚举**：两个布尔的失效形态是“两个都开、引擎静默关掉一个”，申报值与生效值分家；
  一个槽位只有一个值，那种写法不存在。
- **没有 `off` 档**：`ao.strength = 0` 是唯一的关法，而且逐位（两枚 AO shader 都早退写 1.0，
  消费者乘 1）。再加 `off` = 给同一语义开第二个真相源。
- **出口附件名共用 `ao`**：同一时刻只有一条通道在跑；`/readback` 名单、`taa` / `ao_apply`
  装饰、`light` / `tonemap` 的输入都按这个名字静态绑定，换名只增加一层间接。
- `applyRtaoChannel` 只做三件事：把那条 pass 的 name/state 改成 `"rtao"`、追加
  `gbuffer_normal` 的 sampleRead、幂等返回。缺 `ao` pass / 缺 `gbuffer_normal` = 拒启动。
- 装配时序：`ao` 槽必须在 C1（`bakePipelineEntries`）**之前**申领，否则透明条目烘进去的
  binding 46 是空槽。切法同 binding 52 的既有先例：`main_impl` 提前 `ensureAoSlot`，作为
  形参穿进 `addModelEntry`；没有把整段 `assembleHdrAoChain` 前移。

## 2. 验收机位（用户 2026-11-06 给，广告牌）

fps 姿态写进 staged `camera.lua`（不用 `/camera` RPC，避开债-182）：

```text
mode = "fps"
position = { -0.146574, 0.053057, -0.062466 }
target   = {  0.118943, -0.093300, -0.023909 }
fovDegrees = 45.0000
```

预期：`rtao` 档在广告牌下方的接触区稍微变暗；无遮挡平坦区接近 1；牌面/边缘不渗色。

## 3. 验收结果（2026-11-06，主 agent 亲验）

### 3.1 门禁与逐位性

- `just gates` 五步全绿；`just test` **1090/1090**；`just test-gpu` **59/59**；
  `just checks --strict` 0 警告（style / doc / shader-dep / stride）。
- **四枚锚各两轮逐位不变**：`224096bdd848b3cf`（出厂）/ `d9a9a65a18127305`（RT 关）/
  `a6244747a919ca85`（RT 关 + 门关三脚）/ `3688f666d9b37aab`（再 + `strength=0`）。
- `rtao` 档冒烟：`PASS errors=0 warnings=0`；启动日志
  `pipeline entry: rtao（RTAO，rtao.frag；depth slot … / normal slot … / TLAS slot …）`。
- 蕴含关系：`ao.mode="rtao"` + `rtgi.enabled=false` → 引擎非零退出，日志点名三条来源。
- 未知值：`ao.mode="off"` → 引擎非零退出，日志列合法值并点名“关 AO 用 `ao.strength = 0`”。

### 3.2 成片 A/B（广告牌机位）

| 两臂 | 读数 |
|---|---|
| `rtao` vs `ssao`（strength 0.5） | 差分 **94002 px = 10.20%**，**100% 是变暗**，最大 Δ −0.236；p10/p50/p90 = 0.001915 / 0.009585 / 0.033224 |
| 两臂都 `strength = 0` | **同一哈希** `89602ae86becfaec` |
| `ssao` 档 strength 0 vs 0.5 | 差 **1 像素 / 1 LSB**（run-to-run 噪声）⟹ SSAO 在出厂 GI 路径上仍无贡献（设计如此，见 §4） |

### 3.3 `ao` 附件读数（直接回读，世界几何分区）

| 分区 | SSAO | RTAO |
|---|---|---|
| 接触带（地面） | 0.9480 | **0.7266** |
| 开阔地面 | 0.9911 | 0.9704 |
| 立面板非接触区 | 0.8825 | 0.8800 |

接触区更暗、开阔区接近 1、立面板两臂持平。

### 3.4 成本样本（不设绝对 ms 阈值）

| 臂 | `ao` pass GPU | frame p50 |
|---|---|---|
| `ssao`（no-vvl） | **0.10 ms** | 4.93 ms |
| `rtao` | **2.46 ms** | 7.25 ms |

（本机 AMD 8060S / RADV，1280×720；4 射线/像素。另一轮独立样本 0.097 → 2.32 ms，同档。）

### 3.5 单元测试与变异

- 新增 `tests/test_ao_mode.cppm`：默认档、线上编码（1/2）、两值各自命中、缺块/缺键/非字符串、
  未知值 fail-fast、`"off"` 也是未知值、无扁平键双读。
- **实跑过的变异**：
  * `aoModeSceneValue` 的 1/2 互换 → 编码两条断言红（还原后绿）；
  * 删掉 `"rtao"` 解析支 → “两值各自命中”的 rtao 格两条断言红（还原后绿）。
- **未实跑**（测试头部声明了、但这一轮没跑）：删未知值分支、`"ssao"` 支换序、编码改 0/1、
  加 `"off"` 档。按项目纪律，这几条在下次改到该文件时应补跑；它们不是“已验”。

## 4. 已知残余

- **`ssao` 档在出厂 GI 下按设计无贡献**：`rtgi.enabled=true` 时 IBL 漫反射整项置 0，而 SSAO
  的施加点就是那一项。`ao.mode` 把这件事变成显式选择（要 AO 在 GI 下可见就选 `rtao`），
  但 `ssao` 档本身仍是一个“开了没效果”的配置。是否让 SSAO 也乘 GI（双计风险）不再是本刀的
  遗留问题——用户已拍板 RTAO 乘 GI；SSAO 保持 IBL 通道。
- **透明段的 AO 取自不透明深度**：`transparent.frag` 在 `rtao` 档乘 GI，但 AO 值是在同一像素
  用深度图（只含不透明几何）算出来的，不是透明表面自身位置的遮蔽。近似可接受（相邻空间），
  但背面/悬空玻璃这类像素会偏亮或偏暗，未做专项判据。
- **RTAO 与烘焙天空遮挡部分双计**：GI 的 miss 射线已含带遮挡的天空，再乘接触 AO 会把低频
  那部分算两次；AO 补的是探针网格分辨不出的高频接触尺度，靠 `ao.strength` 收敛。没有对 GT
  的 A/B 读数。
- 4 射线二值命中 ⟹ 可见度只有 5 档；无去噪、无时域；三枚尺度系数在本场景/机位扫出。
- fragment 绑定号（6/7）仍是手抄（债-185）；错号在门开启动期 `vkCreateShadersEXT` 响亮失败，
  不在构建期。
- `--syncval` 在改动树与 HEAD 上都有 8 条 WRITE_AFTER_WRITE 布局冒险（既有问题，不是本刀引入）。

## 5. 与“RTAO 变体”旧形态的关系

上一版（同日上午）把 RTAO 做成 `ao` pass 的第二个 SPV，共用 `ao.in_lighting` 的施加点。实测
出债-184：出厂 GI 路径上 AO 对成片零贡献（`ao.strength` 0↔1 两张截图逐位相同）。根因不是
“施加点选错”，是**两条通道的施加点本来就不同**却共用一枚 pass 身份。本版把 pass 身份、管线
条目、SPV、施加点四者绑在一起，`ao.mode` 是唯一选路键。

旧键 `rtao.enabled` / `ao.in_lighting` 直接删除，没有双读兼容。
