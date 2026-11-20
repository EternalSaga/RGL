# 去噪尾对撞与旧刀重放（第二阶段计划）

> 状态：**现行**（2026-11-18：P2a/P2b/P3 已落地；P3 默认关、矩阵裁决 `extra=0`，下一步 = spec 空间滤波）。
> 🔴 **vendor NV NRD 路径（原 `rtgi.nrd_external` 门 + `RGL_NRD` 构建 + adapter / external /
> external_unpack 三条 pass 与 nrd_backend* 模块）已于 2026-11-20 用户拍板全删。** 本文里
> 提到「外部臂 / `nrd_external`」的段落全部是**删除前采集的历史读数与历史验收记录**，
> 不可复跑、不构成现行指令；现行合取里已无 `!nrd_external` 一项。
> 前置 = 世界单位归一到米（`docs/world_units_plan.md`）已就绪；P2 split/demod 已落地
> （`6b2fb2b1`/`d20e1150`），P3 confidence/mvZ 已落地（`d1a1f2d1`，默认关）。上阶段（P1/P1.5、方斑归因、K/M）→
> `docs/denoiser_completion_plan.md` §13/§14 与 `docs/nrd_shape_plan.md` §6.1.0.20–22。
>
> 本文只回答：对撞怎么量、先补哪些工具洞、旧刀按什么症状请回来、判据边界在哪。
> 读数与批次账写在执行时的 §执行记录。
>
> ⚠ **2026-11-19 交付默认（用户拍板）**：`rtgi.restir` / `rtgi.nrd_shape` / `rtgi.nrd_split_tail` /
> `rtgi.denoise.wet_spec_filter` 四枚转出厂 **true**（ReSTIR 分通道尾 + 湿面 spec 后置滤波）。
> 本文 §4/§8 里各刀的"门默认关"是**历史**（那几刀落地时的事实）；legacy 尾回退 = 四枚
> `--set` false（`rtgi.restir` / `rtgi.nrd_shape` / `rtgi.nrd_split_tail` /
> `rtgi.denoise.wet_spec_filter`；湿面门蕴含 split，不显式关 = 启动期拒启动）；
> 门关锚 `a8b65653` = `--set rtgi.restir=true --set rtgi.nrd_shape=true --set
> rtgi.nrd_split_tail=false --set rtgi.denoise.wet_spec_filter=false`（上一版 `93be0118…`）；
> legacy 锚 `68a09034` = `--set rtgi.nrd_shape=false --set rtgi.nrd_split_tail=false --set
> rtgi.denoise.wet_spec_filter=false`（上一版 `7dc038e7…`；都带 `--start-frame 64`）；
> 门开/出厂锚 = **`649ede97…`**（2026-11-20 近级 `shadow_lod_near=6`；上一版 `d4e53613…`
> = F10 相对深度门；再上一版 `4ec90dc1…`（单镜面估计器）/ `4f2c694c…` / `d540764a…`，见 §9.7
> 与台账的锚声明块）。
> 物理分支 `feat/physics-jolt` 已并入（merge `49e3976c`）。

## 1. 已定的判断（不要再翻案）

- **ReSTIR 不是第一嫌疑**：真 NRD 在同一份信号上干净；P1.5 把 hitDist 从退化档标定后，NRD 的输出
  变了 15–25× 地板，而湿面方斑的规则度/间距/强度在第三位小数以下不动 ⟹ **方斑也不是 hitDist**。
- **自研尾的差距是"我们的尾"，不是"信号"**：同一份输入交给 NRD 能干净 ⟹ 信息够。
- 下一步不是继续找 ReSTIR 的错，而是：**两条尾在同一套面具、同一把尺下对撞 → 归因到我们的哪一环
  → 按症状重放旧刀**。

## 2. 测量矩阵

### 2.1 四臂

| 臂 | 内容 | 用途 |
|---|---|---|
| N0 | 现自研尾（12/6、γ=2、`nrd_shape`） | 基线 |
| NRD | ~~`nrd_external`（真 NRD）~~ **vendor 路径 2026-11-20 已删除** | 上界参照（历史档） |
| NEW | P2+P3 接全后的自研尾 | 本阶段主角 |
| REF | NRD 的干净档（同 NRD，仅作目检/量级参照） | 不当"必须超过"的数值目标 |

### 2.2 场景 × 运动（每个组合都出四臂）

1. 静态收敛帧（落帧 256）。
2. 慢 dolly（自动 step）。
3. 快 dolly（自动 step ×4）。
4. **横向 truck（左右）**——用户原话"左右移动下最明显"，**现有工具没有横向档，必须先补**。
5. 用户湿面机位 + 方斑机位各一套（不是只跑 A/B）。

口径：**同一屏幕空间运动**（自动 step 随相机距离走；世界单位归一后自然 ×100，别用绝对米数抄旧值）。

### 2.3 指标（全部走 imgqa 现有算子 + region mask）

- 帧间 `lag_p50/p99`、`lagdiff`；
- 火点 `#>1/#>2/#>4`；
- 块 `std/mean`、`dcr_rms_p50`、`ssim`；
- **方斑规则度**（同一盒、同一把线性亮度→16 px 箱式模糊→沿 x 自相关）；
- 逐区域：`pavement_wet near/mid/far`、`pavement_dry`、`wall_mineral`、`doorframe/doorpanel`、
  `plaster_wall`；
- 每张表必须带：合同档（P1/P1.5/P2/P3）、mask、**同构建地板**（没有地板 = 读数不可判）。

## 3. 先补四个工具洞（不补则运动档归因做不了）

1. **motion 每行只采 `kMotionAttachment`** ⟹ `--attachments` 只喂静态采集；补进 motion 路径
   （否则运动档搭不出 ①②③④ 四级阶梯，无法回答"方斑在哪一级出现"）。
2. **`nrd_external` 图里没有 `rtgi_diffuse`**，而采集侧三枚必请求项不可覆盖 ⟹ 该臂静态采集 404；
   让 `requestedAttachments()` / `requiredAttachmentNames()` 吃 `--tiers`（上一批已记
   `denoiser_completion_plan.md` §14.5）。
3. **回读白名单缺 `rtgi_hitdist` 与 `rtgi_fixed2`** ⟹ 无法直接验证外部臂的 `.a`（hitDist）与
   自研臂的米制距离；补白名单（只加读回，不改图）。
4. **新增横向 motion（truck）**：左右平移，步长同样按屏幕空间自动档；与 dolly 共用阶梯/裁图/台账。

## 4. P2 / P3：把 `nrd_shape` 的合同接全

### P2 split + demod（自研尾也吃）

#### 先对齐口径（这一步最容易做错）

- **自研 ReSTIR 尾是"出射"口径**：`light.frag` 的 `readRtgiFinalBrdf()` 分支把
  `rtgi_diffuse_full` **直接加**（`restir_resolve` 写的是 `BRDF·radiance·visibility`，
  diffuse+specular 已合并）；**legacy 臂（`restir=false`）才是入射口径**，走 `rtgiDiffuse`
  （π 与 albedo/π 在那里乘）。P2 改的是 ReSTIR 臂 ⟹ **出口必须重建"出射"**，
  消费者不用改；若错误地重建"入射"，会双乘 albedo（金属面直接黑）。
- 外部臂的公式就是标准分解（rtgi_nrd_external_unpack.comp.slang）：
  `diffuseDemod = (O − S) / max(albedo·(1−metallic), eps)`、`specularDemod = S / max(F0, 0.01)`；
  重建 = `diffuseDemod · albedo·(1−metallic) + specularDemod · max(F0, 0.01)`。
  `restir_resolve` 的 `splitSpecular=1` 已经写出的就是 `diffuseDemod` 与 `specularDemod`
  （`diffuseO = Λ·L`，已除过材质），**不要在 pack 里再除一次**。
- `restir_resolve` 的 `g_out2` 在 `splitSpecular=0` 时存的是**二阶矩**（à-trous 的 variance
  来源）。自研尾的 à-trous 吃它 ⟹ **P2 不能只把 `g_out2` 换成 specular**，否则方差没了。
  需要**第三张输出**（或独立的 moments 附件）：
  - `g_out` = diffuseDemod，`g_out2` = specularDemod，`g_out3` = 现有二阶矩；
  - 外部臂不用 `g_out3`，`splitSpecular=0` 时 `g_out3` 不写（或写 0）——逐位不变由门控保证。

#### 两阶段，先做能判据的那一半

- **P2a（共享方差，材料出滤波器）**：resolve 三出；自研尾的 pack 读两路 radiance +
  moments；temporal/à-trous **各跑两路**（共享 guides 与同一份 variance）；`rtgi_nrd_unpack`
  改成"重建出射"（用全分辨率 `gbuffer_albedo`/`gbuffer_metalrough`，逐纹素与 adapter 同口径，
  块左上 `half*2`），再交给现有 `rtgi_upsample`。
  - 这一阶段的收益 = 滤波器里不再有 albedo 纹理（"纹理污染细节"那一列），
    specular 仍共享 diffuse 的方差，可能不够干净——**先量**。
- **P2a 第 1 步（2026-11-18 落地，只接线不改变画面）**：门 `rtgi.nrd_split_tail`（默认 **false**）
  + 附件 `rtgi_fixed_moments`（第 2 步改名 `rtgi_fixed_variance`；`kRtgiMomentFormat` + 半分辨率 + storage）+ `restir_resolve` 的
  **第四条**输出边 + push 末格 `splitTail` + shader 的 `g_out3`（binding 16，门关档别名到
  `rtgi_fixed2` 的槽且一次都不写）。合取折点：图侧 `decorateRtgiTracePass::splitTailArm`、
  装配侧 `main_gi.cppm::splitTailArm`，两边同形；蕴含/互斥判点 = `requireNrdSplitTailRelations`
  （`nrd_external` 同时开 = 拒启动，实测两条消息各点名自己那一半）。
  ⚠ **本步的已知状态：那张图当前没有任何读者**（`g_out`/`g_out2` 的通道语义仍是旧的，
  门开档 `g_out3` 与 `g_out2` 内容重复）。第 2 步把 pack 的矩输入与 temporal 的 `g_moments`
  按同一个判点改指它，并把两路 demod 接进 `g_out`/`g_out2`、unpack 改建成重建出射。
  逐位读数（2026-11-18 本机 AMD 8060S）：自研尾臂（`restir` + `nrd_shape`）第 64 帧
  门开 vs 门关 = PNG sha256 `93be0118…` 同一张（各两跑，四种组合全等）；`regress ab` 对 HEAD
  逐位相同（A/B 各三跑同一哈希，跨构建 0 像素差异）。判据 = `tests/test_render_graph.cppm`
  的 `rtgi.nrd_split_tail 的门控`（含三个反向半边）+ `tests/test_restir_gi.cppm` 的
  `P2a 矩搬家源树契约`（写点/门/算式/折点/表各钉一次，六条变异逐条验过有牙）。
- **P2a 第 2 步（2026-11-18 落地，门默认关）**：门开档把两路 demod 真正接进滤波器 ——
  pack 写第五张 `rtgi_nrd_radiance_spec`（读 `rtgi_fixed2` 的 specularDemod），矩源按同一判点
  改指 `rtgi_fixed_variance`（第 1 步叫 `rtgi_fixed_moments`；载荷必须是**纯方差** `var·weightSum²`，
  不是二阶矩：本档 `m1` 是 demod 信号，`O² − demod²` 会把 albedo/F0 乘子的平方当成方差）；
  temporal/à-trous 各多一条 **specular 实例**（共享 guides 与同一份方差；spec **无跨帧历史**，
  `withHistory=false`，只走空间滤波）；unpack 门开档读 `rtgi_diffuse_spec` + 块左上全分辨率材质，
  按 `diffuseDemod·albedo·(1−metallic) + specularDemod·max(F0,0.01)` 重建**出射**；门关档仍是
  逐字节恒等拷贝。新门/新附件只在 `restir && nrd_shape && nrd_split_tail` 申报
  （原文多一条 `&& !nrd_external`，随 vendor 外部臂 2026-11-20 删除一并去掉）。
  🔴 **修掉的两个接线错（都是回归网抓到的，不是设计改动）**：
  ① `restir_resolve` 正常出口的 `g_out3` 写点 `if` **缺花括号** ⟹ `g_out3` 无条件写，而门关档它
  别名到 `rtgi_fixed2` 的 storage ⟹ 二阶矩被覆盖成纯方差（指纹：`rtgi_fixed2` 三通道 mean 相同）；
  ② `RtgiNrdUnpack` 构造体**漏 `this->splitTail = splitTail;`** ⟹ 门开档 push 位恒 0、shader 一直走
  恒等拷贝（旧“门开 sanity”实际是 demod 直通，交付图 +89.8%；那批读数已作废）。
  读数（本机 AMD 8060S）：自研尾门关 `just regress ab --set restir=true --set nrd_shape=true` →
  A/B 各 3 跑同一枚 `93be0118…`、跨构建 0 像素差；出厂 `20438743…`；`just test` 1273/521859、
  `test-gpu` 79/38503、`just gates` 五步绿；W 机位门开 sanity 交付图 mean **106.554 vs 105.787**
  （N0，−0.72%，判据 ±10%），湿面/材质边两张 2× 裁图无暗边（`/home/robin/program/p2a2/debug/Wsanity*`）。
  ⚠ **已知边界**：specular 只做了空间滤波、**没有跨帧历史** ⟹ 它在矩阵里的读数只能当“spec 噪声上界”，
  不能拿它的噪声判“滤波器无效”。门开档的全部读数必须**从零采**（旧的作废）。
- **P2b（2026-11-18 落地，门默认关；与 P2a 同一条门）**：**逐路方差 + spec 跨帧历史**一起。
  - 方差：`restir_resolve` 把组合方差按贡献平方拆成两路 ——
    `var_路 = varO · (本路交付信号 / max(O,1e-6))²`（diffuse 分子 = `diffuseO`、spec 分子 =
    `specularDemod`，除数与信号同一个）；`g_out3` = diffuse 路、`g_out4` = spec 路（新附件
    `rtgi_fixed_variance_spec`，binding 17），两路 temporal 的 `g_moments` 各读自己那张。
    没有新 push 位（两张图同生同死，复用 `splitTail`）。
  - spec 历史：四张 `rtgi_nrd_hist{,2,_len,_fast}_spec` + 四条帧末 commit
    （`kRtgiNrdCommitsSpec`），`withHistory` 形参删除、由 `histNames` 承重（三条 static_assert：
    同序同数、逐张同格式、逐张不同名）；同一份 temporal SPV，两路只差接的附件名。
  - **实机读数（frame256，三臂同尺）**：W 锚格（半分辨率 (201,190) 的 2×2 交付块）
    N0 `[5.712 2.891 2.891 1.480]` / **NEW `[5.727 2.906 2.902 1.494]`** / P2a `[1242 621 621 310]` /
    NRD `[0.087 0.086 0.083 0.084]`；SP 锚格 N0 0.221 / **NEW 0.235** / P2a 292 / NRD 0.053。
    W near `dcr_rms` 0.0699(N0) / **0.1069** / 0.2724(P2a) / 0.1327(NRD)；火点 `#>1/#>4`
    12/2(N0) / **12/2** / 220/15(P2a) / 0/0(NRD)；8px 印子 ρ8 **−0.008**（N0 +0.217）；
    SP near ρ8 +0.110（N0 +0.207、P2a +0.129、NRD +0.113）。
  - **锚的口径（必须写清）**：P2a 任务书那条“≲1”是按 **NRD** 标定的；P2b 的 W 是 **5.727 =
    N0 同格 5.712 +0.3%**（2×2 不再等值 ⟹ 不是 `fixed2×F0` 的方角火点，是场景本底），SP 0.235
    已进 NRD 档。**阳性锚改为“W ≤1.1×N0 同格、SP ≤0.5”**；NRD 的 0.087 差距 = spec 的
    confidence/alpha（P3），不在本刀。
  - 逐位：门关 `93be0118`、出厂 `20438743`（各 2–3 跑命中）；外部臂跨构建 SSIM 0.9999967
    （该臂自身 5 跑就有 5 种哈希/±1–2 LSB ⟹ 以后只走 SSIM 档）。`just test` 1273/522000、
    `test-gpu` 79/38503、`tools-check`/`checks --strict`、`smoke`、`just gates` 全绿。
  - 已知：SP near `dcr_rms` 0.1354 比 NRD 0.1240 高 9%；W 快腿 lag÷自身地板比 P2a 高 5–15%
    （分母降了 8.5×，比值对噪声更敏感，只采一次）；两张 variance 图不在读回白名单，中间值
    只有端到端 + 源树锚。
  - **方法论（预飞行 vs 实机）**：离线镜像预测 W 0.900、实机 5.727（**偏乐观 6.4×**），
    原因是没把 depth/normal 的拒邻算进去；SP 预测 0.221、实机 0.235（+6%）。同类离线预测
    要么把拒邻率算进去，要么把“邻居全可用”当**上界**报，别当预测。

#### 接线要点（别复制第二套实现）

- `RtgiNrdTemporal` / `RtgiAtrous` / `RtgiUpsample` 已经按名字参数化
  （`AtrousInputNames` / `kRtgiAtrousStages`）；加一条 **signal 维度**（diffuse/specular）
  或第二张 stage 表，**不要复制 shader**。
- 图侧新增的半分辨率附件：`rtgi_nrd_radiance_spec` / `accum_spec` / `hist_spec` /
  `len_spec` / `hist_len_spec` / `diffuse_spec`；unpack 之后只保留**一张**合并的
  `rtgi_nrd_diffuse` 给 upsample（与外部臂同形）。
- 门控：`splitSpecular=0`（legacy 自研臂）与 `nrd_external`（外部臂）都必须**逐位不变**；
  新增的门只开在"自研尾 + split"这一档。
- `just reflect`（push 多一格/三出）与固定附件条数的测试同步；`test_render_graph` 要加
  反向半边（门关档没有 `_spec` 附件、`g_out3` 不写）。

#### 验收

- 同一信号（W 湿面 + SP 方斑 + A/B 门框）× 四臂（N0 / NEW / NRD / 真空参照）：
  逐区域表 + 规则度 + 目检；重点看**湿面细节**（DCR/块 std 不再被纹理主导）、
  **材质边缘**（不能出现双乘 albedo 的暗边）、**火点/方差**（共享方差是否变差）。
- `splitSpecular=0` 与 `nrd_external` 两档改前/改后逐位（或 SSIM 1.0）；
  `rtgi_diffuse_full` 的 mean 与 N0 同量级（重建口径正确的第一道检查）。

### P3 真 mvZ + 历史置信度 + 置信度驱动的慢历史帽（2026-11-18 落地，门默认关）

- **真 mvZ（替掉假 0）**：`rtgi_nrd_pack` 用 `readTaaPrevViewProj()` 把当前世界点投回上一帧，
  `prevViewZExpected = (prevViewProj·P).w`；`mvZ = prevViewZExpected − sceneViewDepth(P)`。
  这是**独立于历史**的预测量（相机矩阵给），不是 `h.a − viewZ` 的循环定义。三档都写
  `motion.z`；门关/外部档不读它。
- **历史置信度（替掉假 1.0）**：`rtgi_nrd_shape.slang::nrdHistoryConfidence(prevZ, prevViewZExpected,
  normalDot)` = `((1 − |prevZ−prev|/(tol·max(|prev|,eps))) · (dot−0.9)/0.1)^4`，只吃几何量
  （历史 `.a` 线性视深 + 矩阵预测 + 本帧法向），**不读辐射**（空间梯度 / `|h−cur|` 两族已被
  读数否决，见 §6.1.0.5，别重做）。pack 写 `guides0.z`（分通道档真值；门关/外部档仍 1.0）。
  四枚阈值搬进 shape 层作唯一来源。
- **per-path 深度判据**（物理口径，不是"更保守"）：门关档旧欧氏式逐字冻结；分通道 **diffuse**
  走 mvZ 预测（Lambertian 视角无关，允许跨相机运动复用历史）；分通道 **specular** 走旧式形状的
  **线性测度**（GGX 视角相关，不把旧视角的反射拖到新视角）。spec 的拖影风险另由
  `confidence_extra_spec` 默认 0 守。
- **置信度只改帽，不改 alpha**：`slowCap = slow_history + confidence_extra·conf`，
  `historyLen = min(prevLen+1, slowCap)`；`alpha = 1/historyLen` 一字未动。两枚配置键
  （`confidence_extra` / `confidence_extra_spec`，单位 = 帧）默认 0；`extra=0` 时帽逐位等于
  `slow_history`，分通道档静态与 P2b 归档 **18/18 件逐位相同**。
- **矩阵（2026-11-18，七臂 × W/SP，读数 → `/home/robin/program/p3/读数摘要.md`）**：
  W 湿面 near 的块 std / 高通残差只降 **1.1–2.2%**，`dcr_rms` 掉 **3.5%(E4) / 5.2%(E8) /
  7.3%(E16)**；mid 噪声升 ~3%、far 火点 204→294（+44%）；**E8 ≡ G8（全局 `slow_history=20`）**
  静态与三腿运动逐项相等 ⟹ 当前机位（视深 30.5 m、fast 总位移 0.35 m ≈ 10 px）下置信度几乎
  恒 1，门控没有区分度。⟹ **出厂两枚键保持 0；要开先换更强激励（truck ×4 / 近处掠射）并重测。**
- **diffuse 新判据的代价/收益**：E0（新代码 extra=0）vs P2b 旧代码在 truck/dolly 上改变
  0.06–2.9% 纹素的累积结果（可归因给代码，同代码两跑逐位相同），但 lag/dcr/火点区域表在四位
  小数上全等 ⟹ 本批激励下测不出。它是正确性改动，不是画质收益。
- **外部臂**：pack 现在三档都写真 mvZ（`IN_MV.z`），外部 NRD 臂的交付图因此有真变化
  （W 交付 PNG SSIM 0.9999893，略低于档；上游 `rtgi_fixed/fixed2/hitdist` 逐位相同）。
  矩阵里 NRD 参照用新构建重采。
- 判据：`tests/test_restir_gi.cppm` 的「P3 真 mvZ 与历史置信度源树契约」①–⑦ +
  `nrdHistoryConfidence` 的 op27 数值锚（完美=1 / 阈值=0 / 反向=0 / 单调）+ push/绑定/附件
  条数与门关反向半边。

## 5. 旧刀按症状请回来（不按刀名）

| 症状（区域） | 旧刀 | 需要的合同档 | 这次怎么用 |
|---|---|---|---|
| 湿面运动方斑 | 核形状（圆盘） | P1.5+ | 先归因到 **2×2 块那一族**（时域 nearest / upsample），核形状只治静态、已证 ≤2% |
| 湿面火点 | 单边限幅 / 火点定位 | P1.5 + P3 | 用 hitDist/confidence 找**源像素**，不是只钳邻居 |
| 门洞/远景 lag | M4 加权重投影 | P2 | 按**粗糙度**门控（不是距离）；split 后按 diffuse/specular 分开 |
| 纹理污染细节 | Catmull-Rom 重采样 | P2 | 在 **demod 信号**上重放（振铃尺度不同），组合信号上已否决两次 |
| 湿面法线碎 | M4 / 方差传播 | P2 | 引导项不可信时降权，而不是把核摊平 |
| 方差估计 | varm | P2 + P3 | 方差来自 demod 信号 + confidence，不再用组合信号 |
| K/M 全局拧 | K/M | P3 | confidence 驱动复用，代替全局翻倍（K8 已证 +46% 帧时换 −20% 涨落） |
| 半径按距离 | radius-by-viewZ | P1.5 | 换成**真 hitDist**（viewZ 已证不是正确自变量） |

每把刀必须标注：**合同档 + 改前/改后逐区域表 + 规则度 + 目检**。禁止用"不同合同档的读数"互比。

## 5.5 P4 定案形态：驱动量选择器（2026-11-18 用户拍板）

**不做「材质 × 子图」的笛卡尔积。** 湿面、干面、金属、植被各来一条子图，最后图会变成没人说得清
哪条路径在哪个像素上生效的组合矩阵。正确形态：

> **一个参数化的尾 + 少数几个正交驱动量。`nrd_shape` 只负责产生驱动量；选择器把驱动量映射成
> 每个像素 / 每个 tile 的策略参数；只有「pass 拓扑不同」的能力组才动态插入。**

「湿面」因此不是一条专属子图，而是驱动量空间里的一个区域（specular 占比高、roughness 低、
metallic 低、spatialNeed 大、temporalTrust 低）——它自动落到「spec 空间核 + 短历史 + 强 outlier
抑制」这组参数上，不需要 `if (wet)`。

**驱动量（5 个，全部来自现有 nrd_shape 信号）**：

| 驱动量 | 来源 | 决定 |
|---|---|---|
| `specularFraction` | specular 能量占比 / F0 / metallic / roughness | diffuse/spec 权重、视角依赖性 |
| `spatialNeed` | roughness、hitDist、逐路方差、法线方差 | 空间核半径/权重 |
| `temporalTrust` | confidence、运动、历史长度、disocclusion、视角依赖 | 慢/快历史帽与 alpha |
| `outlierRisk` | 方差、confidence、hitDist | 火点/极值抑制强度 |
| `detailNeed` | 法线方差/曲率/半分辨率损失 | 是否启用全分辨率重法线求值（SH/SG） |

**策略 = 参数向量 + 少量能力位**：空间核半径 ← `spatialNeed`；慢/快帽、alpha ← `temporalTrust`；
火点策略 ← `outlierRisk`；全分辨率 remod / 额外一轮 ← `detailNeed`（只有这类拓扑不同的才需要
真正的「能力组」）；diffuse/spec 分流 ← `specularFraction`（P2b 已有）。

**自动激活**：`strategy_classify` 读 nrd_shape 的 guides（roughness/metallic/hitDist/variance/
confidence/len/normal），写每像素策略权重，并把超过阈值的 tile 追加到能力列表。参数化的尾一直跑、
按权重改行为；拓扑能力组在场景可能存在这种表面时插入（场景级预检），每帧由 tile list 决定是否
dispatch / 早退，再进一步才做 indirect dispatch。动态图因此只有少数几个能力位，不是每个材质一条分支。

**可维护性与验收**：驱动量本身要可观测（debug 附件），并在 imgqa 各材质 mask
（`pavement_wet` / `pavement_dry` / `wall_mineral` / `metal` / `foliage`）上出分布；mask 是**评测
真值**，不是运行时输入。消融按**驱动量**做，不按材质做：每次只动一个驱动量的映射，看所有 mask 的
dcr / 噪声 / 火点 / lag；「非目标表面不变差」是硬反向判据。回归矩阵 = 「驱动量 × mask」，不组合爆炸。

**与 P3 的关系**：P3 的 per-path 历史、逐路方差、confidence、按像素帽都是这个参数化尾的零件；
P3 失败是因为只用了 `confidence` 一个驱动量当全局门。选择器把 confidence 降级成 `temporalTrust`
的一项，和 roughness/hitDist/视角依赖一起决定策略——这才是它该待的位置。

**第一步 = 驱动量预飞行**（不改渲染）：把 `gbuffer_metalrough`、`rtgi_diffuse_spec`、
`rtgi_nrd_guides0.z`、`rtgi_nrd_len` 加进读回，采 W/SP，算 5 个驱动量在各 imgqa mask 上的分布，
选阈值/映射并报 precision/recall/IoU。驱动量圈不住湿面就不往下走；圈得住再参数化尾，拓扑能力组
等驱动量证明需要再上。

## 6. 判据边界

- **静态差异不敏感，运动是主判据**；静态只用来证明"没引入新噪声"。
- **不拿静态 bake 当 GT**：它是 SH9 截断的（−20~26% vs 直接真值）。
- **误差搬家原则**：把误差从"看得见的栏"（噪点/火点/方斑）搬到"看不见的栏"（滞后/发软）；
  但滞后不能超过"快速运动开始拖影"的那条线（`lag÷自身地板` 与快档行间 Δ）。
- NRD 自己也有毛病（湿面快速推拉方斑），**不追着复刻它的 bug**；它的毛病只用来划"这不是我们该修的"。
- 所有读数必须能追溯到落盘文件；`/tmp` 不是长期存放点，读数目录用 `/home/robin/program/`。

## 7. 独立线索：湿面看起来"不湿"（不是降噪器，2026-11-18 记）

用户观感：湿面"根本不湿，纯一点高光反射"；并且"开了 SSR 也只能反射点颜色出来，根本没细节"。
这一条与降噪器无关，但它决定了降噪器要滤的**信号长什么样**（镜面水洼 + 碎法线），所以单独记。

### 7.1 已实测（离线，W 机位 frame256 的 G-buffer + 按 shader 逐式重算，不占 GPU）

| 量 | 读数 | 结论 |
|---|---|---|
| 湿面身份 `1−smoothstep(0.15,0.40,roughness)` | **1.000**（湿面资产 roughness=0.120、metallic=0） | 调制**全量生效**，不是没接上 |
| 资产自带 roughness 贴图 | 1024²，G 通道**恒 0.737**（无空间变化） | 结构全靠程序化调制 |
| 水洼掩码覆盖率（W 机位湿面盒内，`puddle>0.5`） | **68.3%**（mean puddle 0.705） | 这一带水洼**不稀**，不是"没水" |
| 调制后有效 roughness | 均值 **0.139**（水洼 0.05 / 湿石 0.35） | 水洼是镜面 |
| 水膜法线扰动（`amp·|∇fbm|`） | p50 **0.0039** / p95 **0.0248**（法线单位） | 波纹**不大**，没有毁掉反射 |
| 采样盒的世界尺寸 | 0.168 × 0.152 单位 ≈ **17 × 15 m**（真实米） | 水洼特征 ~10 m，尺度合理 |

⟹ **shader 是活的、水洼是密的、波纹是小的**。"不湿"的瓶颈在**反射源**，不在湿面调制本身。

### 7.2 反射源的三条事实

1. **IBL 用的是一张别的场景的全景图**：`scene.environment.hdr = env/san_giuseppe_bridge_4k.hdr`
   （圣朱塞佩桥），不是 bistro 街区。湿面在无 SSR 时只能反射这张图 ⟹ 天空/桥的颜色，没有本街区的
   建筑结构。水洼在法向入射下 F0≈4%，所以只表现为一层偏蓝的暗光泽——与用户观感一致。
2. **SSR 出厂关**（`ssr.enabled=false`，结构性旁路，交付逐位不变）；开它要重启，成本实测
   `ssr_trace 0.092 ms + ssr 0.031 ms`，不是性能问题。
3. 用户实测：**SSR 开着也只有颜色、没有细节**。这需要单独归因（见 7.3）。

### 7.3 下一步要量的（世界单位那批之后，单实例）

1. 开 SSR，取 `ssr_trace`（半分辨率 premultiplied）在湿面盒内的 **weight 分布**与命中距离：
   - weight≈0 ⟹ 射线没命中/超出屏幕/被 fade 掉（先查 `max_distance_radii=0.52` 与屏幕边缘）；
   - weight 正常 ⟹ 反射内容被半分辨率或粗糙度模糊吃掉（查 trace 的左上纹素口径与
     `blur_scale=8` 在 roughness 0.05–0.35 的实际半径）。
2. **反射内容**：IBL 是异场景全景，SSR 只补屏幕内几何。若要让湿面真的"像这条街"，需要
   **局部反射探针 / 地面平面反射**，或者至少一张 bistro 自己的全景。先把"SSR 能补多少"量出来，
   再决定值不值得上探针。
3. 材质侧只有一个可疑项（不是首要）：水洼覆盖率 68% 偏均匀，真实街道水洼集中在低洼处。
   若要做"排水/低洼"分布，需要高度场或低频遮罩；这是美术方向，排在反射源之后。

**边界**：这一节不改变去噪器判据；它只解释"为什么湿面看起来不湿"，并给后续批次留可执行的量具。

## 8. 执行记录

本批 = §3 的四个工具洞（**只改量具，不改渲染**），2026-11-18。执行者 = worker 会话。
产物与日志根 = `/home/robin/program/toolfix/`（`out/` 读数落盘 · `log/` 每臂 stdout ·
`cfg_tools/nrd_ext/` = `cfg_after/tail` 的副本 + `rtgi.nrd_external = true`，归档目录没动）。
机位 = `worldunits/poses/A_x100/manifest.json`（米制）。**未提交**（主 agent 复核后入账）。

### 8.0 一句结论

四级阶梯与左右移动**现在都能量**：`--capture --motion dolly|truck` 每行落**整份档位名单**
（实跑每行 5 枚），`nrd_external` 臂的静态采集不再 404，`--motion truck` 从采集到出表到裁图
整条通，`rtgi_hitdist` / `rtgi_fixed2` 有读回出口且有量具。画面没动（§8.6）。

### 8.1 洞 1+2：名单装配收成一份逻辑，静态腿与 motion 腿共用

新增 `tools/imgqa/regions_instrument.{h,cpp}` 的三个件：`parseStateAttachments`（`GET /state` 的
`capabilities.attachments[]` → 清单，**附件在场与否 / extent / 格式的权威就是它**，不是工具里
任何一份名单）、`planCaptureAttachments`（我要的档 ∩ 图里实际有的）、`rowBytesEstimate`
（每行落盘量按 `/state` 的 w·h·bpp 算，替掉写死的「20 MiB/行」）。

三条判据（`selftest_capture_attachments.cpp` 逐条闭式钉住，不启引擎）：

| 形态 | 处置 | 为什么 |
|---|---|---|
| **默认档**而图里没有 | 跳过 + stdout 与账本点名列出 | 外部臂没有 à-trous 的 `rtgi_diffuse`、对照臂没有 ReSTIR 的 `rtgi_fixed`，**那是该臂的正常形态**，拒跑 = 这台仪器永远量不了它 |
| **点过名**的（`--tiers` / `--attachments`）而图里没有 | **抛**，并说清它依赖哪枚门 | 静默少采一枚 = 出一张看着完整的表 |
| 在登记表里的档，容器格式与声明不符 | **抛** | 「注释说是 16f 其实是 32f」那类错当场红，而不是到解码那步报「字节数不符」 |

用法与实测（`log/run1a_ext_default_tiers.txt` / `run1b_ext_named_missing.txt` / `run2_dolly_A_tail.txt`）：

```bash
# 外部 NRD 臂静态采集：默认档缺 rtgi_diffuse 被响亮点名，其余照采（rc=0）
imgqa regions --capture --frames 256 --delivery-shot 256 --config <cfg_tools/nrd_ext> \
  --pose-from poses/A_x100/manifest.json --attachments rtgi_fixed2,rtgi_hitdist --clip 13 --out ... --tag A
  编译图里有 44 枚附件｜实际请求 debug 附件 4 枚：rtgi_fixed rtgi_diffuse_full rtgi_fixed2 rtgi_hitdist
  ⚠ 默认档里有 1 枚**不在本臂的编译图里**，已跳过：rtgi_diffuse
# 反向：点名要图里没有的那枚 = rc=3 且点名它 + 指向权威清单
  [采集失败] 采集名单装配：点名的附件 `rtgi_diffuse` 不在编译图里。它依赖 `rtgi.nrd_shape`…
  要问「这条臂到底有哪些」：`GET /state` → capabilities.attachments
# 运动档每行落整份名单（rc=0；`rows.json` 的 attachments_per_row 就是它）
imgqa regions --capture --motion dolly --hops 4 --attachments rtgi_fixed2,rtgi_hitdist ...
  运动档 dolly（沿视线推拉）｜图里有 49 枚附件｜每行落 5 枚 debug 附件：rtgi_fixed rtgi_diffuse
  rtgi_diffuse_full rtgi_fixed2 rtgi_hitdist
```

### 8.2 洞 3：两枚新附件的读回通路 + 一条被抓到的潜伏错

引擎侧 `kRawReadbackOptionalAttachments` 7 → **8 枚**（`rtgi_hitdist` **追加在末尾**，保住
「前三项下标恒定」那条顺序契约）；`frame_capture_impl.cppm` 的 `graphNames` 同步 8 枚并绑
`kRtgiHitDistName`（改名 = 编译不过）。PNG 映射的分岔点只有 `writeRawAttachmentPng` 一处，
新名字自动走**数据观察档**，不新立映射。

🔴 **顺带抓到一处从没跑通过的路径**：`region_table.h` 的注释写着「后面四枚全是半分辨率
rgba16f」，而 `rtgi_fixed2` = `ensureRtgiFixed2Slot` 吃 `kRtgiMomentFormat` = **rgba32_sfloat**
（实机 `/state` 与帧目录 manifest 都报 RGBA32F），而 `rawViewLuma` 当时只吃 16f ⟹
`--tiers rtgi_fixed2` 那一站**必然抛**。修法不是「顺手放开解码」就完：格式现在是登记表的
**声明**（`TierSpec.format`），读回时与容器头逐字对账（`regionTierFormatError`），两侧任何
一侧漂了都红。`rawViewLuma` 同时放开到两种浮点档，权重与域一字不变（跨格式可比的前提，
`selftest_region_geom` 钉「同一个数在两种容器里逐位同解」）。

`rtgi_hitdist` **故意不进**阶梯登记表：区域的 DCR / 带通 / 火点三族阈值是**线性辐亮度**域的数
（火点阈值 1/2/4/16），对一张存米制距离的图不成立（16 m 不是火点）——给它出一列假数比不出
更坏。它走新算子 `rawViewFieldStats(layer, channel)` + 新命令 `--fields`（下节）。

### 8.3 两枚新附件的读数（`imgqa regions --fields`，report-only）

新命令把「这枚附件里到底有没有数」变成一条仓库里的命令（此前只能 /tmp 里 `struct unpack`）。
判据族 = 三问：**没写**（非零=0）／**写常数**（distinct=1 而非零>0）／**量级对不对**。

| 臂（同帧同机位 A_x100） | 附件·通道 | 读数 | 判读 |
|---|---|---|---|
| 自研尾 `cfg_after/tail` frame259 | `rtgi_fixed2` **A** | 非零=**0** distinct=1 | **没人写它**——与 `splitSpecular == nrdExternal` 一致（那条写点只在外部臂） |
| 外部臂 `nrd_ext` frame257 | `rtgi_fixed2` **A** | 非零=230400 distinct=197253 mean=0.1875 p50=0.0129 p99=1.0 | 写的是**归一化 hitDist**，[0,1] 且天空/miss 饱和在 1 |
| 外部臂 frame257 | `rtgi_hitdist` **R** | 非零=230400 distinct=9954 mean=48.4 **p50=0.186 m** p99=max=**1000** | 米制原件：中位 18.6 cm；1000 = miss 哨兵（`nrd_shape_plan` §6.1.0.21） |
| 自研尾 9 个 dolly 行 | `rtgi_hitdist` R p50 | 0.185913 → 0.184814 m（进场）→ 0.185181 m（出场） | 随 0.062 m 推拉单调变近再回，`distinct≈9.9k` 非常数 |

两枚的**对账**（`nrdNormHitDist`，`hitdist_meter_scale = 1.0`）：归一化分母
`f = (3·s + |viewZ|·0.1)·lerp(20,1,smc)`，`smc` 由 roughness 给、只能取 `smc ∈ [0,1]`
（⟹ `lerp ∈ [1,20]`），而 `|viewZ|` 这里用两个实测数当区间端点 —— 静态表实算的距离带切点
p33 = 10.04 m / p67 = 11.14 m 与账本回显的视线深度 27.13 m ⟹ `f ∈ [4.0, 114]`。
对 `hitdist` 的 p50 = 0.186279 m 求未饱和支 `a = h/f` ⟹ `a ∈ [0.0016, 0.046]`；
实测 `fixed2.a` 的 p50 = 0.0129 **落在这个区间里**。另外两侧同时到顶：`hitdist` 的
p99 = max = 1000（miss 哨兵）与 `fixed2.a` 的 p99 = max = 1.0（`saturate` 顶），也与该式一致。
⚠ 这是**分布级**对账（把 p50 塞进闭式区间），不是逐像素恒等式：逐像素版还缺两样 ——
`metalrough` 的读回出口（`smc` 吃 roughness）与逐像素 `|viewZ|`（现在只有相机欧氏距离）。
补法与 `rtgi_hitdist` 同一条路（追加白名单即可，数据观察档的映射按成员身份自动生效）——已记 §8.7。

日志：`log/run4_fields_ext_tiers.txt`（外部臂）、`run11_fields_tail_static.txt`（自研尾静态）、
`run12_fields_dolly_rows.txt`（自研尾 9 个运动行）、`run14_fields_never_collected.txt`
（反向：点名的附件在全部目录里一次都没采到 = rc=3，不出「看着完整」的空统计）。

### 8.4 洞 4：truck 与 dolly 共用一台仪器

轴住在 `rtgi_dolly_metric`：`RtgiMotionAxis{Forward,Right}` + `rtgiDollyRight`
（`normalize(cross(forward, worldUp=+Y))`，视线 ∥ up 时**退化抛**）+ `rtgiTranslatePose`；
`rtgiDollyPose` 变成它的薄壳 ⟹ **`rtgi-dolly` 那台仪器的读数逐位不变**。
分岔只有「沿哪个单位向量平移」一处，其余（阶梯 / `i × step` / 锚点表 / dwell / 裁图 / 账本 /
出表）一条都不分岔。产物分目录 `<tag>/dolly/` 与 `<tag>/truck/`；裁图名带腿（`truck16_*`）；
账本 `kind` → `regions-motion-ledger` 并新增 `motion` / `axis` / `attachments_per_row` /
`skipped_default` / `attachments_note`（名单没装配过就说「失败发生在装配之前」，不留空名单冒充
「这批没采附件」）。

出表侧核对账本的 `motion` 与本次 `--motion`（抽成纯函数 `requireLedgerLeg`，闭式锚在
`selftest_capture_attachments.cpp`）：不一致抛；账本缺该字段只允许按 dolly 读并**出声**。
实测：`log/run6_truck_tail_A.txt`（采，9 行 × 5 枚）、`run7_table_truck_A.txt`（出表，
表头写「往返阶梯 truck（沿相机右向量横移）」、`ladder.motion="truck"`、裁图
`truck_tail_A_truck00_*`）、`run8_table_truck_as_dolly.txt`（truck 产物按 dolly 出表 = rc=3）、
`run13_wrongleg_guard.txt`（把 truck 的账本塞进 `dolly/` 目录 = rc=3 并点名两边）。

闭式锚（不启引擎）：合成机位 `pos=(1,2,3) tgt=(4,2,-1)` ⟹ `right=(0.8,0,0.6)` 逐位对；
`target − position` **逐位不变**（纯平移，没有旋转混进来）；同档两次求值逐位相同（往返
「同位姿对比」的前提）；退化机位（视线 ∥ up）truck 抛而 dolly 照算（两条腿退化条件不同）。

### 8.5 四级阶梯实测

`--tiers` 现在**两侧同源**（采集侧当必请求集、出表侧当档位名单）。静态臂出四档表：

```bash
imgqa regions --labels <lab> --arm out/static_tail/A --frames 256 \
  --tiers rtgi_fixed,rtgi_diffuse,rtgi_diffuse_full,rtgi_fixed2
  档位（--tiers 覆盖默认阶梯）：rtgi_fixed rtgi_diffuse rtgi_diffuse_full rtgi_fixed2   # rc=0
```
（旧实现里这一条必抛 —— 第 4 档是 rgba32f，见 §8.2。）日志 `log/run9_table_static_4tiers.txt`。

### 8.6 工具没改画面的证明

`just regress ab --start-frame 64`（同会话双构建：A = 工作树、B = 基线）
**判定 = 逐位相同** ✅：A 三跑与 B 三跑**同一个文件哈希** `20438743003f`，跨构建 0 像素差异、
SSIM 恒 1.0（同构建地板也是 0 像素差异），钳位自检两侧一致。设备 = AMD Radeon 8060S（核显）。
日志 `toolfix/log/regress_ab_start64.txt`。
⚠ 这一跑发生在文档改动**之前**（文档不影响画面），代码侧与工作树提交态一致。

### 8.7 本批留下的两处工具缺口

1. ~~**逐像素的 hitDist 归一化对账做不了**：`smc` 吃 roughness，而 `metalrough` 不在读回白名单里。~~
   **已关闭**（2026-11-18 P4 预飞行）：`gbuffer_metalrough` / `gbuffer_albedo` 与 `_spec` 那三枚
   一起进了白名单（枚数不抄，唯一名单 = `rgl/base/raw_image.cppm` 那个数组）。
   ⚠ 8-bit 的 G-buffer 两枚**不能**走原来那档 log2 拉伸（`v` 已经是量化到 [0,1] 的字节），
   PNG 映射因此改成三档、由 `raw_image::rawReadbackPngMapping` 显式声明 —— 第一版把"白名单外"
   当成"落到数据档"，固定三项里的 `ao`（`r8_unorm`）当场被送进数据观察档，实机 `/readback` 500
   （留档 `/home/robin/program/p4/log/cap_static_W.log`）；锚在 `tests/test_raw_image.cppm`
   的「白名单外那一档」（无设备，`just test` 里就拦得住）。
2. `--fields` 只出统计不裁决；`rtgi_fixed2` 在自研尾臂 `.a` 恒 0 这件事，目前靠读那行
   「非零=0」的人眼——如果下一批要把它当判据，就该落成一条断言（阳性/反向各一条）。

### 8.8 P4 第一步「驱动量预飞行」（2026-11-18，只加读回 + 离线分析，不改渲染）

**问的是 §9.4 那句话**：现有契约量能不能把 `pavement_wet` 从干面/金属/墙/植被里分出来。
产物与日志根 = /home/robin/program/p4/（`out/` 落 14 枚附件的 `.bin`、tables 下一份
p4_readings.json 装全部读数、读数摘要.md 是人读版、log 下每臂 stdout 与启动日志）。
采集档 = P3 出厂副本 /home/robin/program/p3/cfg/E0；口径逐字复用 §8（{W,SP}_x100、静态 256、
`--clip 13`、同一份标签）。引擎侧编译图 64 枚附件、`[error]` 0 行、点名附件 404 0 行。

**结论（通过线写在跑之前：recall ≥ 0.9 且非湿误报 ≤ 0.05，内部格与边界带都要满足）**：

- **过线了，但过的不是"测量"，是"资产"**：唯一有用的量 = 去噪尾已经在读的 `gbuffer_metalrough.g`
  （roughness），单通道判式 `roughness ≤ 0.349` 在 W/SP 两机位、内部格与边界带**四处全过**
  （recall ≥ 0.9999 / 非湿误报 ≤ 0.0065 / IoU ≥ 0.9989，W 的 IoU 0.9989）。
  原因在字节上：非湿面（dry/foliage/wood/other/metal/wall）的 roughness **恒等字节 188**
  （p05=p50=p95=0.737），湿面 13…89 ⟹ AUC(roughness) = 0.0001（0.5 = 完全分不出）。
  ⚠ 但 W 的湿面有 **34.9% 正压在字节 89**，而 glass 的 91/105 格也是 89 ⟹ 那条 0.0008 的误报
  **全部来自 glass**，它过线只因 glass 只占非湿内部格的 0.09% —— **不是余量，是靠面积小**。
  本轮采集里**不存在**"同 roughness、外观不同"的湿/干对 ⟹ "泛化能力"这件事**测不到**，只登记为缺口。
- **不需要补 `specularFraction` / `detailNeed` 来分湿面**，也不需要「材质 × 子图」（§9.4 的第一条
  判断被这条读数支持）。confidence 那条也**没有**材质区分度：AUC 0.5125/0.5062、内部格 1%/99%
  分位 = 0.9663/0.9995 ⟹ P3 从间接读数推的"门控无区分度"（E8 ≡ G8）**第一次被直接量到**。
- **该测的对象要换**：真正"现有量看不出来"的在两两表里 = `foliage|wood_fabric`、`foliage|other`、
  `wood_fabric|other`（|AUC−0.5| ≤ 0.14，三对全在 roughness/metallic 同值那一堆里；
  13 个量没有任何一条能推到 recall 0.90 / 误报 0.05）。要不要补 `detailNeed`，先决条件是能
  给这三对造出"同 roughness 不同外观"的阳性对照，否则补了也判不出来。
- **`len` 通了但静态帧读不出东西**：`rtgi_nrd_len` / `rtgi_nrd_len_spec` 在两机位**恒等于 12.0**
  （distinct=1）= E0 的 `slow_history` 帽，静态机位下慢历史全部顶到帽、`confidence_extra=0` 时
  conf 不进公式 ⟹ 它能证明通路是活的，**不能**用来证明门控有效（`nrd_shape_plan` 那条"读不到"
  的缺口就此关闭，同时留下一条新口径：要读 len 的动态范围必须配 motion 档）。
- **按路噪点**（16px 高通残差 std，同一半分辨率网格；⚠ 两路量纲不同：spec 的输入是
  `specularDemod`，已除 F0 ≈ ×25，只有"同路输出/输入之比"可比）：W 的湿面输入 std 是非湿的
  3.4×（diffuse 0.914 vs 0.267）/ 173×（spec 108.5 vs 0.63），而两路降噪比在湿面更低
  （0.110 / 0.087）⟹ 去噪尾现在主要在替湿面还债（与 P2/P3"湿面是火点主战场"一致）。
  `rtgi_hitdist` 内部格里 21.5%（W）/20.2%（SP）落在 1000 m 的 miss 哨兵 ⟹ 它的 p95=1000 不是
  "命中很远"，按米归因时要先切掉这一堆。
- **对齐自证**：`guides0.y` 是 pack 从 `metalrough.g` 抄的，两者逐格差 max = 0.000484 ≈ fp16
  一个 ULP ⟹ 全分辨率 G-buffer 采到半分辨率用块左上 `2*px` 这条对齐与 shader 侧一致。

### 8.9 P4a 湿面 spec 后置滤波（2026-11-19，能力组默认关；读数 → `/home/robin/program/p4/p4a/`）

**问的是**：只在湿面那一族格子上给 spec 路再加一次空间滤波，能不能把用户说的"湿面噪点"压下去
而不把别处弄糊。

**形态**：`rtgi_wet_spec_filter` 独立 pass（**不是** à-trous 第 4 轮），读 `rtgi_diffuse_spec` +
pack 写的 `rtgi_wet_weight`，5×5 抽头，`lerp(center, filtered, wet)`；`wet=0` 原样透传。权重 =
roughness 权重（0.20/0.45）× 距离门（欧氏 viewZ 5/12 m）。两枚配置键 `wet_spec_filter`
（默认 false）/ `wet_spec_step`（默认 4）；gate off 时附件/pass 全不在图里，E0 静态与 P2b
**逐位相同**。

**第 1 档（step 8、无距离门）否决**：W wet near 块 std −10.0% / dcr −7.1%；mid −26.6% / −48.5%；
far −33.1% / −43.3% ⟹ 远处发软；103 高光被压到 52（#>4 2→0），但 5×5 均值把它摊成 4 个 >1 邻点；
非湿面 dry 0.17% 变、glass 68% 但 max 0.0047。

**第 2 档（step 4 + viewZ 5–12 m 距离门）当前默认**：
- W wet near：块 std **−6.9%** / dcr **−5.4%** / 火点 #>1 12→14、#>4 2→1 / mean +0.1%；
- mid：−6.2% / −5.7%；far **0.0%**（距离门 = 0）；
- 非湿面：metal / wall / foliage / glass / wood / other **逐像素 0**；dry 仅 266 px（max 0.0035）；
- SP：全 0（方斑机位在距离门外）；
- raw `rtgi_diffuse_full` 最大差 3.285（E0 7.38 → W4 4.09；不是火点）。

**裁决**：**轻度降噪换轻度软化**，没有到"一眼干净"；出厂 `wet_spec_filter=false`，等用户目检
再决定默认。远处 103 高光在第 2 档未被处理 ⟹ 下一步是**全距离的火点抑制（中值/截尾）**，不是把
空间滤波铺回远处。

**接线/判据**：pass/附件只在 `splitTail && wet_spec_filter`；`rtgiNrdSpecFilteredName` 唯一选名；
`rtgiAtrousEdgeWeight` 与 à-trous 共享；`tests/test_render_graph.cppm` 的 wet 门控（差集恰好 2 附件
+ 1 pass + 3 条反向半边）、`test_restir_gi` 的 P4a 源树契约、`test_compute_*` 的 23/14 绑定与 20B
push。锚：门关 `93be0118`、出厂 `20438743`、E0 静态与 P2b 逐位、外部臂 SSIM 地板。

### 8.10 P4b 全距离湿面火点抑制（2026-11-19，门**默认关**；读数 → `/home/robin/program/p4/p4b/`）

**问的是**：P4a W4 的距离门放过了远处 103 湿面高光；能否只对**火点**做全距离抑制，而不是把空间滤波铺回远处。

**形态**：新门 `rtgi.denoise.wet_spec_firefly`（默认 false，蕴含 `wet_spec_filter`）。pack 的
`rtgi_wet_weight.y` = roughness-only 权重；pass 门开：① 5×5 step1 luma 中值 clamp（比值 4–8）
作用在中心，**全距离**；② near/mid 的 5×5 均值换**截尾均值**（25 丢最大/最小各 3）；③ 混合吃
clamp 后的中心。门关 = 逐字 P4a（F0 与 W4 归档 W/SP 全件逐位同）。阈值/窗口住 shader，配置只多一门。

**读数**：W 远处 (566,168) 交付 luma **103.312 → 0.0336**；三带 `#>4` 全零（near 1→0 / mid 34→0 /
far 34→0）；F1 留下的最亮 12 格比值 1.05–1.77（阈值带 [4,8] 余量四个数量级）。near 真实细节代价
`dcr −6.4%` / 块 std −10.9%（W4 −5.4% / −6.9%）；mid/far 的 −35%/−77% 大部分是尖峰移除（F0 各有
34 个 `#>4`，峰值 12/103 拉高全掩膜 rms）。非湿面 metal/wall/foliage/wood/other/glass/emissive
逐格 0；`pavement_dry` 189 px（0.046%，max 136 字节）、foliage 4 px — 这 193 格自身粗糙度权重
>0 = 0，来自半分辨率 2×2 块共享与湿/干交界 2 px 上采样，不是选择器误判。

**裁决**：火点 clamp 有效；**默认 false**，下一步 = 单变量消融（只留中值 clamp、关掉截尾）把 mid
的 −35% 归因，再决定默认。当前交付/锚 `d540764a` 不变。

**量具缺口（债-199）**：第一版把火点逻辑做成同路径分支，改了门关 F0 的 15 个半分辨率 texel ×1 ULP
（3 个 8bit 像素，max 67/255），而**两张截图锚仍逐位命中** ⟹ 现有截图锚看不见这个级别；需要 raw
附件逐位门禁。最终 F0 已恢复逐字 P4a（`p4b/tools/check_bitwise_vs_p4a.sh`，可重跑）。

### 8.11 P4c 远景湿面 partial 空间强度（2026-11-19，`wet_far_weight` 默认 0；读数 → `/home/robin/program/p4/p4c/`）

**问的是**：P4b 开了 firefly 后，近/中足够、**远景普通颗粒**还在（远景距离门 = 0，只有中值 clamp，没有空间均值）。

**形态**：新热载键 `rtgi.denoise.wet_far_weight`（默认 0，域 [0,1]）。`nrdWetDistanceWeight` =
`max(nearW, farWeight·(1−sm(12,30,d)))`。⚠ **实测语义**：smoothstep 左端 clamp ⟹ far floor 在 d≤12
也等于 farWeight，`max` 是**全距离抬底**；0.25 从 **9.72 m**、0.5 从 **8.50 m** 起接管（闭式解），
8.33 m 以内**逐格 0 变化**。不是“只动 12 m 之外”；要真 12 m 硬台阶会在 12 m 留可见接缝，本刀不做。

**读数（W，A0/A25/A50；firefly=true）**：near **逐格 0**（三档）；mid 变 38792/89496 格，`dcr`
−9.9%/−25.4%，`#>1` 70→54→17；far 变 57824/59385 格，`dcr` **−12.1%/−23.2%**，块 std
−5.9%/−11.2%，`#>1` **94→74→18**；`#>4` 三带全 0；(566,168) 仍 0.0336→0.0330→0.0325。
SP 整幅在 12 m 外，A0 有权重格 = 0，A25/A50 纳 140528 格但指标只动 −0.1…−1.5%、`#>1` 恒 0 ⟹
SP 远处本来不吵，本键在 SP 上无事发生。

**非湿面**：dry 403 / foliage 255 / glass 706（该类 69%）/ wood 48 格变（A50）；逐格归因
权重式子全 PASS，绝大多数变化格自身权重 >0（粗糙度判式作用域 ⊃ 湿面标签；**距离门是挡住远处光滑
玻璃/木头的唯一屏障**），其余 ≤2 px 传导；幅度小（dry max|Δ| **0.0458** = P4b 5.565 的约 1/120）。

**建议**：0.25 是甜点（0.5 的 far dcr −23.2% + mid −25.4% + ≥14 m 目检发软）；30 m 端点干净；
下一刀动核（`wet_spec_step`/抽头数），不是继续抬键（A25 的 far 块 std 0.0413 仍是 near 0.0221
的 1.9×）。两个待拍：① 强度与覆盖距离绑定（0.25→9.72 m 起）接受吗；② 远处光滑玻璃/木头被纳入（幅度小）
认还是挡。**量具**：同构建同配置 raw 面自己会抖 0–187 格（≤3e-4，全在 `other` 近相机）；"raw
逐位 SAME" 今后要读成"没超出本臂抖动底"（P4b 的 15 texel×1 ULP 在湿面掩膜内、不同址，仍成立）→ 债-199。

### 8.12 P4d 湿面滤波的距离远端（2026-11-19，`wet_far_end` 默认 30；读数 → `/home/robin/program/p4/p4d/`）

**问的是**：用户机位（`position=(55.921,5.857,33.895)`、`target=(8.343,-8.730,15.566)`、fov 45°）的
「中距离颗粒、yaw 一下很明显」；P4c 的 far floor 在 12→30 m 衰减，是否该把覆盖推到更远。

**形态**：新热载键 `rtgi.denoise.wet_far_end`（默认 30.0，合法域严格 >12）。`nrdWetDistanceWeight`
多一枚 `farEnd` 形参：`distW = max(nearW, farWeight·(1−sm(12, farEnd, d)))`。它与 `wet_far_weight`
**正交**：前者 = 平台高度/强度，后者 = 衰减终点/覆盖距离；`d ≤ 12 m` 处 farFloor 恒 = farWeight，
端点不动近处；`.y` 不乘距离。shader 里原来的 `kWetDistanceFarEdge=30.0` 收掉，30 只住成员默认与
`configs/runtime.lua`。pack push 8→9 槽（`wetFarEnd`@32、sizeof 36），`just reflect`。

**读数（用户机位 U）**：湿面掩膜 165334 px（17.94%），viewZ p10/p50/p67/p90 = 9.4/11.7/13.6/19.9 m，
**79.5% ≤16 m**；粗糙度门均值 0.875、关死 0.71% ⟹ 选择器不是瓶颈。E30/E60/E100/E200 静态：
near 全 0；mid dcr −0.3/−0.4/−0.4%；far dcr −1.3/−1.9/−2.3%、块 std −0.8/−1.2/−1.4%。
yaw（Um，帧对 256/257）：wet_mid E30 4.843 → E100 4.746（**−2.0%**）、far −2.4%；near 逐位同。
16–30 m 只占 17.5%，所以端点只买到零点几个百分点；40–60 m 权重从 0 抬到 0.12（更远取景有用）。

**W50 追加**（`wet_far_weight=0.5` + `wet_far_end=100`，同帧对）：用户机位 mid 的 yaw
4.843→4.421（**−8.7%**，`>8` 闪点 13.27%→11.12%，−16.2%）、far −4.9%；代价 = mid dcr
−2.2%（石板浮雕变平）、far dcr −4.2%，干面变化格 128→226、植被 16→38（权重 0.5）。旧机位 W
的 mid dcr −17.2%、`#>1` 54→17（基线权重本来低，抬 0.5 是 2–5×）。8–12 m 已在地板上的格子
时域 +0.2%（抬系数压不动）。⟹ **0.5 只当试验档**，不翻默认；近处收益为 0 说明这枚键的作用是
「把没治理的格子拉进来」，不是「让已治理的更狠」。

**锚**：出厂 `d540764a96b384c2`、门关 `93be0118c4c7dadf` 命中；E30（显式 30 + far 0.25）与 P4c A25
在 W/SP 的 11 枚 raw + 交付 PNG 逐位同；`just gates` 五步、test 1294/522817、test-gpu 80/40060
全绿；5 条变异即红即绿。

**量具**：`frame_yaw` 从绝对帧 0 累加，配置注入时第 64 帧已转 12.8° ⟹ yaw 表必须按 −f·N 预补偿
（`p4d/tools/yaw_pose.py`；否则 ROI 不在标定路面，第 1 版数据已作废）。交付面静止相邻帧
（256/257）mean|Δ| 0.741 LSB、max 47，但同档重采逐位同 ⟹ 这是帧间本底、不是进程噪声；yaw
表的零锚必须用同帧对静止值。→ 债-199 追加。

**结论/下一刀**：`wet_far_end` 是更远取景的范围键，默认 30 不动；用户 U 的中景颗粒主因是平台
权重 0.25（8–16 m 早已在平台上），0.5 买到 −8.7% yaw 但付出中景纹理；下一步动核
（`wet_spec_step`/抽头数）或时域，不是继续抬端点。读数 → `/home/robin/program/p4/p4d/读数摘要.md`。

### 8.13 P5a pre-pass（2026-11-19，负；读数 → `/home/robin/program/p4/p4d/prepass/`）

**问的是**：在 temporal 之前加一次空间复用（公开 NRD 的 pre-pass 位置），能否压红框干石/灌木的颗粒。

**形态**：pack 内半分辨率 gather（depth/normal/roughness/hitDist 权重），两枚热载半径
（diffuse/spec），默认 0；不新增 pass/附件；净室按公开 README 的行为。

**读数**：`rtgi_nrd_radiance` 干石 −7.53% / 植被 −14.78% / 墙 −11.74% / 木 −10.05%；
时域后 `rtgi_diffuse` −3.59/−11.36/−7.68/−7.84；**交付 `rtgi_diffuse_full` +0.34/+0.30/
+0.19/+0.14**。判据① 0/4；反向未破线，湿带偏航 +2.69%（R2）接近 3% 界。

**结论**：pre-pass 降输入熵有效，但交付面 0；与 full-res 信号实验（信号层 −9–31%、交付
±1.3%）同形 ⟹ 交付颗粒住在**全分辨率几步**（upsample 核/remod/湿核），不在半分辨率输入。
代码未保留（diff `p4/p4d/prepass/prepass_impl.diff`）；锚命中；树干净。下一刀 = 全分辨率
核宽/权重/remod（(a)）。

### 8.14 P5b 全分辨率核/remod 归因（2026-11-19，负；读数 → `/home/robin/program/p4/p4d/fullres_kernel/`）

**问的是**：交付颗粒是否由全分辨率几步（`rtgi_upsample` σ/插值、remod、湿核）产生。

**读数**：US05（σ 收紧）目标/对照 **±2% 内**；US2（σ 放宽）−0.2…−3.0%；**UNN（4 抽头插值
整个换成最近样本）五个区颗粒全涨：干石 +5.3 / 植被 +5.0 / 墙 +3.2 / 木 +3.5 / 湿 +13.0%**；
remod 关掉反向区动得比目标区多（墙 −61.6%、木 −79.4% vs 干石 −59.7%、植被 −64.3%），整图
亮度 ×12.6、判据②大量破线，只作归因。判据 0/4。

**结论**：**全分辨率几步不产生交付颗粒**。插值是唯一在轻微压它的东西，去掉插值颗粒反涨
⟹ 那层起伏在**交给上采样的半分辨率图里就已经有了**；σ 不是旋钮，remod 无选择性。**修正
§8.13 的“下一刀 = 全分辨率核”**：全分辨率核/remod 也判死；只剩 **输入侧钳制**（能量
20–30×、min prob 0.05、RESTIR hitT 过滤）或 **全像素 anti-firefly**（P4b 目前只湿面）
或结束。`slow_history`（S 档）与空间核（cv_kernel）此前已判死。HEAD `f6d804df` 的 `债-200`
按本批更正。

### 8.15 P5c 输入钳制 + 全像素 anti-firefly（2026-11-19，负；读数 → `p4/p4d/input_clamp/`、`p4/p4d/firefly_all/`）

- **输入钳制**：`restirGiShade` 的 `weightSum`（公开语义的能量增长倍数，唯一消费点）。**I30（公开上沿）
  从未开火**：36/36 附件逐位同；本场景 `|incidence·weightSum|` p50=1.002 / p99=1.818 /
  p99.9=3.684 / max=9.32，放大≈1，离 30 一个数量级。I20（下沿）开火，交付只 **−0.3…−2.0%**、
  亮度 −0.4…−0.8%，判据 10% 差一个数量级。`hitT` 的 lobe 概率过滤/in-lobe 回退/disocclusion
  忽略本链不存在，只有米制 `hitDist` 当 pack 导引；最小改动清单未做（按“接线太深就停”）。
- **全像素 anti-firefly**：AF0/AF1 同构建只差一常量，前两档逐位同；交付干石 **+1.4%**、植被
  +0.1%、墙/木 0。**湿带 +9.2% 作废**：分支早退把 P4a 的湿面 5×5 截尾均值一起旁路了，那格是
  “关掉原有滤波”，不是新门。闭式否证 AF2：diffuse 5×5 median ratio p50=1.00/p99=1.07/
  max 1.9–2.4、`ratio≥3`=0；spec `ratio≥3` 0.06–0.40%、过“背景可信”只剩 11.3/23.1% ⟹ 门
  真能动的面积 **≤0.09%**，动 0.09% 压不动 32×32 块 std。⟹ **交付颗粒是满场噪声地板，不是
  孤立尖峰；firefly/outlier 这一族按定义无效。**
- 判据 0/4；连同前四批 = **五条独立干预在交付面全平**。剩余 = 半分辨率去噪尾自身的输出方差
  （`slow_history`、`cv_kernel` 各判过一次），或收口/外部 NRD。
- **灰蒙不是本批**：C0/I20/AF1/I+AF 四档同视图同帧 p1/p50/p99/Mich/低频/被摊平全同
  （`tab_43/44`）；窗口模式 HDR surface（`R16G16B16A16_SFLOAT+eExtendedSrgbLinearEXT`）与
  `/shot` 的 SDR surface（`B8G8R8A8_SRGB+eSrgbNonlinear`）分叉、HDR 侧无输出变换 → 债-201。
  `configs/diagnostics.lua no_hdr=false → true` 可强制 SDR。

## 9. 当前状态（2026-11-18，压缩上下文入口）

### 9.1 提交链（自世界单位起）

- `af3ca908` 世界单位归一到米（`unitScale 1.0` / `hitdist 1.0` / 相机 ×100 / GI 网格 ±116.26；
  tMin 10 cm、近平面 0.043R；债-197 在 A/B 竖直面 GI 上仍开着）。
- `dc8d9bb2` 量具四洞（motion 每行全档位、NRD 臂采集不再 404、`rtgi_hitdist`/`rtgi_fixed2` 读回、
  `--motion truck`）。
- `6b2fb2b1` P2a 第 2 步（两路 split/demod 接进自研尾；门 `rtgi.nrd_split_tail` 默认关）。
- `d20e1150` P2b（逐路方差 + spec 跨帧历史；P2a 的白方块火点根治）。
- **`d1a1f2d1` P3（2026-11-18）** 真 mvZ + 历史置信度 + 置信度驱动的慢历史帽：两枚配置键
  `confidence_extra` / `confidence_extra_spec` 默认 **0**；矩阵结论是**不开**（见 §4 P3）。

### 9.2 用户现场（2026-11-18，`nrd_split_tail = true`）

观感：**清晰度不错、模糊消失、没闪烁、没斑块、噪点有点多**。与读数逐条对上：

| 观感 | 读数 |
|---|---|
| 清晰/不糊 | W 湿面 near dcr 0.1069（N0 0.0699、P2a 0.2724、NRD 0.1327）；湿面 mid mean/p50 1.28（P2a 2.78） |
| 没斑块 | 8px 印子 ρ8 **−0.008**（N0 +0.217）；SP ρ8 +0.110（N0 +0.207、NRD +0.113）；truck 下同样 ≈0 |
| 没闪烁 | 四腿时域自抖动比 P2a 降 **8.3–40×**，回到 N0 量级；lag÷自身地板 1.06–1.19 |
| 噪点略多 | 火点 W near **12/2 = N0 同值**（P2a 220/15）；`block32_std` 0.0321（N0 0.0296、NRD 0.0286）；W 锚格 **5.727 = N0 5.712**（P2a 1242 白方块已除） |

噪点的来源分两半：① 清晰度回来的必然代价（N0 看起来“干净”有一部分是 8px 方核抹平）；
② spec 的 confidence/alpha 差距（NRD 同格 0.087 vs 我们 5.7）——后者是 P3。

### 9.3 P3 之后的状态（2026-11-18）

- P3 已提交 `d1a1f2d1`，默认关；矩阵裁决 `confidence_extra=0`（见 §4 P3）。
- 用户现场仍是**湿面噪点**；P3 矩阵说明时域累积不是主杠杆，主路是 specular 的空间/视角问题。
- 下一步 = §9.4 的驱动量选择器；「spec 空间滤波」只是其中一块策略，不是独立的全图方案。

### 9.4 P4 定案：驱动量选择器（2026-11-18 用户拍板）

- **不做「材质 × 子图」的笛卡尔积。** `nrd_shape` 产生 5 个正交驱动量
  （`specularFraction` / `spatialNeed` / `temporalTrust` / `outlierRisk` / `detailNeed`），
  选择器映射成每像素/每 tile 的策略参数；只有拓扑不同的能力组（全分辨率 remod / 额外一轮）
  才动态插入。全文 → §5.5。
- **为什么**：P3 的 `confidence` 单驱动量当全局门失败；湿面专属子图会组合爆炸；imgqa 的材质
  mask 只做评测真值，运行时只用契约量。
- **第一步（不改渲染）= 驱动量预飞行**：`gbuffer_metalrough` / `rtgi_diffuse_spec` /
  `rtgi_nrd_guides0.z` / `rtgi_nrd_len` 进读回；W/SP 静态；在 `pavement_wet` / `pavement_dry` /
  `wall_mineral` / `metal` / `foliage` 上出分布 + precision/recall/IoU。
- **通过判据（预飞行前先写下来，别调到过）**：湿面召回 ≥ 0.9、非湿面误报 ≤ 0.05；先看分布再定
  阈值。驱动量圈不住就补 `specularFraction`（resolve 的 specular 占比）或 `detailNeed`，不是
  硬上子图。
- **验收**：非目标 mask 不变差是硬反向判据；消融按驱动量做，不按材质做；运行时禁止读材质名。

### 9.5 P4d 之后（2026-11-19，用户机位 U）

- 用户机位 U（`position=(55.921,5.857,33.895)`、`target=(8.343,-8.730,15.566)`、fov 45°）的
  中景颗粒：静止相邻帧（64/65）逐位同，yaw 才有散点；关 RTGI 白点消失 ⟹ GI spec 的时域不稳。
- 湿面距离 p50 11.7 m、79.5% ≤16 m；`wet_far_end` 只覆盖 16–30 m 的 17.5%，E100 静态 −0.4% /
  yaw −2.0% ⟹ 端点不是出口。`wet_far_weight=0.5` 买到 yaw mid −8.7%（`>8` −16.2%），代价
  mid dcr −2.2% + 干面/植被 1.8×；0.5 只当试验档，未翻默认。
- 下一刀 = 核（`wet_spec_step`/抽头数）或时域；`wet_far_end` 作为远处取景的范围键保留，默认 30。

### 9.6 P5a/P5b 之后（2026-11-19）

- pre-pass：输入熵 −7.5…−14.8%、时域后 −3.6…−11.4%、交付面 0；full-res 核/remod：σ ±2–3%、
  UNN 五区反涨 +3.2…+13.0%、remod 无选择性 ⟹ **交付颗粒在交给上采样的半分辨率图里**。
- 下一刀：输入侧钳制（能量 20–30× / min prob 0.05 / RESTIR hitT 过滤）或全像素 anti-firefly
  （P4b 只湿面），或结束；`slow_history`（S 档）与空间核（cv_kernel）已判死。

### 9.7 干面灰蒙：一个光瓣一个估计器（2026-11-20，用户拍板"先修干面灰蒙"；读数 → `/home/robin/program/noisefix/grey/`）

**归因（五臂单变量，U 机位、`pavement_dry` mid 14–26 m，Δ 相对 E0 交付面）**：GI 镜面重建路
（P2，交付臂 unpack 出口去掉镜面项）**亮度 −14.0% / hp +24.4% / 块 std +8.4%**；IBL 环境镜面
（P1）−9.8% / +14.5%；`restir_gi` 的粗糙度 Fresnel 衰减（P5）−2.8% / +3.4%（弱一个数量级，
不做）；贴图 AO（P4）**不可用**——本资产 `orm.r` 是黑图（921600 像元仅 126 非零），不是实现问题。

**裁决**：同一份天空的镜面被算了两遍（ReSTIR 半球采样一次 + IBL 环境镜面一次），而 GI 命中面
用纯白 `baseColorFactor`（债-169）⟹ 反射成灰白纱。植被侧更早有定案（`pbr.slang` 把植被环境镜面
显式置 0，"掠射天空镜像 = 油亮湿感"），ReSTIR 又把这份高光加了回来 ⟹ **一个光瓣只留一个估计器**：
交付臂 GI 只出漫反射，镜面由 IBL 提供（SSR 打开后由 IBL+SSR 提供）。

**实现**：`rgl/shaders/rtgi_nrd_unpack.comp.slang` 的 `splitTail != 0` 支只合成
`diffuseDemod · diffuseScale`，镜面项不参与；`splitTail == 0` 支逐字不动。

**读数**：dry_mid mean **−13.99%** / hp5 **+24.37%** / 块 std **+8.43%**（与归因批 P2 行 36 格全等，
且修后重采的 15 枚附件 + 交付 PNG 与 P2 臂**逐字节相同**）；湿带 mean **−0.75%** / hp +1.08%
（湿面反射仍在 IBL 那条路上）；墙 −3.87%；灌木 **−30.17%**（p1 17.2→6.0，与"植被不算环境镜面"
的定案一致，**观感待用户**）。yaw 交付面：dry_redring `mean|Δ|` **−14.3%**、foliage **−27.1%**、
wet_near **−82.7%**（`>8` 占比 −23.4% / −28.4% / −96.1%）——去掉的是噪声主导的 GI 镜面路。
同构建地板：FIX 重采六区主判据逐位相同、交付面 4/921600 像素差 1 LSB。

**锚**：门关 `93be0118c4c7dadf`、legacy `7dc038e721eb22d0` 各 ×3 命中（本刀不碰这两条路径）；
出厂默认锚换代 **`4ec90dc1073fe308`**（×5 独立进程一致；上一版 `4f2c694c…` = B′ 噪点修复批，
再上一版 `d540764a…`）。

**遗留**：交付臂 spec 链成纯死开销（0.1–0.2 ms 量级，**未实测**，先 `just cpu` 再摘）→ 债-204；
灌木变暗与 wet_near yaw −82.7%（以及 债-202 的湿面方斑是否随之消失）**未目检**，等用户看。
**失效条件**：若将来关掉 SSR 且要求"GI 镜面提供本地（非环境）反射"成为硬需求，本裁决要重估。

### 9.8 OIDN 替换可行性（2026-11-20 调研，**未开工**；用户拍板"降噪待重开思路"，本节只存事实）

本地源 `/home/robin/program/oidn/`（v2.5.1，Apache-2.0，weights 48 MB 同为 Apache-2.0）。
**本机（Radeon 8060S + RADV，无 N 卡）的后端现实**：

| 后端 | 可用性 | 代价 |
|---|---|---|
| CPU（默认） | ✅ | 只缺构建依赖（ISPC 1.30 + TBB；vcpkg 有 `tbb`，**无 `ispc`/`openimagedenoise` port** ⟹ vendored 预编译或自建 ISPC 工具链） |
| SYCL | ❌ 只认 Intel GPU | — |
| CUDA | ❌ 本机无 NVIDIA | 仅目标机有 N 卡时可选 |
| HIP | ⚠️ 内核表含 **gfx1151**（本机 GPU），但需 **ROCm ≥ 6.4.2**；**Linux + HIP 不支持外部 semaphore 导入**（2.5.0 changelog；仅 CUDA Linux / HIP Windows 有）⟹ 与 Vulkan 只能 dmabuf/FD 手工同步 | 整条 ROCm 用户态 + 每架构 kernel + 跨 API 同步 R&D |

**代价要点**（详见 2026-11-20 会话记录，落盘 `/home/robin/program/noisefix/`）：
- 现有自研空间尾全 GPU：à-trous 三轮 0.154 ms + upsample 0.038 ms（加 wet/pack/unpack < 0.3 ms，`docs/还债实测数据.md`）。OIDN CPU = 读回 0.5–1.5 ms + 推理（未测）+ 上传 + **同步点**（同步做 = 每帧等一次 GPU 排空，`cull_replay=gpu_sync` 已被这条判死；异步 = 给 GI 加一帧延迟）。**性能差 10–50× 量级，且质量未知**。
- OIDN **纯空间、不保证时域稳定** ⟹ ReSTIR temporal 不能省；输入需重建出射 radiance + clean albedo/normal/depth，解调/重调制桥接与湿面/火点能力要么重建要么失去。
- RT 模型按"独立采样 path-tracing beauty"训练，本链输入是时空复用后的相关样本且只有 GI ⟹ 收益未知。
- 自写 Vulkan compute 推理后端 = 权重资产管线 + 通用卷积内核 + 与官方实现的 golden 对拍 + 模型版本绑定，**几周起步**，且同时维护模型与内核，与"少养一套尾"的初衷相反。

**唯一便宜的否证实验（未跑）**：离线用现有 `raw` 采集跑 OIDN CPU，量质量（hp/t2f/块 std/dcr，与现有表同尺）与时间（640×360 / 1280×720，FAST/BALANCED），看能否跨过 债-200 的地板。若跨不过 ⟹ OIDN 整线关掉。
**失效条件**：设备换成有 CUDA 的 N 卡机器、或本机装 ROCm 并支持 semaphore 导入、或官方推出 Vulkan 后端时，本节的"不可行"结论要重估。
