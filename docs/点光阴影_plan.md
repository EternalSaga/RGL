# 前向点光阴影（每点光可见性射线）

> **状态（2026-12-21）：I2 双后端已落地并接手现行设计与读数 → `docs/I2_混合阴影_plan.md` §8。**
> 本文只留 **设计 / 绑定 / 射线 / 已知边界**（§1–§5）；施工记录与验收读数（原 §6–§8、
> 首版到 I2 的逐次更新）已删，原文见 `git log --all -- docs/点光阴影_plan.md`。
> 改绑定或射线常量先改 shader 与装配层；门控语义 → `configs/shadow.lua`。

## 1. 治的是什么病

出厂前向点光**没有任何阴影**：`pbr.slang::shadeLights` 点光分支今天取 1.0（如实近似）。
室内（bistro_interior_wine）灯开/灯关 A/B 只差 850 px / 0.092%（2026-11-21 实测），
吧台/地板/家具下缺暗 = 灯 "照穿了" 几何。本刀给**每个前向点光一条射线**，把可见度
乘到点光那一项上。定向光（太阳）的 CSM + 接触阴影**不变**，两者施加点不同轴。

## 2. 门与形态

- 门 = `configs/shadow.lua` 顶层 `point_shadows ∈ {"off","rt"}`（两值互斥，未知值 fail-fast
  并列出合法值；布尔/数字报 "不是布尔"）。解析 = `shadow_config`；决策表 = `shadowFormPlan`。
- **代码默认 `off`**（QA 配置目录不写本键 = 逐位原样）；**出厂 lua 翻 `rt`**。
- `"rt"` **要 TLAS**（RT 恒前置，`rtgi.enabled` 键已删）：TLAS 只有一条来路（与 rtgi_trace /
  RTAO / contact_shadow_rt 同一枚，烘焙持有，不另建）。
- 门关 = 图里没有 `point_shadow` pass/附件（**结构性**逐位不变）；scene header `pointShadowWords = 0`
  ⟹ `shadeLights` 不读可见度 buffer、点光因子恒 1.0（`x * 1.0` IEEE 精确旁路；旧版 binding 19 的
  1×1 白纹理已退役）。

## 3. 绑定面

| binding | 内容 | 来源 |
|---|---|---|
| 6 | `gbuffer_position`（RGBA32F，`Load`） | `gbuffer_position` RT 采样槽 |
| 7 | `gbuffer_normal`（RG16_SNORM，`Load`） | `gbuffer_normal` RT 采样槽 |
| 8 | TLAS | `RtgiBake::traceSlots()->tlas`（不另建） |
| 22/31/35 | scene data 头区（含 `lightCount` / `pointShadowWords` / 渲染尺寸）/ SceneBounds / rtgiParams | `import scene` |
| 24 | `StructuredBuffer<GpuLight>`（运行期容量） | `import lights` + `Resources::forwardLightSlot` |
| 63 | `RWStructuredBuffer<PointShadowWord>`（本 pass 写；light/transparent 读） | `Resources::pointVisibilitySlot` |

`point_shadow.frag` 写 binding 63；`light.frag` / `transparent.frag` 的 `shadeLights` 读 binding 63。
旧 `light.frag` binding 19 与 `transparent.frag` binding 14 的 RGBA8 采样路径已退役（新 SPV 不声明；
descriptor 条目/旧 RGBA8 附件仅保持图形态与调试观察）。PointShadowWord 每像素 `words` 个 uint、
每 uint 打包 4 盏灯 8-bit；场景 header `pointShadowWords = 0` 时读端短路不读 buffer。
历史注：旧版门关 1×1 白纹理必须 `SampleLevel` 不能 `Load`（越界读 0 曾把点光整条杀掉）；现行
words=0 数据路径不再依赖白纹理采样。

## 4. 射线

`P = positionTex.Load(px)`；天空（dot(P,P) < 1e-12）= 写 0xFF 尾字节；
`N = octDecode(normalTex.Load(px))`；`P_rt = P + readRtgiParams().rtgiGridShift.xyz`。
对全部前向灯下标 `i = 0 .. readLightCount()-1`（P2-I I1 起不再限于 slot 1..3）：若灯是点光
（`params.y > 0.5`）且 color 非零，追一条 `Origin = P_rt + N·1e-3`、`TMin = 1e-4`、`TMax = dist − 1e-3`
的射线（`radius > 0` 时在灯球张开的锥内取 8 条黄金角圆盘射线平均，P2-H1）；
P2b 起以 `VK_RAY_FLAG_FORCE_NO_OPAQUE = 0x2` 走 non-opaque candidate 循环逐个查材质：
不透明命中 = 0；透射命中按 transmission × 体积透射率衰减后继续；强自发光体（线性 luma > 1，
如灯泡网格）跳过不遮挡（否则灯位在灯泡内会自遮挡、点光整条被杀）；无遮挡 = 1。
**1e-3 抬升 / 1e-4 tmin 是米制常数**（项目世界单位 2026-11-17 归一到米），理由是防自交；
不抄 contact shadow 的 `SceneBounds.radius` 比例（那是旧微缩世界遗留）。早退一律写 1.0
（失效方向 = 不压暗）。🔴 ray flag 常量必须是 `0x2`（`0x8` 是几何实例标志
`VK_GEOMETRY_INSTANCE_FORCE_NO_OPAQUE_BIT_KHR`，P2b 曾误用导致遍历器自动 commit opaque hit、
候选循环看不到遮挡、点光阴影整体失效；回归锚 = `tests/test_scene_visibility.cppm`）。

## 5. 已知边界（P2-I I1 起）

- **软影仍是固定 8 射线圆盘平均**（`radius > 0`；`radius = 0` 单条硬影，9 个亮度电平步进），
  不含随机采样/时域或空间降噪/PCSS blocker 搜索——I2 标定与选型项。
- **容量按灯数运行期伸缩**（I1 已解除旧 RGBA8 四通道 / 槽 1..3 上限）；可见度 8-bit/灯量化
  （0..255，尾字节 0xFF 不压暗），每像素 `ceil(lightCount/4)` 个 uint（binding 63）。
- **透明段**：transmission 分支已接 binding 63 点光可见度；非透射 BLEND 仍传
  `usePointVisibility=false`（点光因子恒 1.0 的旧路径逐位同）；透明段仍不写 G-buffer/速度场。
- **方向光不乘 pointVisibility**（仍乘 shadowFactor），两套阴影互不串。
- **灯位/亮度仍是旧标定值**（`configs/scenes/bistro_interior.lua` 的 y=4.6 / 4.2，当时为了不阴影的
  可读性手调）。硬影出来后，右墙的瓶/杯影偏长、偏硬；试把两盏灯下到灯泡位置（y=1.6 / 1.2）：
  `int_low.png`，p50 81.7（高灯位 92.3），影长明显缩短到几乎看不见。**这是 look 取舍，不是
  算法问题**；等用户看两张图再定，别在算法刀里顺手改灯位。
- **旧 RGBA8 附件**仍保留作图形态/调试观察（前 4 通道），已无 shader 采样消费者；真实精度与容量
  在 binding 63。
