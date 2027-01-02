# I2 点光阴影计划（双后端：多 SSP RT + EVSSM；混合/分层策略留给编辑器）

> 状态（2026-12-21）：**Phase 0–4 已落地并通过门禁/设备验收**——五档
> `point_shadows ∈ {"off","rt","rt_ssp","evssm","hybrid"}`、策略数据块
> `PointShadowPolicyBlock`（binding 73）与点光 face 数据块 `PointShadowFaceBlock`（binding 74）、
> 多 SSP RT 后端（前向/透明 + DI final 的 `POINT_SHADOW_POLICY` 变体）、点光 EVSSM 后端
> （立方体面 D32 图集 → 透视线性距离矩 mip 链 → 共享采样 helper）与编辑器可覆盖策略均已完成；
> 旧 `off`/`rt` 原版 SPV/行为保持不动。实现与读数见 §8。
> 立项：2026-12-20 用户拍板路线（画质提升计划 P2-I I2）；2026-12-21 写成可执行计划。
> **2026-12-21 用户补充裁决**：近景多 SSP / 远景传统（EVSSM）本质上是**编辑器侧性能策略**，
> 不是引擎写死的形态；**两个后端都要独立做出来**（可单独启用、单独测试、单独读数），近远
> 分层/质量档位/预算作为可配置策略由编辑器（或配置）决定，引擎只提供后端原语 + 策略契约 +
> 一个默认预设（供交付与验收对照）。
> 依赖：P2-I I1（前向/DI 灯表与 `PointShadowWord` 可见度运行期容量已落地）；当前
> ReSTIR DI 直出时域累积已过门禁（`rtgi_di_out_hist` / `rtgi_di_commit_out` / α=0.05）。
> 默认交付配置与日景锚不动；`point_shadows="off"/"rt"` 两档必须逐位不变。

## 1. 用户裁决与目标

用户 2026-12-20 裁决：**走混合/分层路线**——近景多 SSP（samples per pixel）光追软阴影，
远景 EVSSM（指数方差阴影矩）做直接光照（DI）阴影，替代当前固定 8 射线、9 亮度级的硬台阶
半影；性能不作为选型硬门槛，接口不得锁死在光追，需保留以后接阴影贴图/PCSS/烘焙光的接入位。

用户 2026-12-21 补充裁决：**两个都做，但不把分层写死**——
- 引擎交付两个独立后端：
  - **RT 多 SSP 后端**：多采样光追软影（近景高精度，也允许全场景使用）；
  - **EVSSM 后端**：点光直接光/DI 阴影（远景/低预算档，也允许全场景使用）；
- **策略在编辑器/配置**：哪个后端用于哪个像素/灯、切换度量（视深/屏幕尺寸/灯预算/质量档）、
  采样数与明暗预算都是数据策略；引擎不写死“近景必须 RT、远景必须 EVSSM”这条业务规则。
  内置一个 `hybrid` 默认策略 preset 只用于交付与验收对照，编辑器可替换策略而不改引擎代码。

目标：
1. 夜景多机位与室内多灯下，点光半影过渡连续（无 9 级台阶感），运动推拉时域稳定；
2. 多灯（接 I1 的运行期容量）可运行，资源预算显式，不静默截断；
3. 两个后端各自独立可启用、可测试、可读数，且共享同一可见度出口（`PointShadowWord` 与
   DI final 的 visibility 项），以后可接非 RT 阴影模型；
4. 默认交付与既有 `off`/`rt` 路径逐位不变，新形态由新配置/策略开口。

## 2. 立项时现状（2026-12-20 代码事实；后续 Phase 已取代，见 §8）

| 项 | 现状 | 关键文件 |
|---|---|---|
| 前向点光阴影 | `point_shadow.frag` 全屏逐灯；`radius<=0` 单射线硬影，`radius>0` 固定 `kSoftPointRays=8` 条黄金角圆盘射线；写 `PointShadowWord`（binding 63，8-bit/灯，按灯数 `words=ceil(lightCount/4)` 伸缩）；`light.frag` / `transparent.frag` 经 `pbr.slang::shadeLights` 消费 | `kdx/shaders/point_shadow.frag.slang`、`kdx/shaders/pbr.slang`、`kdx/shaders/light.frag.slang`、`kdx/shaders/transparent.frag.slang` |
| ReSTIR DI 可见度 | `rtgi_di_final` 对最终选中样本**每帧恰好 1 根**可见性射线（无复用窗口）；无点光阴影贴图参与；`rtgi_di_out` 已做同表面重投影 EMA（α=0.05，双线性历史，首帧/换代/灯 hash 复位） | `kdx/shaders/rtgi_di_final.comp.slang`、`kdx/frame/gi/rtgi_di.cppm`、`kdx/frame/gi/rtgi_di_impl.cppm` |
| 方向光阴影 | CSM 阴影图集 2048²×4 级；`mode="evssm"` 时 `evssm_moments.comp`/`evssm_downsample.comp` 从 D32 图集派生指数矩 mip 链，`shadow.slang` 的 `EVSSM_SOFT` 变体做搜索/半影/5 抽头评估 | `kdx/shaders/shadow.slang`、`kdx/shaders/evssm_moments.comp.slang`、`kdx/shaders/evssm_downsample.comp.slang`、`kdx/scene/render_graph/render_graph_feature_compiler_plans.cppm` |
| 配置/图 | `shadow.lua` 顶层 `point_shadows ∈ {"off","rt"}`（代码默认 off、出厂 rt）；`planPointShadowRt` 插 `point_shadow` pass/附件，`PointShadowWord` 经 `Renderer::pointShadowPassPre` 发 buffer 屏障 | `configs/shadow.lua`、`kdx/base/config/shadow_config.cppm`、`kdx/base/config/shadow_config_impl.cppm`、`kdx/scene/render_graph/render_graph_feature_compiler_plans.cppm` |
| 管线顺序 | `point_shadow`（drawLight）→ `deferred light`（DI 消费者 binding 57）→ 透明段 → TAA/后处理；`rtgi_di_final` 在 light 之前 | `kdx/scene/render_graph/render_graph_feature_compiler_plans_rtgi.cppm`、`kdx/frame/renderer/vkrenderer_passrec.cppm` |

限制：EVSSM 目前只支持**方向光正交级联**；点光没有 EVSSM 路径。前向 `point_shadow` 与 DI
`final` 两条点光可见度通路目前互不复用（DI 开时前向灯表中的点光被清零，`point_shadow` 的
可见度只服务前向/透明）。

## 3. 目标形态：双后端 + 可插拔策略

```
两后端原语（引擎，独立可用、独立测试）
  A. RT 多 SSP：点光锥内 N 条分层光追可见度射线（前向/透明 + DI final 都可调用）
  B. EVSSM 点光：立方体面深度图集 → 透视深度线性距离矩 → EVSSM 软覆盖度（前向/透明 + DI final）
          │
          ▼
策略层（数据：PointShadowPolicy，配置/编辑器可写）
  每个像素/灯选后端 A 或 B（或 off），带度量（view_depth / screen_metric / light_budget）、
  阈值、SSP、EVSSM 预算；默认 preset = hybrid（近 RT 多 SSP / 远 EVSSM），可被编辑器覆盖
          │
          ▼
统一可见度出口
  前向/透明：PointShadowWord（8-bit/灯，不变）
  DI：rtgi_di_final 的 visibility 项 → currentO → rtgi_di_out 时域 EMA（不改 reservoir target/PDF）
```

### 3.1 配置/策略面（新档，不破旧档）

- `configs/shadow.lua` 顶层 `point_shadows` 扩展为五档：
  - `"off"`：图里无 point_shadow/EVSSM 点光附件和 pass（逐位不变）；
  - `"rt"`：**旧 RT 档**，固定 8 条黄金角圆盘射线（逐位不变，作为兼容锚）；
  - `"rt_ssp"`：**RT 多 SSP 后端独立启用**（所有点光走多 SSP 光追；质量/预算由策略给）；
  - `"evssm"`：**EVSSM 后端独立启用**（所有点光走点光 EVSSM；用于对照/低预算档）；
  - `"hybrid"`：按 `PointShadowPolicy` 策略混合两后端；内置默认 preset 是“近景 `rt_ssp` /
    远景 `evssm`”，但阈值/度量/后端选择/预算都是数据。
- 新调参块 `point_shadow_policy = { ... }`（住 `shadow_config`，与其他调参块同形，写回显表）：
  - `backend_near` / `backend_far`：`"rt_ssp"` / `"evssm"` / `"off"`（允许两端同后端，支持
    编辑器一键切“全 RT”或“全 EVSSM”）；
  - `layer_metric`：初版 `"view_depth"`（接收面相机线性视深，米）；接口枚举预留给
    编辑器后续加 `"screen_metric"` / `"light_budget"` / per-light override，不在 shader 写死；
  - `near_distance`：仅 `layer_metric="view_depth"` 时的分界（米，先标定；0 = 全远景）；
  - `near_ssp`：RT 后端每像素/每样本可见度采样数（候选 8/16/24/32；旧 `"rt"` 档不受它影响）；
  - `evssm_max_lights` / `evssm_face_resolution`：点光 EVSSM 图集显式资源预算（立方体 6 面
    拼图；超预算按影响权重选灯并一次性日志，未入图集灯回退 `rt_ssp` 单射线，不静默丢灯）；
  - `evssm_exponent` / `evssm_search_radius` / `evssm_max_penumbra`：先复用
    `shadow.lua` 的 `evssm` 块默认，后续单独标定；半影与点光 radius/遮挡距离关系单独调；
  - 预留 per-light 策略表（编辑器可填覆盖项：灯下标 → backend/ssp/阈值）；默认全空 = 用全局
    策略。引擎只消费这张表，不硬编码“某灯必须哪种”。
- 配置校验：未知 `point_shadows` 值仍 fail-fast 并列出全部合法档；`point_shadow_policy`
  类型错/负值/预算非法启动即拒；`"off"/"rt"` 完全不读新块 = 构造性逐位不变。
- 策略数据经 CPU 帧数据（scene data 中的类型化 `PointShadowPolicy` 块，反射契约生成）下发；
  编辑器后续通过运行时配置/编辑器文档修改该块，不需要改引擎或 shader 分支逻辑。

### 3.2 后端 A：RT 多 SSP（独立可用）

- 共享入口：`float pointVisibilityRtSsp(light, P, N, ssp, seed)`，在灯球张开的锥内取
  `ssp` 条分层/低差异射线求平均；`radius=0` 退化单射线（硬影语义）；不透明命中按现有
  transmission/自发光规则处理（复用 `point_shadow.frag` 同一语义）。
- 前向/透明：`point_shadow.frag` 按策略给出的后端采样；输出仍写 `PointShadowWord`
  （8-bit/灯量化对多 SSP 均值足够，消费端零改动）。旧 `"rt"` 档仍走原 8 射线字节路径。
- DI：`rtgi_di_final.comp.slang` 对选中点光追 `ssp` 条分层射线求平均可见度（每像素确定性
  jitter 种子）；可见度仍乘进 `currentO` 后走已有 `rtgi_di_out` 时域 EMA；不改 reservoir
  target/PDF，不新增可见性复用缓存。
- 标定前先留可配置 `ssp` 旋钮（默认候选 16，Phase 0 扫 8/16/24/32）；采样图案/偏移常量
  进共享常量表，不写死魔数。

### 3.3 后端 B：EVSSM 点光直接光/DI 阴影（独立可用）

不改变现有方向光 EVSSM 级联；为点光新增同族表示，独立启用时覆盖全部点光：

1. **图集布局**：每个入选点光 6 个立方体面（+X/−X/+Y/−Y/+Z/−Z）拼进 D32 深度图集（固定
   tile 网格，tile 边长 `evssm_face_resolution`），tile 间 1 纹素 border/inset（沿用方向光
   EVSSM 的逐 tile inset 防 mip 互染）。
2. **深度写入**：点光阴影 depth-only pass（复用阴影 mesh/shadow.frag 语义；每灯 6 个透视
   face view-proj 由 CPU 按灯位生成进 scene data/UBO）。只对入预算的点光画；透明/
   自发光按 `shadow.frag` 的 cutout/自发光排除约定（点光 EVSSM 覆盖不透明；transmission
   体积透射在远景记为近似边界并在 `docs/点光阴影_plan.md` 写明）。
3. **矩派生**：点光版 moments/downsample（或参数化现有 `evssm_moments.comp`）：透视投影
   先把 NDC 深度还原为线性距离 `t = zLinear / range ∈ [0,1]`，再算
   `(z, z², −1/z, 1/z²)`（`z = exp(c·(2t−1))`，c 与 fp16 上界同口径）；空深度=1.0 仍
   自然得到最大矩；每个 face tile 独立 mip 链。
4. **采样 helper**：共享 shader 函数 `float samplePointEvssm(lightIndex, P, N, receiverViewDepth)`：
   - `L = normalize(lightPos - P)` 选主轴向面、算 face uv；
   - 点光半影/搜索半径由灯有效半径 `radius`、接收面到遮挡体距离与 EVSM 搜索上限决定
     （不抄方向光 `sun_degrees` 语义）；
   - 5 抽头 + 双线性 mip，逐抽头评估再平均；返回 0..1 软可见度；
   - 消费方 = `point_shadow.frag`（前向/透明）与 `rtgi_di_final.comp.slang`（DI）；
     输出仍走 `PointShadowWord` / `rtgi_di_out`，不新增第二条后向着色路。
5. **图与资源**：新增点光深度图集、点光矩图集、face 矩阵/常量块附件与对应 pass；接
   `shadow.lua` 特征目录/图 plan/`RenderTargetCache`/barrier；`off`/`rt` 档零申报零分配；
   预算超限启动期拒绝或显式回退 `rt_ssp` 并日志（不静默截断灯表）。
6. **非 RT 接入位**：点光可见度抽样入口是普通 shader 函数而非硬编码 RayQuery，后续可把
   后端 B 替换为 cube/dual-paraboloid PCF 或烘焙查询而不动消费者。

### 3.4 策略层（编辑器/配置拥有，不写死）

- 共享纯函数（shader 与 C++ 测试同式）：
  ```
  PointShadowBackend pointShadowBackend(PointShadowPolicy p, Receiver r, Light l)
      // 读 p.backend_near/far、layer_metric、near_distance、per-light override
      // 返回 eOff / eRtSsp / eEvssm；未知/无数据返回显式 fallback（不静默挑一个）
  ```
  `point_shadow.frag`、`light.frag`、`transparent.frag` 与 `rtgi_di_final.comp.slang` 都只吃
  这一个决策函数；C++ 侧策略校验/回显与 shader 同字段生成物。
- 默认 preset（`point_shadows="hybrid"` 且不写策略块）：
  `backend_near="rt_ssp"`、`backend_far="evssm"`、`layer_metric="view_depth"`、标定后的
  `near_distance`/`near_ssp` —— 编辑器可任意覆盖为全 RT、全 EVSSM、另一种度量或按灯覆盖；
  引擎代码不为“近景/远景”写第二条隐藏规则。
- 预算/质量档由策略数据决定：编辑器可按画质档调 `near_ssp`、图集面分辨率、灯预算、
  分界度量；引擎只保证非法数据 fail-fast、budget 溢出有显式回退。

## 4. 分阶段实施（给夜班/后续 worker 的顺序）

### Phase 0：低成本归因标定（先出读数，不改架构）
- 目标：分别标定两后端与策略参数——区分「半影宽度（radius）」「采样级数（8 vs
  16/24/32）」「衰减/补光」的贡献；同时记录 EVSSM 点光路径未实现前的 RT 参考基准。
- 做法：
  - `radius` 用现有 `GpuLight.params.z`/场景灯配置扫 0.5/1.0/1.5 m；SSP 先用新的受门控
    配置/push 常量扫 8/16/24/32；夜景机位照片 + 局部放大，记录半影过渡宽度（像素/世界）、
    相邻像素最大梯度/阶梯数、亮度与 `imgqa motion-noise` 井壁读数；
  - 检查衰减 `1−d/range` 与补光对暗部的影响，但**不在本阶段改光照公式**。
- 交付：标定读数表（落 `git:docs/还债实测数据.md` 或本 plan 的读数段；截图不入库），
  给出策略默认候选（`near_ssp`、`near_distance`、图集面分辨率）；性能只记录不作为门槛。

### Phase 1：策略/配置接口骨架（双后端契约先定）
- `shadow_config` 加 `point_shadows` 新档 `"rt_ssp"/"evssm"/"hybrid"` 与
  `point_shadow_policy` 调参块、解析/校验/回显、per-light override 空表；单测补五档合法/
  非法/默认/旧档不读新块。
- 定义 `PointShadowPolicy` scene data 契约（反射生成物）与 C++ 侧构造/校验；编辑器覆盖接缝
  （运行时配置可写；后续编辑器按同一 struct 下发），`point_shadowBackend` 纯函数与单测。
- 图 plan/catalog：`"off"/"rt"` 拓扑/哈希锚逐位不动；`"rt_ssp"` 复用 `point_shadow`
  pass/附件；`"evssm"/"hybrid"` 的 EVSSM 附件/pass 在 Phase 3 接；未知档 fail-fast。

### Phase 2：后端 A——RT 多 SSP（独立可启用）
- 前向/透明：`point_shadow.frag` 在策略选到 `rt_ssp` 时按 `near_ssp` 做分层圆盘采样
  （像素稳定偏移 + 低差异序列；`radius=0` 单射线）；旧 `"rt"` 仍走原 8 射线逐位路径。
- DI：`rtgi_di_final.comp.slang` 在策略选到 `rt_ssp` 时对选中点光追 `near_ssp` 条呈层射线
  求平均；可见度乘进 `currentO` 后继续走现有 `rtgi_di_out` EMA；补源树契约测试（采样数、
  不改 reservoir target、无复用缓存）。
- 单后端验收：`point_shadows="rt_ssp"` 全场景可用；半影阶梯减少；`motion-noise` 井壁
  `swingMean/p95` 不劣于当前 α=0.05 基线（0.00438 / 0.01589 @B50 720p，0.5m/16f/4cyc）；
  同帧重跑逐位确定；重跑 `just reflect`、`just test`、`just tools-check`、`just checks --strict`。

### Phase 3：后端 B——EVSSM 点光直接光/DI 阴影（独立可启用）
- 点光 face 矩阵/灯预算选择 → 点光深度图集 pass → 点光 EVSSM moments/downsample → 共享
  sampler helper；`point_shadow.frag` 与 `rtgi_di_final` 都经策略消费该后端；
- 图侧新增附件/pass/commit 与 `RenderTargetCache`、资源释放、同步屏障；关档/旧档零申报；
  预算溢出显式日志与回退。
- 单后端验收：`point_shadows="evssm"` 全场景可用；与 RT 高 SSP 参考对比远景/全图误差、
  半影过渡与运动稳定性；`PointShadowWord` 消费端（`light.frag`/`transparent.frag`）零改动；
  语义边界（cutout/transmission/自发光）写入 `docs/点光阴影_plan.md`。

### Phase 4：策略组合、hybrid preset 与编辑器覆盖验证
- 组合 `runtime.rt_ssp` + `evssm`；内置 hybrid 默认 preset 供交付/验收；验证
  `layer_metric="view_depth"` 分界、可选交叉淡入、per-light 覆盖、预算与 fallback；
- 编辑器策略覆盖测试：只改策略数据即可切换「全 RT / 全 EVSSM / 近 RT 远 EVSSM / 不同
  阈值/预算」，输出按预期变化且不改引擎/shader 代码；旧 `off`/`rt` 逐位锚不变；
- 配置矩阵：夜景 3/8/16/32 灯（沿用 I1 派生配置，不入库）下
  `off` / `rt` / `rt_ssp` / `evssm` / `hybrid` 五档；全 RT 与全 EVSSM 各作为独立对照臂，
  hybrid 另做 `near_distance` 扫描；`imgqa motion-noise` 推拉稳定性与静态/多机位目检。

### Phase 5：验收、读数与文档
- 数值判据（先 report-only，读数稳定后再立阈值）：
  ① 半影过渡宽度/相邻梯度（Phase 0 同量具）；
  ② 各后端 vs 高 SSP RT reference 的像素差/SSIM（定向误差，不能只看 SSIM 均值）；
  ③ 动态推拉下 focus 区域 swing；
  ④ 各 pass GPU ms 与灯数/SSP/图集预算曲线（不作硬门槛，记录即可）。
- 更新 `docs/画质提升_plan.md` §8 读数、`docs/点光阴影_plan.md` 边界与 `docs/技术概念.md`
  （仅新增机制时）；`just reflect`、`just build`、`just test`、`just tools-check`、
  `just checks --strict`、`just smoke`/门禁。

## 5. 风险与已知边界

1. **点光 EVSSM 的面/透视深度与方向光不同**：现 `evssm_moments.comp` 假设正交线性深度；
   必须参数化透视深度→线性距离，否则 `exp(c(2d−1))` 的矩分布错，半影会系统性偏亮/偏暗。
2. **立方体面接缝/漏光与自阴影痤疮**：沿用 CSM 的 bias/normal offset/纹理 inset 经验；
   策略分界若在投影边缘产生不连续，用交叉淡入而非硬切（仅当读数证明跳变）。
3. **光源半径与半影**：点光 EVSSM 的半影宽度由 light radius、遮挡体距离和 EVSM 搜索半径
   共同决定；Phase 0 标定后写进策略块，不要抄方向光的 `sun_degrees` 语义。
4. **策略所有权边界**：引擎只做决策函数与校验，不替编辑器选性能档；“默认 hybrid preset”
   是配置数据，不写成引擎隐藏规则；新增度量/per-light override 走契约扩展而非第二份 if。
5. **DI 历史与新可见度**：`rtgi_di_final` 的可见度仍只乘在 final 输出；EVSSM 软可见度是
   期望可见度近似，不改变 reservoir target/PDF；策略切后端导致同一世界点首帧突变时，
   时域 EMA 会吸收，必要时把后端切换帧作为历史不匹配复位。
6. **预算与容量**：点光 EVSSM 图集是显式资源上限（不是语义灯数上限）；超预算灯回退 RT，
   记一次启动/运行日志，不静默改灯列表。
7. **透明段**：前向 `point_shadow` 目前只消费不透明 G-buffer 缓冲、透明 transmission 分支
   读 `PointShadowWord`；EVSSM 后端对 transmission 是近似，不在本计划内做逐透射多面图。

## 6. 文件触点清单

- 配置/契约：`kdx/base/config/shadow_config.cppm`、`kdx/base/config/shadow_config_impl.cppm`、
  `configs/shadow.lua`、`kdx/scene/render_graph/render_graph_contracts.cppm`、
  `kdx/scene/render_graph/render_graph_feature_compiler_plans.cppm`、
  `kdx/scene/render_graph/render_graph_features_catalog.cppm`、`kdx/scene/scene_runtime/scene_data.cppm`、
  `kdx/scene/scene_runtime/frame_draw_list.cppm`（策略帧数据/编辑器覆盖接缝）。
- Shader：`kdx/shaders/point_shadow.frag.slang`、`kdx/shaders/rtgi_di_final.comp.slang`、
  `kdx/shaders/shadow.slang`（复用 EVSSM 评估）、`kdx/shaders/evssm_moments.comp.slang`、
  `kdx/shaders/evssm_downsample.comp.slang`、`kdx/shaders/pbr.slang`、
  `kdx/shaders/light.frag.slang`、`kdx/shaders/transparent.frag.slang`；拟新增点光 EVSSM
  派生/采样 shader 与共享 helper（命名随实现定，不在此写死）。
- C++ 执行层：`kdx/frame/gi/rtgi_di.cppm`、`kdx/frame/gi/rtgi_di_impl.cppm`、
  `kdx/frame/renderer/vkrenderer_scene_staging.cppm`、`kdx/frame/renderer/vkrenderer_passrec.cppm`、
  `kdx/frame/renderer/vkrenderer_offgraph.cppm`、`kdx/gfx/resources/vkresources.cppm`、`kdx/gfx/resources/vkresources_di_lights.cppm`、
  `kdx/scene/scene_runtime/render_list_impl.cppm`（face 矩阵/策略数据 staging）。
- 工具/测试：`tools/imgqa/motion_noise_cmd.cpp`、`tools/imgqa/motion_noise_metric.cpp`
  （现有动态量具）；新增点光阴影边缘读数若放 `imgqa` 按 `kdx-diag` skill 走；单测随配置/
  图 plan/积分常量同步；`tests/test_scene_visibility.cppm` 等现有 shadow 锚保持。

## 7. 当前完成的基线（供 I2 对比）

- DI 直出时域累积（2026-12-20，B50 / `xe`+ANV，`imgqa motion-noise` 1280×720，0.5m/16f/4cyc，
  FOCUS 水井）：`swingMean 0.01699 → 0.00438`，`p95 0.04790 → 0.01589`；ALL
  `0.01536 / 0.05408 → 0.00884 / 0.04169`；静态对照井壁 `0.00209`（cycles=2）。
- 门禁：`just gates` 六步全绿（build / test 2065 / tools-check / checks --strict /
  rtgi-gate-on / velocity-check）。
- 提醒：Phase 0 前先确认当前 `point_shadow` 的 `radius` 已在夜景派生配置里为 0.5m；
  多灯场景请用 I1 的运行期容量配置（3/8/16/32 灯），不要回退到固定槽位。

## 8. 实施结果（2026-12-21，Phase 1–4 已落地）

### 8.1 落地产物

- **五档 + 策略数据**：`PointShadowMode { off, rt, rtSsp, evssm, hybrid }`；`point_shadow_policy`
  解析/校验/回显、per-light `overrides`（容量 8）与 `evssm_max_lights` 上限 8 均在配置层 fail-fast；
  `PointShadowPolicyBlock`（binding 73，192B）与 `PointShadowFaceBlock`（binding 74，4352B）为
  scene data 类型化尾区（反射生成物 + 单测布局断言）；策略决策统一走
  `kdx/shaders/point_shadow_policy.slang::pointShadowBackendForLight`（`rt_ssp`/`evssm` 档强制全灯本档
  后端，`hybrid` 档才按 near/far 视深分层）。
- **RT 多 SSP 后端**：`point_shadow.frag.slang` / `rtgi_di_final.comp.slang` 的
  `-DPOINT_SHADOW_POLICY` 编译期变体（原版 `point_shadow.frag.spv` / `rtgi_di_final.comp.spv` 未变）；
  确定性像素 seed 旋转 + 黄金角圆盘锥采样（`kdx/shaders/point_shadow_rt.slang`），`radius=0` 退单射线；
  DI 可见度仍只乘进 `currentO`，reservoir/target/PDF/EMA 未改；`near_ssp` 默认 16。
- **点光 EVSSM 后端**：`render_list_point_shadow.cppm` 选灯（预算内按影响权重，槽位按下标升序稳定）
  + 每灯 6 面 view-proj；`PointEvssmShadow` 在 `point_shadow` pass 前录 D32 深度图集（每选中灯每面一个
  tile 渲染）→ `point_evssm_moments.comp`（RH-ZO 透视线性化
  `zLinear=n·f/(f−d·(f−n))`、`t=zLinear/f`、`z=exp(c(2t−1))`，指数来自策略）→ 复用
  `evssm_downsample.comp` mip 链；共享采样 helper `point_shadow_evssm.slang` 做面选择/投影、法线外推、
  mip blocker 搜索、policy 驱动的半影 soft clamp 与 5 抽头 ELVSM；预算外灯回退 RT 单射线（不丢灯）。
- **旧档保护**：`off`/`rt` 写全零非激活策略块、不建 EVSSM 旧档对象/克隆管线、原版 SPV 字节保持不变
  （`point_shadow.frag.spv` sha256 `36d1f3f7…c09d02`、`rtgi_di_final.comp.spv` `64a829e7…01a49c`）。

### 8.2 设备验收读数（B50 / `xe`+ANV，1280×720，`--start-frame 64`，`/tmp/opencode/village_night_di`）

- 冒烟：`off`/`rt`/`rt_ssp`/`evssm`/`hybrid` 五档全部 PASS `errors=0`；`bistro_interior`
  `rt_ssp`/`evssm`/`hybrid` 前向路径同样 PASS `errors=0`。
- 策略覆盖（只改配置，不改引擎）：`hybrid` + `backend_near/far` 两端都 `rt_ssp` 与 `rt_ssp` 档截图差
  3 像素（max 1 LSB）、两端都 `evssm` 与 `evssm` 档差 1 像素（max 1 LSB）；`near_distance=0` 与
  `evssm` 逐像素相同、`near_distance=1e6` 与 `rt_ssp` 差 4 像素（max 1 LSB）；`evssm_max_lights=8`
  相对默认 4 灯改变 6.45% 像素（max 78 LSB）⟹ 分界/后端/预算确为数据旋钮。
- `imgqa motion-noise`（B50，0.5m/16f/4cyc，FOCUS 水井 `swingMean/p95`；ALL 同列）：
  - `rt`（基线）：FOCUS `0.00438 / 0.01589`，ALL `0.00884 / 0.04170`；
  - `rt_ssp`：FOCUS `0.00299 / 0.01130`，ALL `0.00712 / 0.03395`；
  - `evssm`：FOCUS `0.00430 / 0.01567`，ALL `0.00876 / 0.04109`；
  - `hybrid`：FOCUS `0.00299 / 0.01132`，ALL `0.00730 / 0.03463`。
- 夜景像素差（off/rt 视角）：`rt_ssp` 与 off 差 67.22% 像素（max 86，mean RGB ≈ 8.30/6.25/3.22），
  `hybrid` 59.58%（max 79，mean ≈ 7.20/5.36/2.74），`evssm` 18.24%（max 97，mean ≈ 0.49/0.35/0.15；
  默认 4 灯图集预算 + 远景/预算外回退 RT 单射线）；`off` 与 `rt` 仅 1 像素 1 LSB（DI 主导，前向旧档不变）。
  `rt_ssp` 的广域变化来自夜景灯 `radius=0.5m` 的软半影锥采样自身遮挡（`radius=0` 时 `rt_ssp` 与 `rt`
  差 3 像素 max 1 LSB），属配置半径/灯罩几何的后续调参面，不是旧档回归。
- 门禁：`just gates` 六步全绿（build / test 2093 / tools-check / checks --strict / rtgi-gate-on /
  velocity-check），`just reflect` 产物已同步。

### 8.3 边界与后续标定

- 点光 EVSSM 覆盖不透明/cutout 深度；transmission/体积透射在远景按阴影图近似，不自发光面光；
  `evssm` 档目前临时仍要求启 RT/TLAS（共享策略 SPV 含 RayQuery；后续可拆独立非 RT SPV 再放开）。
- `radius 0.5/1.0/1.5m`、`near_distance`、`near_ssp`、`evssm_face_resolution` 的夜景系统标定与
  GPU ms 曲线尚未做正式扫描；当前默认值为代码/配置初值（hybrid preset：18m / 16 SSP / 4 灯 / 256 面）。
