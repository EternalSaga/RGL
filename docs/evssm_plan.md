# EVSSM 软阴影（批 11.6）——调研与实施计划

状态：**现行**（2026-10-02 立；批 11.6 spike 载体）。路线裁决见
`docs/archive/hfts_izb_plan.md` §4.3「路线改道」：远场软影目标 = EVSSM，HFTS 降级
backlog，经典 PCSS（批 11.5，`af5811a` 冻结）= 零内存 fallback。

## 0. 动机（用户实感 → 调研 → 定案，全链路）

1. 街景路灯机位实看：IZB 硬影「全程非常清晰但不符合画质预期」——缺物理半影
   （太阳角直径 0.53° → 半影全宽 = Δz × 0.0093，3m 杆顶 ≈ 2.8cm）。
2. 首反应批 11.5 经典 PCSS（poisson blocker 搜索 + 变半径加权 PCF）全套建成，
   门关红线实证后**冻结**——Filament（本地 `/home/robin/program/filament`）
   现场核实给出更优答案。
3. Filament 事实链（本机核到，非二手）：
   - `Options.h:688` `ShadowType::PCSS` 注释 = "EVSM with soft shadows and
     contact hardening"——**经典 PCSS 已被官方重写替换**；
   - 重写提交 = 2026-07 `4dcdb4034c` "implements EVSSM (a.k.a. PCSS with EVSM)"；
   - `ShadowMapManager.cpp:73` `PCSS_MIP_LEVELS 8`、`:1402` 格式 =
     `elvsm ? RGBA16F : RG16F`、`:220` 正交光 `projectionParam = f − n`；
   - 作业面四件：`filament/src/materials/evsm/vsmMipmap.mat`（指数矩专用
     降采样——硬件 blit 会算错 EVSM 矩）、`shaders/src/surface_depth_main.fs`
     （深度 pass 写指数矩）、`shaders/src/surface_shadowing.fs`
     `ShadowSample_EVSSM`（O(1) mip blocker 搜索 + 半影估计 + LOD quincunx）、
     `ShadowMapManager.cpp`（动态 maxSearchRadius / 参数打包）。

## 1. EVSSM 原理四步（对照 Filament 实测读，11.6a 已核完）

1. **矩写入**（`surface_depth_main.fs: computeDepthMomentsVSM`）：
   `z = exp(c·depth)` → 矩 = `(z, z², −1/z, 1/z²)` 写 RGBA16F；
   **解析方差** `+c²·z²·¼(dFdx²+dFdy²)`（用屏幕导数把纹素内深度斜率折进二阶矩，
   VSM 抗 acne 的正解，替代 bias）；`min(·, MAX_MOMENT)` 防溢出；centroid 防 MSAA。
2. **指数 c**（`computeDynamicVsmExponent`）：PCSS/EVSSM 路 = **固定 5.5**——
   fp16 上限 `exp(2c) ≤ 65504` 与安全下限双约束直给，无动态项。
3. **mip 生成**（`vsmMipmap.mat`）：**自定义 2×2 box filter texelFetch**——GPU
   硬件 bilinear 精度不够（矩对插值精度极敏感），矩的平均 = 合法 EVSM 粗 mip；
   clear 值 = **far 面深度的最大矩**（不是 0！Chebyshev 快路 `depth ≤ m1 → 全亮` 依赖）。
4. **O(1) blocker 搜索 + 半影 + 滤波**（`surface_shadowing.fs`）：搜索半径（世界）
   = 光源半径 × 深度 → `searchLod = log2(texels)` → **一次** textureLod 读矩 →
   指数解码 `zBlocker`；`pureGeometricRatio = (zRecv−zBlocker)×投影参数×ratioScale`
   过 **soft clamp**（`max+1−exp(−(r−max))`）；滤波 = `idealLod=log2(半影宽)`
   硬件 mip 当高斯核 + quincunx 5 抽头（1 抽头 −0.86 补偿 / 9 抽头 +旋转噪声）。
   Chebyshev 上界 + LBR + 动态方差地板（`ε·(w²)` 链式导出）在 `evaluateEVSM`。

## 2. 分轴质量对比（裁决依据，勿再重推）

| 轴 | EVSSM | HFTS(Division) | IZB(已建成) | CSM-PCF(现行) | 经典PCSS(冻结) |
|---|---|---|---|---|---|
| 半影平滑+接触硬化 | ✅ mip 免费宽核 | ✅ | ❌ 零半影 | ❌ 均匀糊 | ✅ |
| 软影 GPU 成本 | ✅ O(1)+5 抽头 | ❌ 贵 1.4–1.7×PCSS | 中 | 低 | 中（24 采样） |
| 细杆锐影 | ❌ **mip 稀释亚纹素遮挡体** | ⚠️ 中 | ✅ 实测独有 4705px | ❌ | ⚠️ 搜索漏检 |
| 光漏/精度 | ⚠️ EVSM 祖传（ELVSM+LBR+动态方差缓解） | ⚠️ | ✅ | ✅ | ✅ |
| 地形 height field 自影 | ❌ | ✅✅ | ❌ | ❌ | ❌ |

结论：EVSSM ≈ HFTS 的**只有软影三轴**；细杆轴 EVSSM 反而弱于两者 →
**IZB（近场细影）+ EVSSM（远场软影）**组合成立（= HFTS 混合本意的等价实现）。

## 3. 三只拦路虎（我们侧特有，Filament 作业抄不到；11.6a/b 已核实两处）

1. **图集布局硬伤 → 改动面已列**：现 = 2048² 单 2D 纹理 2×2 分块
   （`render_graph.cppm` kShadowMapName/Format/Size 契约组，格式已是字符串常量
   `"d32_sfloat"`）；mip 降采样会**跨级联块混合 = 级联互染**，必须转
   sampler2DArray（4×1024² 层 + 8 mip）。有利因素：**阴影段本来就是 4 个独立
   pass**（每级一个，tile viewport）→ array 化 = 每 pass 改 attach 第 c 层，
   拓扑不动。改动点：① RT 缓存 depthOffscreen 建法 → colorOffscreen
   RGBA16F+depth 附件对 + array + mipLevels=8；② 图装饰 shadow pass RT 装配
   （color+depth 双附件）；③ 执行器（vkrenderer）RT 装配；④ descriptor heap
   对 sampled 2D array image 的支持（**未核实，剩余最大项**）；⑤ shadow.slang
   `Texture2D→Texture2DArray` + `readShadowAtlas` 契约退役（EVSSM 变体内）。
   **IZB 已核不吃亏**：izb_create 深度源 = 场景深度图（D32，与 SSAO 共用
   depthSampleSlot），非 shadow map——格式切换零影响。**heap 支持已核**：
   descriptor heap 走 imageView 透传（env cubemap 走同条路进 heap 有先例），
   硬编码点 = RT 缓存 view 创建（`render_target_cache.cppm:161/178` e2D）+
   mip_gen e2D——改动为常规加 kind，非 heap 工程项目。
2. **深度 pass 改矩写入**：现 shadow.frag 空壳 depth-only → EVSSM frag 写
   `computeDepthMomentsVSM` 到 RGBA16F color 附件（depth 附件保留做 depth test/
   early-Z）；**clear 语义 = far 面最大矩**（非 0，Chebyshev 快路依赖）——RT 缓存
   clear 路径要支持 float 色值；mip 生成 = 每级一个 box-filter pass 进图
   （线性图可容纳，32 pass 上界，light pass 前）。
3. **RADV iGPU 带宽账（未测 = 11.6c）**：2048² RGBA16F = 32MB（现 D32 16MB）+
   mip 链 +33% + 每帧 8 级矩生成。本机 = Raphael 核显共享带宽，Phase 9
   CPU-bound 结论帮不上。探针 = 临时 pass 分配同规格 array + 每帧全链降采样，
   `frame_stats` 量帧增量；判据数值探针后拍板。

## 4. 批 11.6 spike 批次拆分（先小后大，全部门后）

- [x] 11.6a 作业细读补全（本文档 §1 公式表已入：矩写入/解析方差/c=5.5/
      box-filter mip/clear=最大矩/Chebyshev+LBR）。
- [x] 11.6b 图集 array 化改动面清单（本文档 §3.1 五点；IZB 深度源已核 =
      场景深度不受影响；**剩余未核 = descriptor heap 对 sampled 2D array 的支持**）。
- [x] 11.6c **带宽探针**（2026-10-02 实测收口，数据如下）。

### 11.6c 实测数据（RADV STRIX_HALO / 8060S，150 帧 compute-only，探针 = /tmp/opencode/evssm_probe.{slang,cpp} 一次性件不入库）

| 负载（4×1024²，链=8 mip box） | 吞吐 | 逐帧 fence |
|---|---|---|
| EVSSM 全链（矩写 33.5MB + 降采样链，计 ~89MB 名义流量） | **0.387 ms/帧** | 0.456 ms |
| 矩写 only | 0.056 ms | 0.097 ms |
| D32 等量写基线（R32F 16.8MB） | 0.049 ms | 0.089 ms |

**判据结论：带宽放行**——EVSSM 全链净增 ≈ +0.34 ms/帧，Phase 9 GPU 余量
3.1 ms 吃 ~11%。**诚实注脚**：① 名义 601 GB/s 超 LPDDR5X 物理规格 → 纯写被
缓存/压缩吸收，绝对 GB/s 不可作 DRAM 账，**只有相对比较可信**；② 探针机 =
8060S（Strix Halo，用户已确认；三机轮换常态，跨机数字先复测再比——AGENTS
「机器不著书」纪律）；Raphael（带宽低档）线性外推 ×2–3 ≈ 0.7–1.1 ms 仍在余量内，
跨机复测列入实施批（同 Phase 9 §11 遗留合并做）。
**新顾虑 = CPU 侧**：8 mip × 4 层 ≈ 28–32 额外 dispatch/pass，本项目
CPU-bound（record 7.03 ms）——实施批必量录制增量，必要时合批（单次 dispatch
循环多 mip 或用 subpass 式层级打包）。
- [x] 11.6d-1/2 **实施落地**（`a2892ad` 骨架 + `d9859c6` 全链接线，C 方案，全门后）：
      EvssmShadow 模块（矩图 2048²×8mip RGBA16F 全程 GENERAL）+ 两 compute
      （moments_from_depth / 逐级 box 降采样）+ shadow.slang `-DEVSSM_SOFT` 变体
      （Filament O(1) 搜索 + ELVSM + quincunx 直抄，适配差异三处见其头注）+
      binding 15/16 heap bake + fallback 零矩兜底。验收：门关逐位；阳性锚点①管线活
      （off→on 3.04% 变暗主导）②参数敏感（IZB 关后 sun 10× 砖墙影边肉眼软化）；
      VVL 零报。**v1 边界三条**（遗留见 §6）：仅 deferred（forward sandwich 未接，
      门开=warn-once 走 fallback）；IZB 同开硬影乘法主导（近/远混接送给 11.6e）；
      quincunx 5 抽头边缘毛刺（噪声质量 = v2 调优项，Filament 用 IG noise 同款形态）。
- [ ] 11.6d 观感三版对比（同机位 llm_debug 截图）：经典 PCSS（解冻 11.5 门）/
      EVSSM 最小可用版 / 现行 PCF——多模态读图 + 半影宽度闭式测量
      （Δz×0.0093 锚，测量基建 = 11.5 计划中的 imgqa 判据，届时补建）。
- [ ] 11.6 转正裁决：EVSSM 进默认路径 or 保持门后 or 回退经典 PCSS。

### 4.1 实施形态定案（2026-10-02，11.6d 权威路线）

**C 方案 = 矩由 compute 从 D32 阴影图派生**，Filament 阵型（光栅直写矩 +
sampler2DArray + RT 缓存改造）推迟为后续优化：

- shadow pass **零改动**（depth-only D32 图集原样，正交深度本就线性）；
  矩 = 图外 compute（IZB 同类编舞，dispatch 基建/槽位/转换全部有先例）：
  ① moments_from_depth（读 D32 各 tile → 写 RGBA16F mip0，Filament 同款
  `z=exp(c·(2d−1))` 矩组 + far 像素=最大矩天然成立，无需特判 clear）
  ② 7 级 per-tile box 降采样（探针已证 tile 边界对齐、dispatch z=tile 即可，
  不跨块互染）；
- 矩图 = 2048² RGBA16F mipLevels=8 单纹理（非 array——per-tile 手动 mip 链，
  采样端 textureLod + 块内 0.5 texel inset）；
- 消费 = shadow.slang 新变体 `-DEVSSM_SOFT`（O(1) mip 搜索 + soft clamp +
  quincunx 5 抽头，Filament 公式直抄）；变体组合 = forward×3 + light×{base,izb}×EVSSM
  （rgl_shader_defined2 已备）；
- scene data 新 EVSSM 块 32B @722048：参数 vec4（半坡 tan(θ/2) / 搜索半径 / 半影上限 /
  最大 mip）+ 常量 vec4 @722064（x = EVSM 指数 c，host kEvssmExponent 唯一权威源下发，
  生产/消费/fallback 三方同源）；配置
  门 = `configs/shadow.lua` 的 `mode = "evssm"`（与 `pcss` 档互斥），数值键**按档分立**
  = `evssm.sun_degrees` / `evssm.search_radius` / `evssm.max_penumbra`（不再与 pcss 共用一套，
  形状定案 → `docs/shadow_routes_plan.md` §2）；
- 代价 = 比 Filament 融合式多一遍 D32 读 + 矩写（探针估 ~+0.1 ms），换掉的
  是 RT 缓存/graph/executor 三大件零改动 + 门关红线构造性保证不新增暴露面。

**机器注脚更新**：探针机 8060S STRIX_HALO 已由用户确认（三机轮换常态，
AGENTS 已定「机器不著书」纪律）；Raphael/NVIDIA 跨机复测仍列遗留。

## 5. 红线与纪律

- 门关逐位 = 老红线（批 11.5 已把「门关 = 选原版 SPV 变体」机制建成，
  EVSSM 变体走同一路；教训入册：**变体分支必须各自完整持有源文本，
  语义等价的汇合重构也破逐位**——`af5811a` commit message）。
- 每步 commit 绿树（just test/test-gpu/checks）；测试纪律 → skill
  rgl-test-discipline；截图/读图/回归 → skill rgl-verify。
- 阶段 2（IZB 性能）与本批解耦，不互为前置。

## 6. 已知遗留（未排期，登记勿丢）

- 11.5 冻结件未写测试（fallback 定位，转正时补：半影宽度闭式 + swim 扩展）。
- ~~源树 configs 测试态改动待处置~~ → 已转正（`c05b2bd`：variant=deferred、
  izb_shadow=true、pcss_* 四键默认关）。本条是当时现场：这些键批 N6b 起迁
  `configs/shadow.lua`（`izb` / `pcss.*`，形状 → `docs/shadow_routes_plan.md` §2）。
- **EVSSM v1 边界三条**（`d9859c6` 落地时记；① fallback 语义已于 2026-10-02 修复更正）：
  ① forward 路 sandwich 未接（消费点在 geometry pass，门开 = warn-once 不构造、采样读
  fallback = **far 面最大矩全亮**——初版零矩是恒暗方向、已修，见git:调试历史 2026-10-02）；
  ② IZB 同开 = 硬影乘法主导，「IZB 近场细影 + EVSSM 远场软影」的距离混接未做
  （= 11.6e 主题，混接带公式 + 与 shadowFar 淡出的关系一并设计）；
  ③ quincunx 5 抽头边缘毛刺（哈希旋转角噪声），Filament 有 IG noise / −0.86 单抽头 /
  9 抽头三档可换——转正前观感调优项。
- **热开热关 = 设计无路径**（2026-10-02 核实收口）：diagnostics.lua 不在 hot_reload
  监视清单（只盯 scene/camera/log_level）、RPC `/param` 只写参数页、面板无勾——门仅
  启动期生效；若将来要热切需变体 rebake + EvssmShadow 析构时序一起设计，勿误测。
- **显存账**：矩图 RGBA16F 2048²×8 mip ≈ **44.7 MB**（mip 链 ×4/3）+ 9 heap 槽 +
  1×1 far 矩 fallback ≈ 4B。转正评审计入。
- **switch 影响域判据未跑**：imgqa switch 绑 shadow_rig 场景件（本机缺 manifest）；
  EVSSM 影响域 ≈ 全接收面、piece 归因增益有限——门关零影响红线 + 生效域阳性
  （off→on 18.16% 变）+ 确定性已覆盖其核心诉求，转正前如需再补 rig。

## 6.1 收尾验证记录（2026-10-02，本机 = 8060S STRIX_HALO，跨机先复测）

- **多帧长跑**：headless（无 llm_debug）EVSSM×IZB 双开 45s 连续跑帧（CPU 采样实证
  ~56% 占核），0 error 0 warning，SIGTERM 干净退出（残留进程按 pgrep 纪律清理）。
- **swim×EVSSM**（imgqa `swim --evssm`，izb_rig ladder dx=0.06）：EVSSM 单开失配
  5/63714、双开 0/63595，均 PASS——mip 搜索跳 lod 无世界游动。
- **确定性**：同配置两独立进程（修复版 vs 双源重构版）截图**逐字节一致**；
  门关基线多轮逐位。
- **单测**：`tests/test_evssm_math.cppm` 6 用例 + 变异双向验红（删快路 2 红 /
  min→max 1 红）；`just test` 150 全过。
- **CPU 录制增量未测**：EVSSM sandwich = 8 dispatch/帧（1 moments + 7 mip），
  本项目 CPU-bound——转正裁决前跑 profiler 对比（frame/record zone 增量）。

## 6.2 成本与画质实测（2026-10-04 清偿 §6.1 两条"未测"；本机 8060S STRIX_HALO / Mesa 26.2.3）

**成本**（deferred + 4 级阴影 + IZB，1280×720 headless，bistro，150 帧窗；主 agent 独立跑复核）：

| 项 | CSM（现行默认） | + EVSSM | 增量 |
|---|---|---|---|
| `gpu.frame` | 10.94 ms | 11.37 ms | **+0.43 ms** |
| `cpu.record` | 27.03 ms | 27.25 ms | **+0.22 ms**（§6.1 欠的"录制增量"这条到此清偿） |
| `draw.count` / `vkcmd.count` | 6942 / 21035 | 6942 / 21035 | **零增量**（sandwich 是图外 compute，不减 draw） |
| 显存（`vma[first_frame]`） | 2972.66 MiB | 3015.35 MiB | **+42.69 MiB** |

> **⚠️ 勘误（本文件 :173）**：显存账原记"≈ **44.7 MB**"，实测 **42.69 MiB**，与闭式解
> `2048² × 8B × 4/3 = 42.67 MiB` 吻合到块粒度（42.69）。旧值把 mip 链系数算错（32 MiB × 4/3
> = 42.67 不是 44.7）。另记一条**观测面教训**：这个数此前**无法从日志实测**——`logMemoryStats`
> 只在 startup 调用，而 `EvssmShadow` 是**首帧懒构造**（`evssmPreFrame`，`vkrenderer_passrec.cppm:595`）
> ⟹ `vma[startup]` 恒不含它（实测开/关 `shadow_evssm` 的 startup 统计**逐字节相同**）。
> 已补 `vma[first_frame]` 测点（`Renderer::logFirstFrameMemory`）。**任何"懒构造资源"的显存
> 都不能拿 startup 统计当数**。

**画质（本轮最重要、且与预期相反的一条）**：EVSSM 在现行实现下**没有把阴影变软，而是把阴影变弱**。
两条互相独立的判据（参照 = `shadow_pass=false`，izb off 隔离滤波轴）：

| 变体 | 影覆盖（变暗 >8 LSB） | 平均变暗 | 过渡带 / 深本影 比 |
|---|---|---|---|
| CSM（现行） | **8.70%** | 66.94 LSB | **0.521** |
| PCSS | 7.06% | 80.05 LSB | 0.212 |
| EVSSM | **6.76%** | 82.73 LSB | **0.163** |

「带/核比」= 过渡带像素 / 深本影像元，**越小 = 边缘越硬**。EVSSM 该值**低于 CSM 3.2 倍**
⟹ 它的边缘比 CSM **更硬**，同时影覆盖**少 22%**。即：**EVSSM 卖的那一件事（远场软影）没交付，
代价是阴影面积缩水**。（worker 的独立判据「半影宽度 / 本影占比」同向：本影占比反升、
半影宽度 CSM 反而最宽。）

**这条不构成裁决**（转正与否是用户 + 主 agent 的画质决策，且顶在 2026-09-29 的拍板上），
但它把 §6.1 之后"EVSSM 转正"的**举证责任反转**了：在解释清楚"为什么远场软影反而更硬"
（候选：矩指数 5.5 / mip 搜索 lod 选择 / 消费端 `shadow.slang:313` 的 `EVSSM_SOFT` 分支实际退化）
之前，**数字不支持转正，也不支持"门后当备选"**。→ `docs/还债总账.md` 债-17。

## 6.3 生效性机制结论（2026-10-09 主 agent 实测；本机 8060S STRIX_HALO / Mesa 26.2.3）

> **EVSSM 生效（构造 + 改画面 + 零 error），但它改的不是「软」——半影机制实测近乎恒等。**
>
> | 臂 | 影覆盖 | 平均变暗 | 过渡带/深本影 |
> |---|---|---|---|
> | CSM（现行） | 9.72% | 51.5 LSB | 1.021 |
> | EVSSM 默认参数 | 5.87% | 74.5 LSB | 0.185 |
> | EVSSM 太阳 5°（物理值 ×9.4） | 6.00% | 71.6 | 0.229 |
> | EVSSM 太阳 **0°**（半影恒 0） | 5.87% | 74.6 | 0.184 |
> | EVSSM 搜索/半影上限 16/32→64/64 | 与默认臂**逐位相同** | | |
>
> 太阳角 0° 与 0.53° 全图只差 **1245 / 921600 像素**（>8LSB 仅 105 像素）⟹ 半影项不承重。
>
> **成因（2026-10-09 三实验归因，全文 → `shadow_routes_plan.md` §4.2；本小节早先那版**
> 「零方差 ⟹ 只交付接触影」的闭式结论**方向是错的，已删**——`chebyshevUpperBound` 返回的是**受光量**，
> 零方差时 `pMax → ε/(ε+1) ≈ 0` 落在 LBR 之下 = **判全暗**，症状本该是「过度投影 + 刀锐边缘」，
> 可实测覆盖率反而**低于** CSM ⟹ 丢影另有主因）。真因 = **矩的滤波 footprint 跨深度断崖被污染**，
> 同一个根给出两个相反失效——污染抬 μ ⟹ 快路 `depth <= moments.x` 判全亮 = **漏光**（丢 40% 影，
> 读图确认全部贴在剪影/细碎结构上）；污染抬 Var ⟹ Cantelli 值塌到 0 = **痤疮**（去快路变异实测
> 覆盖 16.92%、整片朝光屋顶糊影）。**快路是数学必需的**（只有前两阶矩时，接收面落在 footprint
> 均值之前，`P(z ≥ d)` 没有上界），所以修法不是改快路，是**让 footprint 别跨断崖**。
> 另一半：单抽头实验（5 抽头塌成 1 个）读数与基线**逐位相同**且太阳角敏感度**恰好 0.000%**
> ⟹ **mip 链在出厂太阳角 0.53° 下从未启用**（`penumbraTexels < 1` ⟹ `targetLod = 0`），
> 唯一的「半影」效果只是抽头半径 ⟹ 核不张开，补方差内容无从生效。
>
> **`shadow.slang` 的 `EVSSM_SOFT` 头注里有一条前提不成立**：「解析方差不加——矩在 compute 侧
> 生成无导数可用」。compute 读邻 texel 做中心差分就是解析方差，Filament 用屏幕导数只是它的便利
> 形式。**但这条修正不指向修法**：单抽头实验证明核根本没张开（mip 链从不参与），补方差内容
> 无从生效 ⟹ 它降级成 G3（把方差地板从魔法数 `ε·pw²` 换成几何量），**不是主修**。
> 修法排期与判据都在 `shadow_routes_plan.md` §5（G1 一致性闸门 / G2 核下限 / G3 地板几何化），
> 本文件不重述。
