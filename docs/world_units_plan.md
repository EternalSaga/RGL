# 世界单位归一到米（1 引擎单位 = 1 m）

> 本文只回答：现状是什么、决定是什么、哪些东西会跟着变、怎么验收、逃生口在哪。
> 读数与推导现场 → 本文；批次账 → 执行时写进本文「执行记录」一节。

## 1. 实测事实（2026-11-17）

| 量 | 读数 | 备注 |
|---|---|---|
| glb 顶点包围盒 | 10860 × 11526 × 3193 | `POSITION` accessor 的 min/max 聚合 |
| glb 根节点 `BistroExterior` 自带 scale | **0.016** | 资产内部节点，改不了也不该改 |
| 节点缩放后的世界尺寸 | 174 × 184 × 51 | **这就是真实米**：与 Bistro 街区约 200 m 相符 |
| sidecar `asset.unitScale` | **0.01** | `assets/bistro_exterior.kdx.lua` |
| 运行时尺寸 | **1.74 × 1.84 × 0.51** | `SceneBounds.radius` 实测 **1.176** |
| 包围球反算 | 116.26 / 1.176 = **98.9** | ⟹ 1 世界单位 ≈ **100 m** |
| glb 自带相机节点高度 | 4.3（节点缩放后） | 街景相机 4.3 m，合理 |
| 我们配置的相机高度 | 0.04 ~ 0.06 | ×100 = 4~6 m，正好对上 |

`rtao.frag.slang` 的文件头已经记过这件事（「交付场景**不在真实米制下**」），它按广告牌高度估的是
「1 单位 ≈ 30 m」；本文按包围球比值取 **100 m**，两者量级一致、不精确到个位，但**都否掉**了
「1 单位 = 1 m」。

🔴 **三处口径互相矛盾**（这就是要收口的原因，不是洁癖）：

| 位置 | 注释宣称 | 微缩世界里的实际含义 |
|---|---|---|
| `rtgi_trace` / `restir_init` / `探针GI_*` 的 `tMin = 0.001` | 1 mm | **10 cm** |
| 自适应近平面下限 `0.05` | 5 cm | **5 m** |
| `kShadowDepthBiasWorld = 0.005854`「米」 | 5.854 mm | **58.5 cm** |
| `ao.frag kRadius = 0.5`「Bistro = 真实米」 | 0.5 m | **50 m**（SSAO 在出厂档本就不生效，所以没炸） |
| NRD hitDist 归一化 `a = 3 m` | 3 m | **300 m**（P1.5 用 `s = 0.01` 临时抵消） |

⚠ **本表是立项时的"病症"记录，不是现行状态**：§6 那一批已落地，五行里**四行的"实际含义"列已作废**
（tMin / 近平面下限 / `kShadowDepthBiasWorld` / `ao.kRadius` 现在都按注释的字面米数生效，
`hitDist` 的 `s` 也已回到 1.0）。留原表是因为它就是"为什么要做这批"的证据；查现行值看 §6.1。
另：审计时又抓到**同族的第 6 处**，比上面五行更隐蔽 —— `pack.mustL0Diag = 100` 的注释
"100 × 0.01 = 世界 1m" 里那个 0.01 是 `asset.unitScale`，而 `meshlet_pack` **根本不读它**
（只读 POSITION accessor、不套 node transform），且当时"1 世界单位"≈100 m —— 两个错叠在一起
刚好蒙出"1 m"。真正的换算只过 glb 根节点的 scale 0.016 ⟹ 口径是 **1.6 m**。全文 → §6.1 末两行。

## 2. 决定

1. **标准：1 引擎单位 = 1 米。** 所有世界长度常数、相机机位、距离分带、文档里的「米」都按这个读。
2. **逃生口 = 每个模型自己的 sidecar**：`assets/<model>.kdx.lua` 的 `asset.unitScale` **保留**，
   语义 = 「该模型资产单位 → 米」的修正；缺省 `1.0`（`applyUnitScale` 的恒等早退继续保留）。
   - 本场景 `unitScale` 改成 **`1.0`**（资产节点缩放后本来就是米）。
   - 别的模型若是厘米资产，写 `0.01` 即可，**不需要改引擎任何代码**。
   - 🔴 **不许**把 0.01 提成全局常数、也不许删掉 `unitScale` 这枚键——它是本决定唯一的逃生口。
   - ✅ 落地时补的两条**机器判据**（原本这两处只有注释，正是本项目第 4 条哲学要避免的形态）：
     ① 「不许提成全局常数」= `test_world_unit_scale` 扫五层源码、拒绝任何 `*unit*/*world*` +
     `scale` 命名且被赋 `0.01` 的全局声明；② 「逃生口仍可用」= 同文件把出厂 sidecar **真读真写**
     一份只改 `unitScale` 的副本，断言世界尺度比值**精确** 100 且微缩侧掉出米制区间。
     第②条顺带证明：`hitdist_meter_scale ↔ unitScale` 这对跨文件耦合**并非**"写不出断言"
     （§6.1 里我把话说错过一次，已按测试的实际覆盖更正）。
3. **不做**：不在这一批重做相对坐标/rebase；不改资产的 0.016 节点缩放；不动 denoiser 的像素域 /
   亮度域 / 帧数域参数（它们与世界尺度无关）。

## 3. 会跟着变的东西（执行时的审计清单）

> 方法：先 `grep` 全仓的世界长度量（`radius|distance|thickness|bias|offset|eps|tMin|tMax|near|far`），
> 逐个判定「它是米？是场景半径比例？还是像素/NDC/无量纲？」——**判定结果写进代码注释**，
> 再决定「留原值（现在含义变正确）」「×100（保持旧行为）」「重新标定」。

- `assets/bistro_exterior.kdx.lua`：`unitScale 0.01 → 1.0`；改正「厘米单位修正」那句注释；
  `asset.aabb` 与 `unitScale` 同为资产空间事实（`aabb` 不含 entity 变换）。
- `tests/test_asset_profile.cppm`：钉住的 sidecar 数值同步（含恒等早退用例）。
- 相机：`configs/camera.lua` 的 `position` / `target` / `fpsSpeed` / `frame_dolly` ×100；
  ⚠ `trackball.zoom` **不动**（无量纲比例，×100 = 每格滚轮 300%，一滚穿到相机背后）；
  `qa/` 与 `/tmp` 里的机位 manifest ×100（或写一个 `poseScale` 换算函数，只留一份）。
- 世界长度绝对常数逐个审：
  - `rtgi_trace` / `restir_init` / `探针追踪 pass` / `探针 GI 重定位` 的 `tMin = 0.001` ⟹ 现在是 1 mm，
    **必须重测自交**（太小会出黑点/漏光；必要时改回 1 cm 或改成场景半径比例）。
  - `tMax = 1000` ⟹ 现在是 1 km，覆盖 174 m 场景，保留。
  - `kShadowDepthBiasWorld` ⟹ 现在才是真的 5.854 mm；阴影级联跨度 ×100 后 NDC 偏置会小 100 倍，
    **必须重测痤疮**，必要时抬 bias 或收紧级联。
  - 阴影 `normalOffsetScale`、contact shadow 的半径/厚度、探针 GI（已删除） 体积与重定位阈值、
    `ao.frag` 的 `kRadius/kDepthBias`、任何 `kSkySqEps` 这类"平方距离"常数（×100²）。
  - `rtao` 的三枚半径系数本来就是 `SceneBounds.radius` 的比例 ⟹ 视觉应不变（这是它的设计）。
- `imgqa` 区域表/距离分带：核实结论 = 默认距离带是**每帧几何实算的三分位**（`tertileCuts`），
  随世界自动缩放，**不需要 ×100**；只有 `--band-thresholds a,b` 覆盖档才是米（本批未用）。
  改前/改后对账时把「带切点比值应恰为 100」当成独立交叉验证（比较器已实现）。
- 测试里钉住的世界长度期望值（源树锚 / 设备探针 / asset profile）。
- 文档：所有标「米」的读数重新实测并按新尺度改写（找不到实测出处的就地删，不抄旧数）。

## 4. 验收

1. **同一机位**（按 ×100 换算回去）出改前/改后图：`imgqa regions` 逐区域表（A/B/W/SP 四机位）+ 截图。
2. **每一处差异必须能归因**。原始任务书预期三处（阴影偏置 / tMin / 近平面），**实测后只剩一处**：
   阴影偏置 58.5 cm → 5.85 mm（影子更贴地，见 §6.3）。tMin 与近平面按**旧世界的物理值恢复**
   （10 cm / 5 m）——它们不是"预期差异"，而是**必须保持不变**的调参基准：留 1 mm / 5 cm 会让
   自交与深度精度把 GI 打平（读数见 §6.3）。归不到因的差异 = 漏了一个常数。
3. **不该变的必须不变**：denoiser 参数、曝光/tonemap、RTAO 的可见度读数（它是半径比例的）；
   对这几项给 SSIM ≥ 1 − 1e−6 或逐位。
4. `just reflect` → `just build` → `just test` → `just test-gpu` → `just gates` 全绿。
5. **加一条尺度正锚**（防止再被缩回去）：`tests/` 里断言出厂场景 `SceneBounds.radius` 落在
   合理米制区间（例如 50–500），而不是 1.176；源树锚钉住 sidecar `unitScale = 1.0`。
   这条判据的价值 = 下次有人把 0.01 写回去时**测试红**，而不是又靠人肉发现。

## 5. 逃生口与回退

- 整批 = 一个 commit（或一组可整体 revert 的 commit），出问题 `git revert` 回到微缩世界。
- sidecar 的 `unitScale` 保留 ⟹ 引擎按米制假设之后，仍可对**单个模型**做单位修正；
  但它不是"运行时切回旧世界"的开关——机位与常数必须成组回退。
- 如果执行中发现某处绝对常数无法判定（既不是米也不是比例），**停下来报告**，不要猜一个值。

## 6. 执行记录（2026-11-17 起，执行者 = worker 会话）

读数落盘目录 = `/home/robin/program/worldunits/`（`base/` 改前 · `after/` 改后 ·
`log/` 每臂启动日志与 rc 台账 `log/rc_base.txt`）；patch 落 `/tmp/opencode/worldunits/`。
基线四机位（人类确认的口径）：A `doorframe` / B `doorpanel` / W `wetground` /
SP `squarepatch`（= `/home/robin/program/nrd_run/poseW`，§6.1.0.20/22 量湿面方斑那台用户机位）。
位姿真相源 = `tools/imgqa/temporal_residual.h::kBistroCams` + 上面那份 poseW manifest；
本批按「只留一份换算」做了 `poses/{K}_{base,x100}/manifest.json`（脚本
`poses/gen_poses.py`，base = 原值、x100 = ×100），四机位 × 两臂（`delivery` 出厂尾关 /
`tail` 尾开 = `restir`+`denoise_shape`）× {静态 256+交付图, 自动档 dolly hops=5(11 行),
同阶梯地板臂 `--step 1e-11`}，dolly 表一律带 `--floor-json`。

### 6.1 常数审计表

判定三选一：**米**（留原值，含义随世界变正确）/ **场景半径比例·无量纲**（不动）/
**像素·NDC·角度**（不动）；另立一类 **源 glb 单位**（构建期，与运行时尺度无因果关系）。
逐条给判定与动作（完整 40 条同表落盘 `/home/robin/program/worldunits/audit_table.md`）：

| 位置 | 常数 | 判定 | 动作 |
|---|---|---|---|
| `assets/bistro_exterior.kdx.lua` | `asset.unitScale` | 资产单位→米 | **0.01 → 1.0**；改正"厘米单位修正"那句（实测：glb 根节点自带 scale 0.016，节点缩放后 174×184 m **已是米**，0.01 是把世界缩成 1:100 微缩）。语义改写 = **每模型的逃生口**，缺省 1.0 与恒等早退都保留 |
| `configs/runtime.lua` + `runtime_config.cppm` | `rtgi.denoise.hitdist_meter_scale` | 引擎单位/真实米 | **0.01 → 1.0**（两处成对改：`test_scene_config` 的「出厂 lua == 空配置」把配置值与成员默认钉成一侧改不动） |
| `configs/camera.lua` | `position`/`target`、`fps.speed`、`frame_dolly` 参考档 | 米 / 米每秒 / 米每帧 | **×100** |
| `configs/camera.lua` | `trackball.zoom` | **无量纲比例** | **不动**。⚠ 任务书把 `fpsSpeed`/`zoomSpeed` 并列写 ×100，**只有一半成立**：zoom 的消费点是 `radius×(1∓wheel·zoomSpeed)`，×100 = 每格滚轮 300% ⟹ 一滚穿到相机背后 |
| `configs/camera.lua` | `sensitivity`（两模式） | 角度 rad/px | 不动 |
| `configs/camera.lua` | `near 0.1` / `far 8000` | 米 | 不动（有 SceneBounds 时被自适应覆盖，出厂路径不读；归一后 0.1 m / 8 km 才有意义） |
| `kdx/frame/ecs/ecs_impl.cppm` | 自适应近平面下限 | 米 | **改成场景半径比例 0.043R（bistro = 5 m）**。旧世界 0.05 单位的物理值就是 5 m；先按"5 cm 本意"留 0.05 实测**深度精度掉 100 倍**（W 交付面 GI 的 dcr 0.0182→0.0021，−88%），恢复 5 m 后回到 0.0088、再配 tMin 10 cm 回到 0.0183 ⟹ **不是可选项**。比例化是为了不让半径 <5 m 的合成场景 near>far（`test_render_origin` 当场红） |
| tMin 族 **10 枚**（`rtgi_trace`/`restir_init`/`rtgi_probe`/`rtgi_probe_grid`/`rtgi_skynee`/`restir_resolve`×2/`探针追踪 pass`/`探针 GI 重定位`/`探针体积模块`） | `0.001 → 0.1` | 米 | **改成 0.1 m（10 cm）**。旧世界 `0.001 单位` 的物理值是 10 cm，而那一档的 GI 读数是调参基准；先按"1 mm 本意"留 0.001 实测**自交**：W 进尾前 dcr 0.020236→0.004809（−76%）、均值 −19%；回 1 cm 只回一半（0.008666），回 10 cm 才逐项回到基线（0.020058/0.018334，均值 −2.3%）⟹ **1 mm 在 174 m 场景的 float32 精度下挡不住自交**。权威裁决与推导 → `rtgi_probe.comp.slang::kProbeTMin` |
| `scene_data.cppm` | `kShadowDepthBiasWorld 0.0058543543` | 米 | 不动 ⟹ **验收差异源之一**。消费点除以**本帧**级 0 跨度 ⟹ 跨度 ×100 自动跟上（这正是债-150 搬到世界域的目的）；旧 = 58.5 cm、新 = 真 5.854 mm ⟹ 影子更贴地 |
| `scene_data.cppm` | `kShadowNormalOffsetScale 1.5` | 图集纹素数 | 不动。`texelSizes[c]` 每帧现算 ⟹ 物理外推随世界 **×100**，与上一条**反向**（一贴地一回撤）⟹ 归因时两条合起来看 |
| `scene_data.cppm` | `kShadowDepthBiasRefSpan 3.90290284` | 米（历史标定对） | 不动（只服务那条 `static_assert`） |
| `shadow.slang` `kShadowFarFadeK`；`scene_context` 的 `quantizeShadowDistance`/`cascadeSplitDistance` | — | 无量纲 / 相对算子 | 不动（后者由自适应 near/far 推，自动 ×100） |
| `rtao.frag` | `kAoTRangeRadii 0.0015`、`kAoLiftRadii 0.003`、`kAoTMinFraction 0.05` | 场景半径比例 | 不动 ⟹ **视觉应当不变**，本批给对账读数 |
| `ao.frag` | `kRadius 0.5`、`kDepthBias 0.03` | 米 | 值不动、**注释改正**（旧世界实际 50 m / 3 m；SSAO 出厂不生效所以从没炸过） |
| `qa/configs/{gi_ab,gi_gt_bistro,rtgi_night}` | `rtgi.grid.aabb` ±1.1626 / y −0.1 | 米 | **×100 → ±116.26 / −10.0**（对账：三轴跨度与格子比值恰 100.0000）。不 ×100 的失效形态 = 场景放大 100 倍而探针盒只罩 1/10000 体积，GI 只亮原点一小块且**无任何报错**。**2026-12-26 更新**：`configs/runtime.lua` 与 bistro QA 三档改为从 `asset.aabb` × 实体摆位自动推导（+1m padding；推导 AABB 时 res 按 1m 目标格距自动放大、16K 探针封顶并以配置 res 为地板，外景 16×8×16→36×11×39、室内 16×8×16→26×14×32）；上述显式档保留原值作合成/固定对照 |
| `qa/configs/{ao_gt,gi_gt,proc_scene,readback}` | `grid` ±3.5 等 | 米（合成场景自身尺度） | 不动——这四个 target 加载 `proc_*` 合成场景（地面 scale=24 = 24 m），与 bistro 无关 |
| `runtime.lua` ssr/wet 块 | `max_distance_radii 0.52`、`puddle_freq_radii 12.0` | 场景半径比例 | 不动 |
| 同上 | `thickness_px 12.0`、`bias_px 0.6` | 像素 | 不动。⚠ 核实"SSR 三枚都是半径比例"的说法：**只有 `maxDistance` 是**，另两枚是像素，三枚不同族 |
| `contact_shadow_{rt,ss}.frag` | `kContactRangeRadii/LiftRadii/ThicknessRadii/TMinFraction/FadeStart` | 半径比例 / 比例 | 不动（出厂 `contact_shadow="off"`） |
| 同上 | `kSkySqEps 1e-12` | 无量纲数值零判据 | 不动；**删掉注释里"≈0.3 mm"那种按微缩世界换算出来的假物理读数** |
| `探针 GI 重定位.maxOffsetSq`、`探针体积模块.kDistanceTruncationScale` | — | spacing 比例 | 不动（spacing 由 AABB 推，自动跟上） |
| 探针体积模块.cppm | `kShadowNormalBias 0.01→1.0`、`kNormalBias/kSurfaceBias 0.1→10.0`、`kShadowRayTMin 0.001→0.1` | 米 | **全部 ×100，保留旧物理行为**。旧物理值 = 1 m / 10 m / 10 m / 10 cm；本批没有 探针 GI（已删除） 判据臂（出厂 `旧 GI 来源选路键（已删除）="sh9"`），所以不借机"修正"成更物理的数——那会是无判据调参。接 探针 GI（已删除） 时按米制重标（判据 = 自阴影条纹 + 薄几何漏光） |
| `tools/imgqa/temporal_residual.h` | `kBistroCams` 六枚 position/target | 米 | **×100**（原值留行尾注释做溯源）。不 ×100 = 相机埋进放大 100 倍的场景里，**无报错**、只是取景不对 |
| `tools/imgqa/region_bands.{h,cpp}` | 距离带切点 | 数据驱动三分位 | **不动**——核实结论：区域表默认 `tertileCuts(本帧有效几何像素距离)`，**没有写死的 viewZ 阈值**，随世界自动缩；只有 `--band-thresholds a,b` 覆盖档才是米（本批没用覆盖档） |
| sidecar `pack.mustL0Diag` / `cmake/KdxMeshlets.cmake` / `meshlet_pack --must-l0-diag` / `shadow_proxy_probe.py --glb-scale` | `100` / `0.01` | **源 glb 单位** | 值不动、**注释与 help 全部改正**。pack 只读 POSITION accessor、不套 node transform、不认 `unitScale` ⟹ 与运行时尺度**无因果关系**（改 unitScale 不必重打包 184MB 产物）。物理口径实测 = `100 × 0.016 = 1.6 m`，旧注释"100 × 0.01 = 世界 1m"**两道都错**（① 错把 unitScale 当换算、pack 看不到它；② 那时"1 世界单位"≈100 m 不是 1 m），两个错叠一起刚好蒙出"1m" |
| 光源 | — | — | **无需重标定（本条与任务书预期不同）**：`configs/` 与 `qa/configs/` 全文 grep `lights =`/`range =` **零命中** ⟹ 出厂只有定向太阳（方向归一化 + 线性 intensity，无距离项）。另核实本仓点光是**线性衰减** `max(0, 1−dist/range)`（`pbr.slang`、`rtgi_di_light.slang`），**不是平方反比**，所以"世界 ×100 ⟹ 照度按 1/r² 掉"这条在本仓不成立 |
| 大气 / 雾 / 距离淡出 | — | — | 不适用：全仓无 fog/atmosphere 模块（`ssr_trace` 的 `singularityFade` 是尺度无关的朝相机淡出） |
| `configs/scene.lua` | `entities[]` | 实例缩放 | 不动——bistro 行本来就没写 scale，×100 的账全在 sidecar 一枚上，**不能两处各乘一半** |

测试侧：`test_asset_profile`（`unitScale` 0.01→1.0）、`test_scene_config`（三处默认 0.01→1.0，
并把退化成**恒真**的「合法档写 1.0」改由 0.25 那档证明读取通路）、`test_root_transform_absolute`
**不动**（那里的 0.01 是 `applyUnitScale` 的自变量，不是出厂值断言）；
新增 `tests/test_world_unit_scale.cppm` = 尺度正锚（sidecar 钉 1.0 + 资产 AABB 半跨度闭式解 ∈
[50,500] 且 ==92.20925 + **`hitdist_meter_scale ↔ unitScale` 跨文件对账** + 不许把 0.01 提成
全局常数）。§2 原本写「这条耦合没有机器判据」——**已被 §6 的测试推翻并闭环**。

### 6.2 改前 / 改后逐区域读数

（待 `after/` 采集完成后填。比较器 = 读数目录里的仓外脚本，它同时核对**距离带切点比值应当
恰为 100.0000**——三分位是按本帧几何实算的，这条是对"尺度确实整体 ×100 且没有别处偷偷缩"
的独立交叉验证。）

### 6.3 三个已知风险项的实测（2026-11-18，单变量）

#### ① 自交：1 mm 地板**是坏的**，10 cm 才是调参基准

W 机位静态、`pavement_wet/near`，同一配置/同一落帧，只改 `rtgi_trace::kTraceTMin` 与
`ecs_impl` 近平面下限：

| 臂 | fixed mean | fixed dcr | full mean | full dcr |
|---|---|---|---|---|
| base（旧世界，物理 10 cm / 5 m） | 1.2213 | **0.020236** | 1.2189 | **0.018198** |
| after v1（1 mm / 5 cm） | 0.9873 | 0.004809（−76%） | 0.9867 | 0.002074（−89%） |
| tMin 1 cm / 5 cm | 0.9794 | 0.008666（−57%） | 0.9781 | 0.003209（−82%） |
| tMin 1 cm / 近平面 5 m | 0.9795 | 0.008653 | 0.9775 | 0.008830 |
| **tMin 10 cm / 近平面 5 m** | 1.1926 | **0.020058（−0.9%）** | 1.1906 | **0.018334（+0.7%）** |

⟹ 10 cm / 5 m 把进尾前与交付面的 GI 逐项拉回基线（均值 −2.3%）；1 mm 的地板在 174 m 场景的
float32 顶点/重建精度下挡不住自交，**不是"更严格"，是失效**。W 交付外观对最终值：均值 −0.6%、
mean|Δ| 2.27（0–255 域）。

#### ② 深度精度：5 cm 近平面 = far/near 比 ×100，GI 变平

tMin 固定 1 cm，只把近平面下限从 5 cm 换回 5 m：交付面 `rtgi_diffuse_full` 的 dcr
**0.003209 → 0.008830（2.75×）**。最终值（10 cm / 5 m）与基线差 +0.7%。
近平面下限因此改成**场景半径比例 0.043R**（bistro = 5 m）——写死 5.0 会让半径 <5 m 的合成场景
`near > far`（`test_render_origin` 当场红），写回 0.05 则深度精度掉 100 倍。
想真正打开近平面（<5 m）需要 reversed-Z，那是另一批。

#### ③ 痤疮（shadow bias）：`kShadowDepthBiasWorld` 现在才是真 5.854 mm

旧世界 0.005854 单位 = **0.585 m** 世界偏置（影子被推开近 0.6 m）；归一到米后 = 5.854 mm。
这是本批**唯一一个预期会改变画面的常数**（tMin/近平面已按物理值恢复，不再算差异源）。
判据 = `imgqa shadow-grain`（专守「厂档不许吃掉真实影带 / 长痤疮」）+ A 机位交付面对照；
读数落 `log/grain_after.txt` / `log/compare_after.txt`（执行后填）。

#### ④ 一个附带发现：旧近平面的 5 m 裁掉了近处道具

A 机位（doorframe）改后 v1（5 cm 近平面）右下角多出一个**巨大的石柱**——它在旧图里被 5 m
近平面整根裁掉。恢复 5 m 后与旧图一致。这说明「打开近平面」不是免费的：它是**产品取舍**，
不是世界单位归一能顺手做的事（需要 reversed-Z + 近场道具的构图确认）。

### 6.4 原先"不敢判定"的那条：探针 GI（已删除） 偏置（已按 ×100 收口）

- `已删除的探针体积模块::kShadowNormalBias 0.01→1.0`、`kNormalBias/kSurfaceBias 0.1→10.0`、
  `kShadowRayTMin 0.001→0.1`。旧世界的物理值分别是 1 m / 10 m / 10 m / 10 cm；本批按**保留旧物理
  行为**统一 ×100。**不借机改成"更物理"的数**：探针 GI（已删除） 出厂关（`旧 GI 来源选路键（已删除）="sh9"`），本批没有 探针 GI（已删除）
  判据臂，改数就是无判据调参。接 探针 GI（已删除） 时按米制重标（判据 = 自阴影条纹 acne + 薄几何漏光）。
- 这条同时解释了 已删除的探针体积单测 里 `kShadowNormalBias < kNormalBias` 那条跨常数关系为什么
  仍然成立（1 < 10）；它原本是"数量级护栏"，不是物理定律，别把它当调参依据。

### 6.5 锚与验收线（本批是**有意**改画面）

- 本批唯一预期改变画面的常数 = 阴影偏置（58.5 cm → 5.854 mm）；tMin/近平面已按物理值恢复，
  W 机位交付外观与基线差 0.6%。因此 `just rtgi-gate-on` 的逐位锚 `a7f66306…` **会不命中**，
  这是预期的：按 Justfile 的口径，有意改画质要**连同三枚门关锚一起换代**并同步还债总账的锚声明块。
- **本批不换代**：残留（债-197）未归因前不把新图钉成基准；先量化：`just regress ab --start-frame 64`（同会话双构建，工作树 vs 改前 HEAD）+
  四机位逐区域表（`/home/robin/program/worldunits/log/compare_after.txt`）。确认差异只落在
  阴影/近场道具，不落在 GI/材质/曝光，再做锚换代；换代值写进 Justfile 与
  `docs/还债总账.md` 的锚声明块。
- `just smoke` 的曝光带若因阴影变化越界：先看 p50/p95 偏移量，再决定是重标带还是查漏常数；
  不许用 `--set` 把带降级成"只报不判"来绕过（Justfile 那条注释的原话）。

### 6.6 未归因的残留：A/B 竖直面 GI 暗 20–39%（债-197）

四机位×两臂的逐区域表（`/home/robin/program/worldunits/log/compare_final.txt`）：距离带切点比值
A 99.9995 / B/W/SP 100.0000（尺度确实整体 ×100）；W 交付外观 −0.6%、B +0.2%、A **−8.2%**。
A 的差异集中在**竖直、近/中**区域（`wall_mineral/near −39.2%`、`metal/mid −31.6%`、
`foliage/near −20.2%`），水平面（`pavement_dry/near` +9.5%）反向。

已排除（读数在 §6.3 与 `compare_final.txt`）：G-buffer 位置逐位 ×100、法线逐位相同、
tMin/近平面（v1 1 mm/5 cm → 终值 10 cm/5 m 只补回 13%）、尾（进尾前 `rtgi_fixed` 已同样暗）。
⟹ 剩下的是 **trace 本身**的尺度依赖（sky table 朝向 / 命中面 emissive / 时域历史），
下一步 = 单帧无时域 trace 对照 + `realtime=false` 静态烘焙对照。**登记为债-197，不当"已验收"**。
