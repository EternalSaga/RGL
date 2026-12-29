# Intel Arc Pro B50 1080P 60 FPS 性能优化方案

> 目标设备：`gentoo-9950x` 上的 Intel Arc Pro B50（BMG G21，16 Xe2 / 16 RTU，Mesa anv 26.3.1）。
> 目标场景：`bistro-inner`（`qa/configs/bistro_inner/`，1920×1080，`render_scale = 1.0`，`rtgi_di = true`，`emissive_fixture_lights = true`）。
> 性能目标：**原生 1080P 60 FPS（`gpu.frame <= 16.67 ms`）**。
> 原则：**先做数学等价降计算量，再做硬件缓存与数据布局对齐友好；不靠削画质/调糊参数凑帧率。**

## 1. 基线与阶段实测（2026-12-27，B50 @ 1920×1080）

| 阶段 | `gpu.frame` p50 | `rtgi_di_final` | `restir_init` | `rtgi_di_initial` | `rtao` | 备注 |
|---|---:|---:|---:|---:|---:|---|
| 初始基线（`ssp=16`） | 102.35 ms (9.8 FPS) | 69.89 ms | 11.38 ms | 3.55 ms | 2.85 ms | `FORCE_NO_OPAQUE` 逼出硬件 RT |
| 批 1：TLAS 掩码快路径 + BLAS 压缩（`ssp=16`） | 58.53 ms (17.1 FPS) | 28.99 ms | 10.72 ms | 2.51 ms | 2.50 ms | BLAS `161.84 → 62.73 MiB (-61.2%)` |
| 批 1 对照（`ssp=4`） | 39.45 ms (25.4 FPS) | 8.44 ms | 10.97 ms | 2.74 ms | 2.77 ms | 时域真均值下画质等价 |
| 批 2：`restir_init` 死灯短路 + 18→9 次 3D 采样 + 去重访存（`ssp=16`） | 56.69 ms (17.6 FPS) | 28.50 ms | 9.52 ms | 2.48 ms | 2.46 ms | 画面 `p50=85.0 / p95=178.8` 零漂移 |
| 批 2 对照（`ssp=4`） | **37.95 ms (26.3 FPS)** | **8.29 ms** | **9.77 ms** | **2.69 ms** | **2.72 ms** | 距离 16.67 ms 仍需压掉 **~21.3 ms** |

## 2. 硬件预算与瓶颈拆解

B50 硬件 RT 有效吞吐实测约 **1.15 Grays/s**（3320 万条早停射线 = 28.5 ms）。要进入 16.67 ms 预算，整帧必须按以下四块逐一消解：

| 块 | 当前耗时（`ssp=4`） | 目标预算 | 核心矛盾 |
|---|---:|---:|---|
| A. `restir_init` | 9.77 ms | 3.5–4.5 ms | 非相干命中面 MIP-0 纹理瀑布循环 + 寄存器溢出 + 射线发散 |
| B. 隐形损耗（blit / barrier / 空跑 pass） | ~9.0 ms | 2.5–3.5 ms | 帧末多趟历史 blit 拷贝、85 附件过严 barrier、空跑 `point_shadow` 与室内 CSM |
| C. `rtgi_di_*` 全链 | ~12.0 ms | 4.5–5.5 ms | `di_final` 全屏等量射线、4 张高宽表面历史贴图带宽、`di_initial` 全灯 GGX 循环 |
| D. `rtao` + 光栅/后处理 | ~7.2 ms | 3.5–4.5 ms | `rtao` 未走早停/降频且与实时 GI 语义重叠；光栅/延迟本身健康（3.5 ms） |
| **合计** | **37.95 ms** | **14.0–18.0 ms** | **原生 1080P 55–71 FPS** |

## 3. 分阶段优化路线（按 ROI 排序）

### Phase A：深挖 `restir_init`（9.77 ms → ~4.0 ms）
1. **非 MASK 命中面改采粗 mip（治 L1/L2 缓存击穿与走样）**：
   - `kdx/shaders/restir_init.comp.slang` 当前对 207 万次非相干命中全部用 `NonUniformResourceIndex` 读 MIP-0 的 `baseColor` 与 `ORM`（跨 201 张 2K/4K 纹理），严重打穿 B50 L2 缓存并引入 MIP-0 走样。
   - 仅 MASK 材质保留 MIP-0 做 alpha-test；非 MASK 漫反射反弹改按粗 mip 采样（将纹理工作集压进 L2），同时合并 `rtgiHitUv` 与 `rtgiHitNormal` 避免二次读 `g_instances[idx]`。
2. **拆分/压低 `restir_init` 寄存器占用与 EU 驻留率**：
   - 检查 `RestirInitLightVisibility::occluded` 与主循环两套 16 轮 `RayQuery` 并存于同一 mega-kernel 导致的 Xe2 寄存器溢出（可用 `INTEL_DEBUG=cs` 或编译期分支特化验证）；当场景无命中面直接光时走无次级阴影射线特化变体。
3. **射线相干性排布（可选）**：
   - 对半分辨率 tile 内射线方向按法向/象限排序或采用更紧的 workgroup 尺寸（如 8×4 / 16×2 适配 Xe2 SIMD16/32），提升 BVH 节点缓存命中。

### Phase B：消除 ~9 ms 隐形损耗（blit / barrier / 空跑 pass）
1. **DI 接管点光时跳过冗余 `point_shadow` pass（立省 ~0.59 ms）**：
   - `rtgi_di = true` 时前向点光数组已被置零，`point_shadow` 全屏 pass 仍在空跑并写无消费可见度缓冲；在图编译器层结构性剪除该 pass。
2. **帧末历史拷贝改双缓冲 ping-pong 句柄轮换**：
   - 目前 `rtgi_di_commit_out`、`rtgi_denoise_commit` 等每帧做多张全/半分辨率图像 `vkCmdBlitImage` / `vkCmdCopyImage`；改为奇偶帧索引轮换（零拷贝），消除显存带宽浪费与额外布局转换 barrier。
3. **审查 85 附件图上的 barrier 气泡与室内空跑 CSM（~1.34 ms）**：
   - 梳理 `shadow1..3` 在 `sun_intensity == 0` 场景下的跳过门控；检查 compute-to-compute / render-pass 之间的过宽 stage mask，减少 Intel ANV 管线冲刷。

### Phase C：`rtgi_di_*` 数学等价降算与带宽压缩（~12.0 ms → ~5.0 ms）
1. **半影自适应 / 1–2 SPP 时域分层软影（`rtgi_di_final`：8.29 ms → ~3.0 ms）**：
   - 保持无偏期望：非半影区（全亮或全暗）无需每像素追多条射线；或采用 1–2 SPP 黄金比例时域分层 + 轻量化空间引导，利用已修好的 `historyLen` 真均值爬坡快速收敛。
2. **压缩 DI 表面历史带宽（`rtgi_di_temporal` / `rtgi_di_spatial`）**：
   - 目前读 4 张表面历史贴图（`g_histSurf0..3`），按实际消费字段打包压缩（法线 oct16 + viewDepth + 紧凑材质字段），将显存带宽减半。
3. **`rtgi_di_initial` 轻量化候选与灯表剪枝**：
   - 对 18 盏灯先做球体范围（`dist >= range`）与背面（`dot(N, L) <= 0`）快速剔除，跳过不必要的完整 GGX BRDF 计算。

### Phase D：`rtao` 硬件快路径与数据布局微调（~2.72 ms → <1.0 ms）
1. `kdx/shaders/rtao.frag.slang` 射线启用 `RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH`，并评估在实时 ReSTIR GI 开启时的半分辨率/合并方案。
2. 全链路复核 `GpuLight` / `RtgiInstanceRecord` / `RtgiProbeGridColor` 的结构体对齐（16B/64B cacheline 边界）与热冷字段分离。

## 3.5 另一条 profile：全光栅低档的瓶颈是 `transparent`（2026-12-29 实测）

上面 §1–§3 的账单全部属于 **ReSTIR 默认档**（`rtgi_di = true`）。另一条候选交付 profile
`di_producer="raster" + gi_producer="ssgi" + ao_producer="gtao" + point_shadows=off`
（**零逐帧 RT**）在 B50 上的账单完全不同：

| pass | 1080p | 720p | 1080/720 |
|---|---:|---:|---:|
| `transparent` | **9.846** | 6.489 | 1.517 |
| `light` | 4.046 | 1.797 | 2.252 |
| `geometry` | 2.231 | 1.553 | 1.437 |
| `ssgi_trace` | 1.596 | 0.712 | 2.242 |
| `gpu.frame` | **19.912（50.2 FPS）** | 11.619（86 FPS） | 1.714 |

720p 四项分解（基线 6.489 ms）：**点光循环（17 盏自发光灯具）3.67–3.85 ms（59%）** +
**镜面探针场 8 角点三线性 0.53–0.68 ms** + **`specular_field.slang` 同址 `InterlockedAdd` 0.320 ms**
（去掉后图逐字节不变）+ **地板 ≈1.82 ms**（496 个透明 draw 的固定成本 + 材质贴图 / `transmission_color`
/ CSM / GI SH9）。修法候选按代价排序与未测项 → 债-231（`docs/还债总账.md`），读数 →
`docs/近期实测数据.md` §3。

⚠ 口径：`transparent` / `geometry` 的 1080/720 比只有 1.5 / 1.4（远低于面积比 2.25）⟹ 这两个
pass 含分辨率弱相关的固定成本，**720p 上调好不等于 1080p 达标**，一切结论按 1080p 取数。

## 4. 验收口径
- 每个 Phase 单独提交，必过 `just build`、`just test`、`just rtgi-gate-on`。
- B50 @ 1920×1080 单实例 profiler（`diagnostics:profiler=60`）实测前后逐 pass 对比，同时核对 Rec.709 `p50 / p95 / 纯白% / 纯黑%` 与第 64 帧截图目检无画质退化。
