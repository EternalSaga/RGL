# RTAO（ray-traced AO）最小刀

> **状态**：`现行`（2026-11-06 立并当日落地验收）。上游：`docs/rtgi_realtime_plan.md`
> （TLAS/ray query 与实时链的现状）、`docs/还债总账.md` 债-178（接触阴影 peter-panning 的对照）、
> 债-184 / 债-185（本刀立的两笔活账）。
>
> 本文记**这一刀的形状、验收机位、读数与已知残余**；实现细节以源码文件头为准
> （`rgl/shaders/rtao.frag.slang` / `shader_registry_fullscreen.cppm::addAoEntry` /
> `render_graph_decorate.cppm::decorateRtaoAoInput`）。

## 0. 当前状态

- **已落地并验收**（2026-11-06）：门 `rtao.enabled` 默认 **false**，门关四枚截图锚逐位不变，
  门开零 VVL。代码与本文同批提交。
- **不翻任何默认**；出厂 GI 仍是静态探针烘焙，AO 仍是 SSAO。
- 两笔活账：**债-184**（AO 在出厂 GI 路径上按设计无效，待拍板是否乘 GI）· **债-185**
  （fragment 绑定号手抄、没有反射产物）。

## 1. 目标形态（最小、保消费者）

`ao` 是内建 deferred 图的全屏 `drawLight` / `state="ao"` pass，写 R8 `ao` 附件；消费者 =
`light.frag` 的 `aoTexLight`（`ao.in_lighting`）与 `ao_apply`。RTAO **不新增图 pass、不改附件
格式、不改消费者**：

- 新门 `rtao.enabled`（`configs/runtime.lua`，默认 **false**）。
- 门关 = 现有 SSAO SPV / 条目，逐位不变。
- 门开 = 同一个 `ao` pass 选 **RTAO fragment shader 变体**（`addAoEntry` 按门选 SPV），仍写
  同一 R8 `ao`；`ao.strength` / `in_lighting` 语义不变。
- 门开**蕴含** `rtgi.enabled`（要启动期那枚 TLAS）；不满足 = 启动期硬失败并点名缺哪一枚
  （`main_impl.cppm::rtaoTlasSlotOrThrow`）。
- 图侧唯一改动 = `decorateRtaoAoInput` 给 `ao` pass **末尾**追加一条 `gbuffer_normal` 的
  sampleRead（门开才调用；门关 = 图逐位不变）。排末尾的理由 = 下游装饰按「首个 sampleRead
  色附件」反查场景色。
- 射线：G-buffer 重建 P/N（`scene.slang::worldFromDepth` / `octDecode` 单一来源），余弦半球
  4 条射线/pixel，样本只依赖像素下标（整数哈希 + Cranley–Patterson 平移，**不读时钟、不用随机
  设备、不吃帧号** ⟹ 同输入逐位同、逐帧同图），世界空间短 `tMax`（接触 AO），`AO = 1 - hits/rays`。
- 三枚尺度系数全部 = 本值 × `SceneBounds.radius`（`readSsrParams().x`，与 SSR / 湿面同一颗球）：
  `kAoTRangeRadii = 0.0015` / `kAoLiftRadii = 0.003` / `kAoTMinFraction = 0.05`。
- TLAS 槽从 `RtgiBake::traceSlots()->tlas` 借（与 `rtgi_trace` 同源，不另建）；动态 refit 门
  `rtgi.dynamic_tlas` 开时自然吃到当帧 TLAS。
- 不做：接触阴影（要动直接光/CSM/阴影偏置，见债-178，另开）；不把 RTAO 并进 GI 链；不动
  `ao` 附件规格；不做去噪/时域/半分辨率（第一刀只取最小可用档）。

## 2. 验收机位（用户 2026-11-06 给，广告牌）

`camera.cppm` 的 `[camera_saved]`，fps 姿态，写进 staged `camera.lua`（**不用 `/camera` RPC**，
避开债-182）：

```text
mode = "fps"
position = { -0.146574, 0.053057, -0.062466 }
target   = {  0.118943, -0.093300, -0.023909 }
fovDegrees = 45.0000
```

**预期**：RTAO 开时，**广告牌下方**（牌面与地面/支撑之间的接触区）应该比 SSAO **稍微暗一点**，
且不应整幅压暗、不应在无遮挡平坦区出现 AO < 1。

## 3. 验收结果（2026-11-06，主 agent 亲验）

### 3.1 门禁与逐位性

- `just gates` 五步全绿；`just test` **1086/1086**（含本刀新增的装饰器用例）；`just test-gpu`
  **59/59**；`just checks --strict` 0 警告。
- **门关四枚截图锚各连跑两次逐位不变**（与改动前基线逐条相同）：
  `224096bdd848b3cf`（出厂）/ `d9a9a65a18127305`（RT 关）/ `a6244747a919ca85`（RT 关+门关三脚）/
  `3688f666d9b37aab`（再 + `strength=0`）。
- **门开**（`--set rtao.enabled=true`）：`just smoke` **PASS errors=0 warnings=0**。
- **蕴含关系**（`--set rtao.enabled=true --set rtgi.enabled=false`）：引擎非零退出（rc=1），日志
  点名「rtao.enabled=true 但拿不到 TLAS 堆槽——本门**蕴含** rtgi.enabled……」。

### 3.2 广告牌机位 A/B（直接回读 `ao` 附件）

为什么读附件而不读成片：见 §5 关键发现 A（出厂配置下 AO 对成片零贡献）。判据 = `POST /readback`
既有端点（`ao` / `gbuffer_position` / `gbuffer_normal`），分区按**世界法向 + 到遮挡体足迹的
世界距离**，不吃图像外观。

| 分区（世界几何） | n | SSAO | RTAO | RTAO−SSAO |
|---|---|---|---|---|
| 接触带（地面，遮挡体足迹 14 px 内） | 2479 | 0.9480 | **0.7266** | **−0.2214** |
| 开阔地面（足迹 40 px 外） | 576070 | 0.9911 | **0.9704** | −0.0207 |
| 立面板非接触区 | 38046 | 0.8825 | 0.8800 | −0.0025 |
| 全部地面 | 584550 | 0.9905 | 0.9676 | −0.0229 |

- ✅ **接触区更暗**（0.9480 → 0.7266）。
- ✅ **无遮挡平坦区 ≈ 1、没有整幅压暗**（开阔地面 0.9704；立面板两臂持平）。
- ⚠ 更细的「≤0.02 m 接触带」读数（子 agent 首轮扫的三档）：地面 0.9590 → **0.5897**（−0.3693）；
  立面板接触带 RTAO 反而**更亮** +0.06…+0.08 —— 那是 SSAO 文件头自己记的「前景轮廓外一圈
  AO 光晕」在 RTAO 下结构性消失，不是缺陷。两套分区口径（世界距离档 vs 像素膨胀档）同样指向
  「接触更暗、开阔不动」。

### 3.3 成本样本（不设绝对 ms 阈值，按目标帧率判）

`just cpu --arms no-vvl,rtao-on`（本机 AMD 8060S / RADV STRIX_HALO，1280×720，p50，VVL 关）：

| | SSAO（no-vvl） | RTAO（rtao-on） |
|---|---|---|
| `ao` pass GPU | **0.097 ms** | **2.319 ms**（子 agent 首轮 2.336） |
| frame p50 | 4.525 ms | 7.099 ms（+2.57；首轮 +2.50） |
| draws / vkcmd | 7035 / 21321 | 7035 / 21321（一条不差） |

两轮独立运行（子 agent 一轮 + 主 agent 复跑一轮）落在同一档：`ao` pass 2.32–2.34 ms、帧 +2.50–2.57 ms。

差集只有一行：同一条 pass、同一张附件、同一批消费者，换的只是条目里烘的 SPV。4 射线/像素的
RTAO 在本场景 ≈ 2.24 ms，与整个 `geometry` pass（2.30 ms）同量级。**是否可接受由目标帧率判**
（60 fps ⇒ 16.67 ms / 120 fps ⇒ 8.33 ms；换场景/机器必须重测）。

### 3.4 变异（每条：改了什么 → 什么红 → 还原后复测）

| 变异 | 接触地面 | 开阔地面 | 立面板非接触 | 开阔地面邻像素差 |
|---|---|---|---|---|
| 基线 | 0.7266 | 0.9704 | 0.8800 | 0.0159 |
| `kRayCount` 4→0 | **0.0000** | 0.0000 | 0.0000 | 0.0000 |
| `hits` 恒 0（仪器阳性对照） | 1.0000 | 1.0000 | 1.0000 | 0.0000 |
| 法向不走 `octDecode` | 0.7679 | **0.9496** | 0.8643 | **0.0243（+53%）** |
| 还原后复测 | 0.7266 | 0.9704 | 0.8800 | 0.0159 |

- 🔴 **变异 1 的失效方向和预期相反**：射线数 0 时 AO ≡ **0**（整幅压黑），不是恒 1——出口
  `1.0 - hits/kRayCount` 变成 0/0 = NaN，R8 unorm 落成 0。今天 `kRayCount` 是编译期常量 4、
  走不到，所以没为它加运行时分支（加了是死码）；但「零射线 = 无操作」**不是构造性保证**，
  加射线档/消融档时会踩（→ §4）。
- 变异 1b 是量具自身的阳性对照：AO 能取到恰为 1.0000 且噪声恰为 0 ⟹ 上面那些 0.97/0.73 是
  有意义的读数，不是回读链路坏了。
- 变异 2 红在两条判据上：开阔地面凭空多出自遮挡（0.9704→0.9496）、接触/开阔分离度缩水 25%、
  邻像素噪声 +53%。

### 3.5 新补的单元测试（子 agent 没写，主 agent 补）

`tests/test_render_graph.cppm` 新增 `decorateRtaoAoInput` 用例：锚点常量 `kAoState == kAoName`、
追加且**追加在末尾**、幂等（不产生第二条）、缺 `ao` pass → false 且不动图、缺 `gbuffer_normal`
→ false 且不动图、装饰后整图能编译。

变异验证（还原后 1086/1086 绿）：
- 删掉「缺 gbuffer_normal」早退 → 两条反向断言红；
- 把附录从 `push_back` 改成插首位 → 「追加在末尾」断言红。

### 3.6 手抄绑定号的实际失效形态（债-185 的证据）

把 C++ 的 `binding = 6` 改成 9（shader 仍声明 6）：`just build` 照过，门开启动期
`vkCreateShadersEXT` 报 `VUID-VkShaderCreateInfoEXT-flags-11292`（`no mapping for [Set 0,
Binding 6, variable "normalTex"]`），引擎非零退出。**不是静默读错槽**，但也不是构建期红。

## 4. 已知风险 / 下一刀

- **债-185**：fragment 绑定号（6 = gbuffer_normal / 7 = TLAS）是手抄，fragment 侧没有反射产物。
  现状兜底 = 启动期 `vkCreateShadersEXT` 响亮失败（§3.6 实测）。
- **零射线方向是压黑不是放行**（§3.4 变异 1）：做射线档消融时要先处理 0 分母。
- **4 射线二值命中 = 可见度只有 5 档**（0 / .25 / .5 / .75 / 1），开阔地面邻像素差 0.0159
  （≈4 LSB）。第一刀刻意不带空域去噪、不做时域（样本不吃帧号 ⟹ 逐帧同图）。
- **三枚尺度系数是在这一个机位、这一个场景上扫出来的**（一次三档扫描选 0.0015，读数写在
  `rtao.frag.slang` 常量注释里）。换 worldScale 比例照旧成立，换内容（如大平面无起伏地面）
  最优值会挪；目前没有配置旋钮。
- **债-184**：AO 在出厂 GI 路径上按设计不生效（见 §5-A）。RTAO 开门 **同时要**
  `scene.ao.in_lighting = false` 才看得见效果；是否改成「AO 乘 GI」待用户拍板。
- 生命周期：RTAO 条目必须**先于烘焙析构**（同 `RtgiRealtime` 生命周期契约），或在配置上要求
  `rtgi.enabled` 常驻。
- 后续可选：半分辨率 + 联合双边（若 4 ray 的噪声/成本不够）；时域去噪；接触阴影（债-178）
  单独开。

## 5. 关键发现

### A. AO 在出厂 GI 路径上按设计完全不生效（既有设计后果，不是本刀引入）

**实测**（主 agent 亲跑）：出厂 `rtgi.enabled=true` 下 `--set scene:ao.strength=0` 与
`--set scene:ao.strength=1.0` **两枚截图都恰等于出厂锚 `224096bd…`**（逐位相同）；
`--set scene:ao.in_lighting=false` 则改 **16.59%** 像素。

**机制**：`light.frag` 在 `rtgiGridReady()` 真时把 `iblDiffuseWeight` 置 0（天空已计进 GI），
而 `in_lighting=true` 的 AO 只乘 IBL 漫反射那一项 ⟹ 乘零。所以：

- 出厂每帧白算一遍 SSAO（0.097 ms）；
- RTAO 只开 `rtao.enabled` 不配合 `ao.in_lighting=false` 会白花 2.336 ms 而画面零变化。

记录 → **债-184**。要不要让 AO 乘 GI（双计风险）**待用户拍板**。

### B. 交付场景不在真实米制下 —— 「0.5 米」会整幅压黑

`/readback` 实测：`SceneBounds.radius = 1.176`；可见几何 bbox 0.43×0.05×0.44；相机到可见几何
p50 = 0.105；逐像素世界步长 1.2e-4；广告牌高 ≈ 0.033。glTF 原始包围球半径 116.26 按 worldScale
缩过 ⟹ **1 世界单位 ≈ 30 m**。写死 0.5「米」= 场景半径的 43% ⟹ 开阔地面可见度 mean = 0.0117
（整幅压黑）。改法 = 三枚系数全部乘 `SceneBounds.radius`（§1）。

### C. 「靠 TMin 地板、不沿法向抬原点」被实机否掉

`tMax = 0.0015·R` 固定、只换抬升量：开阔地面命中数/4 = **0.859（抬升 0）→ 0.186（0.003）
→ 0.061（0.010）**；同三档接触带 = 1.292 → 1.105 → 0.555。开阔地面上那些命中**几乎全是
自遮挡**（深度反解出的 P 落在 TLAS 表面的那一侧），真正的接触遮挡留得住。抬升量 > 远界是
**有意的**（它是自遮挡偏置，不是距离）。`rtao.frag.slang` 文件头原写的旧结论已就地改准。
