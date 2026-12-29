# 去噪尾第二阶段：P2/P3 合同、P4 定案与尾巴

> 本文只回答：已定的判断、P2/P3 合同、P4 定案（已不再排）、判据边界、湿面线索、OIDN 尾巴。
> 执行记录与逐批读数已删（原文 git）；现行状态入口 = `docs/denoiser_completion_plan.md` §15，
> 实验读数原文 = `git:docs/denoise_shape_plan.md`（2026-12-29 删）。
>
> ⚠ **2026-11-22（债-204）**：spec 那条链（spec temporal / 三轮 spec à-trous / 湿面后置滤波 /
> 四张 `_spec` 历史 + 对应附件与配置键）已整条摘掉；`rtgi.denoise.wet_spec_filter` /
> `wet_spec_step` / `wet_spec_firefly` / `confidence_extra_spec` / `wet_far_weight` /
> `wet_far_end` 六枚键随之删除。本文 §4 里关于 "spec 那一路 / 湿面后置滤波" 的段落全部是
> **删除前的历史记录**，不构成现行指令。`rtgi.restir` / `rtgi.denoise_shape` / `rtgi.denoise_split_tail`
> 三枚出厂默认仍为 **true**；legacy 尾回退 = 三枚 `--set` false。门关锚 `a8b65653…` /
> legacy 锚 `68a09034…`（2026-11-20 近级 c0 换代后的现行值；都带 `--start-frame 64`）；
> 门开/出厂锚 = **`649ede97…`**（2026-11-20 近级 `shadow_lod_near=6`；上一版 `d4e53613…`
> = F10 相对深度门；再上一版 `4ec90dc1…`（单镜面估计器）/ `4f2c694c…` / `d540764a…`，见 §9.7
> 与台账的锚声明块）。
> 物理分支 `feat/physics-jolt` 已并入（merge `49e3976c`）。

> **2026-12-29 压缩**：§2 测量矩阵、§3 四个工具洞（已落地）、§5 旧刀重放清单、§8 执行记录、
> §9.1–§9.6 状态日志已删，原文见 `git log --all -- docs/denoiser_replay_plan.md`。
> 现行状态入口 = `docs/denoiser_completion_plan.md` §15；实验读数原文 = `git:docs/denoise_shape_plan.md`（2026-12-29 删）。
> 本文只留：已定判断、P2/P3 合同、P4 定案、判据边界、湿面线索、OIDN 尾巴。

## 1. 已定的判断（不要再翻案）

- **ReSTIR 不是第一嫌疑**：真 NRD 在同一份信号上干净；P1.5 把 hitDist 从退化档标定后，NRD 的输出
  变了 15–25× 地板，而湿面方斑的规则度/间距/强度在第三位小数以下不动 ⟹ **方斑也不是 hitDist**。
- **自研尾的差距是"我们的尾"，不是"信号"**：同一份输入交给 NRD 能干净 ⟹ 信息够。
- 下一步不是继续找 ReSTIR 的错：**归因要落在"我们的尾"的哪一环**，不在信号侧。

---

## 4. P2 / P3：把 `denoise_shape` 的合同接全

### P2 split + demod（自研尾也吃）

#### 先对齐口径（这一步最容易做错）

- **自研 ReSTIR 尾是"出射"口径**：`light.frag` 的 `readRtgiFinalBrdf()` 分支把
  `rtgi_diffuse_full` **直接加**（`restir_resolve` 写的是 `BRDF·radiance·visibility`，
  diffuse+specular 已合并）；**legacy 臂（`restir=false`）才是入射口径**，走 `rtgiDiffuse`
  （π 与 albedo/π 在那里乘）。P2 改的是 ReSTIR 臂 ⟹ **出口必须重建"出射"**，
  消费者不用改；若错误地重建"入射"，会双乘 albedo（金属面直接黑）。
- 外部臂的公式就是标准分解（rtgi_denoise_external_unpack.comp.slang）：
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
  moments；temporal/à-trous **各跑两路**（共享 guides 与同一份 variance）；`rtgi_denoise_unpack`
  改成"重建出射"（用全分辨率 `gbuffer_albedo`/`gbuffer_metalrough`，逐纹素与 adapter 同口径，
  块左上 `half*2`），再交给现有 `rtgi_upsample`。
  - 这一阶段的收益 = 滤波器里不再有 albedo 纹理（"纹理污染细节"那一列），
    specular 仍共享 diffuse 的方差，可能不够干净——**先量**。
- **P2a 第 1 步（2026-11-18 落地，只接线不改变画面）**：门 `rtgi.denoise_split_tail`（默认 **false**）
  + 附件 `rtgi_fixed_moments`（第 2 步改名 `rtgi_fixed_variance`；`kRtgiMomentFormat` + 半分辨率 + storage）+ `restir_resolve` 的
  **第四条**输出边 + push 末格 `splitTail` + shader 的 `g_out3`（binding 16，门关档别名到
  `rtgi_fixed2` 的槽且一次都不写）。合取折点：图侧 `decorateRtgiTracePass::splitTailArm`、
  装配侧 `main_gi.cppm::splitTailArm`，两边同形；蕴含/互斥判点 = `computeFeatureActivation`
  （`denoise_external` 同时开 = 拒启动，实测两条消息各点名自己那一半）。
  ⚠ **本步的已知状态：那张图当前没有任何读者**（`g_out`/`g_out2` 的通道语义仍是旧的，
  门开档 `g_out3` 与 `g_out2` 内容重复）。第 2 步把 pack 的矩输入与 temporal 的 `g_moments`
  按同一个判点改指它，并把两路 demod 接进 `g_out`/`g_out2`、unpack 改建成重建出射。
  逐位读数（2026-11-18 本机 AMD 8060S）：自研尾臂（`restir` + `denoise_shape`）第 64 帧
  门开 vs 门关 = PNG sha256 `93be0118…` 同一张（各两跑，四种组合全等）；`regress ab` 对 HEAD
  逐位相同（A/B 各三跑同一哈希，跨构建 0 像素差异）。判据 = `tests/test_render_graph.cppm`
  的 `rtgi.denoise_split_tail 的门控`（含三个反向半边）+ `tests/test_restir_gi.cppm` 的
  `P2a 矩搬家源树契约`（写点/门/算式/折点/表各钉一次，六条变异逐条验过有牙）。
- **P2a 第 2 步（2026-11-18 落地，门默认关）**：门开档把两路 demod 真正接进滤波器 ——
  pack 写第五张 `rtgi_denoise_radiance_spec`（读 `rtgi_fixed2` 的 specularDemod），矩源按同一判点
  改指 `rtgi_fixed_variance`（第 1 步叫 `rtgi_fixed_moments`；载荷必须是**纯方差** `var·weightSum²`，
  不是二阶矩：本档 `m1` 是 demod 信号，`O² − demod²` 会把 albedo/F0 乘子的平方当成方差）；
  temporal/à-trous 各多一条 **specular 实例**（共享 guides 与同一份方差；spec **无跨帧历史**，
  `withHistory=false`，只走空间滤波）；unpack 门开档读 `rtgi_diffuse_spec` + 块左上全分辨率材质，
  按 `diffuseDemod·albedo·(1−metallic) + specularDemod·max(F0,0.01)` 重建**出射**；门关档仍是
  逐字节恒等拷贝。新门/新附件只在 `restir && denoise_shape && denoise_split_tail` 申报
  （原文多一条 `&& !denoise_external`，随 vendor 外部臂 2026-11-20 删除一并去掉）。
  🔴 **修掉的两个接线错（都是回归网抓到的，不是设计改动）**：
  ① `restir_resolve` 正常出口的 `g_out3` 写点 `if` **缺花括号** ⟹ `g_out3` 无条件写，而门关档它
  别名到 `rtgi_fixed2` 的 storage ⟹ 二阶矩被覆盖成纯方差（指纹：`rtgi_fixed2` 三通道 mean 相同）；
  ② `RtgiDenoiseUnpack` 构造体**漏 `this->splitTail = splitTail;`** ⟹ 门开档 push 位恒 0、shader 一直走
  恒等拷贝（旧“门开 sanity”实际是 demod 直通，交付图 +89.8%；那批读数已作废）。
  读数（本机 AMD 8060S）：自研尾门关 `just regress ab --set restir=true --set denoise_shape=true` →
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
  - spec 历史：四张 `rtgi_denoise_hist{,2,_len,_fast}_spec` + 四条帧末 commit
    （`kRtgiDenoiseCommitsSpec`），`withHistory` 形参删除、由 `histNames` 承重（三条 static_assert：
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

- `RtgiDenoiseTemporal` / `RtgiAtrous` / `RtgiUpsample` 已经按名字参数化
  （`AtrousInputNames` / `kRtgiAtrousStages`）；加一条 **signal 维度**（diffuse/specular）
  或第二张 stage 表，**不要复制 shader**。
- 图侧新增的半分辨率附件：`rtgi_denoise_radiance_spec` / `accum_spec` / `hist_spec` /
  `len_spec` / `hist_len_spec` / `diffuse_spec`；unpack 之后只保留**一张**合并的
  `rtgi_denoise_diffuse` 给 upsample（与外部臂同形）。
- 门控：`splitSpecular=0`（legacy 自研臂）与 `denoise_external`（外部臂）都必须**逐位不变**；
  新增的门只开在"自研尾 + split"这一档。
- `just reflect`（push 多一格/三出）与固定附件条数的测试同步；`test_render_graph` 要加
  反向半边（门关档没有 `_spec` 附件、`g_out3` 不写）。

#### 验收

- 同一信号（W 湿面 + SP 方斑 + A/B 门框）× 四臂（N0 / NEW / NRD / 真空参照）：
  逐区域表 + 规则度 + 目检；重点看**湿面细节**（DCR/块 std 不再被纹理主导）、
  **材质边缘**（不能出现双乘 albedo 的暗边）、**火点/方差**（共享方差是否变差）。
- `splitSpecular=0` 与 `denoise_external` 两档改前/改后逐位（或 SSIM 1.0）；
  `rtgi_diffuse_full` 的 mean 与 N0 同量级（重建口径正确的第一道检查）。

### P3 真 mvZ + 历史置信度 + 置信度驱动的慢历史帽（2026-11-18 落地，门默认关）

- **真 mvZ（替掉假 0）**：`rtgi_denoise_pack` 用 `readTaaPrevViewProj()` 把当前世界点投回上一帧，
  `prevViewZExpected = (prevViewProj·P).w`；`mvZ = prevViewZExpected − sceneViewDepth(P)`。
  这是**独立于历史**的预测量（相机矩阵给），不是 `h.a − viewZ` 的循环定义。三档都写
  `motion.z`；门关/外部档不读它。
- **历史置信度（替掉假 1.0）**：`rtgi_denoise_shape.slang::denoiseHistoryConfidence(prevZ, prevViewZExpected,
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
  `denoiseHistoryConfidence` 的 op27 数值锚（完美=1 / 阈值=0 / 反向=0 / 单调）+ push/绑定/附件
  条数与门关反向半边。

## 5.5 P4 定案形态：驱动量选择器（2026-11-18 用户拍板）

> **2026-11-22 后**：spec 相关的 P4 分支随债-204 一并消失，**不再排**；本节只留设计定案，不再有执行计划。

**不做「材质 × 子图」的笛卡尔积。** 湿面、干面、金属、植被各来一条子图，最后图会变成没人说得清
哪条路径在哪个像素上生效的组合矩阵。正确形态：

> **一个参数化的尾 + 少数几个正交驱动量。`denoise_shape` 只负责产生驱动量；选择器把驱动量映射成
> 每个像素 / 每个 tile 的策略参数；只有「pass 拓扑不同」的能力组才动态插入。**

「湿面」因此不是一条专属子图，而是驱动量空间里的一个区域（specular 占比高、roughness 低、
metallic 低、spatialNeed 大、temporalTrust 低）——它自动落到「spec 空间核 + 短历史 + 强 outlier
抑制」这组参数上，不需要 `if (wet)`。

**驱动量（5 个，全部来自现有 denoise_shape 信号）**：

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

**自动激活**：`strategy_classify` 读 denoise_shape 的 guides（roughness/metallic/hitDist/variance/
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
`rtgi_denoise_guides0.z`、`rtgi_denoise_len` 加进读回，采 W/SP，算 5 个驱动量在各 imgqa mask 上的分布，
选阈值/映射并报 precision/recall/IoU。驱动量圈不住湿面就不往下走；圈得住再参数化尾，拓扑能力组
等驱动量证明需要再上。

---

## 6. 判据边界

- **静态差异不敏感，运动是主判据**；静态只用来证明"没引入新噪声"。
- **不拿静态 bake 当 GT**：它是 SH9 截断的（−20~26% vs 直接真值）。
- **误差搬家原则**：把误差从"看得见的栏"（噪点/火点/方斑）搬到"看不见的栏"（滞后/发软）；
  但滞后不能超过"快速运动开始拖影"的那条线（`lag÷自身地板` 与快档行间 Δ）。
- NRD 自己也有毛病（湿面快速推拉方斑），**不追着复刻它的 bug**；它的毛病只用来划"这不是我们该修的"。
- 所有读数必须能追溯到落盘文件；`/tmp` 不是长期存放点，读数目录用 `/home/robin/program/`。

---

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

### 7.3 下一步要量的（2026-11-18 记；若重开湿面观感从这里接，单实例）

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

---

## 9. 收尾状态与尾巴（原 §9.1–§9.6 已删）

> P3 矩阵裁决、用户现场、P4d/P5a–P5c 的逐批状态已删；读数在 `git:docs/denoise_shape_plan.md`，
> 原文在 git。下面只留两条仍可被引用的结论：单镜面估计器（§9.7）与 OIDN 可行性（§9.8）。

### 9.7 干面灰蒙：一个光瓣一个估计器（2026-11-20，用户拍板"先修干面灰蒙"；读数 → `/home/robin/program/noisefix/grey/`）

**归因（五臂单变量，U 机位、`pavement_dry` mid 14–26 m，Δ 相对 E0 交付面）**：GI 镜面重建路
（P2，交付臂 unpack 出口去掉镜面项）**亮度 −14.0% / hp +24.4% / 块 std +8.4%**；IBL 环境镜面
（P1）−9.8% / +14.5%；`restir_gi` 的粗糙度 Fresnel 衰减（P5）−2.8% / +3.4%（弱一个数量级，
不做）；贴图 AO（P4）**不可用**——本资产 `orm.r` 是黑图（921600 像元仅 126 非零），不是实现问题。

**裁决**：同一份天空的镜面被算了两遍（ReSTIR 半球采样一次 + IBL 环境镜面一次），而 GI 命中面
用纯白 `baseColorFactor`（债-169）⟹ 反射成灰白纱。植被侧更早有定案（`pbr.slang` 把植被环境镜面
显式置 0，"掠射天空镜像 = 油亮湿感"），ReSTIR 又把这份高光加了回来 ⟹ **一个光瓣只留一个估计器**：
交付臂 GI 只出漫反射，镜面由 IBL 提供（SSR 打开后由 IBL+SSR 提供）。

**实现**：`kdx/shaders/rtgi_denoise_unpack.comp.slang` 的 `splitTail != 0` 支只合成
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
灌木变暗与 wet_near yaw −82.7% 曾**未目检**；2026-11-22 用户窗口目检确认 **债-202 的湿面方斑已消失**。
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
- 现有自研空间尾全 GPU：à-trous 三轮 0.154 ms + upsample 0.038 ms（加 wet/pack/unpack < 0.3 ms，`git:docs/还债实测数据.md`）。OIDN CPU = 读回 0.5–1.5 ms + 推理（未测）+ 上传 + **同步点**（同步做 = 每帧等一次 GPU 排空，`cull_replay=gpu_sync` 已被这条判死；异步 = 给 GI 加一帧延迟）。**性能差 10–50× 量级，且质量未知**。
- OIDN **纯空间、不保证时域稳定** ⟹ ReSTIR temporal 不能省；输入需重建出射 radiance + clean albedo/normal/depth，解调/重调制桥接与湿面/火点能力要么重建要么失去。
- RT 模型按"独立采样 path-tracing beauty"训练，本链输入是时空复用后的相关样本且只有 GI ⟹ 收益未知。
- 自写 Vulkan compute 推理后端 = 权重资产管线 + 通用卷积内核 + 与官方实现的 golden 对拍 + 模型版本绑定，**几周起步**，且同时维护模型与内核，与"少养一套尾"的初衷相反。

**唯一便宜的否证实验（未跑）**：离线用现有 `raw` 采集跑 OIDN CPU，量质量（hp/t2f/块 std/dcr，与现有表同尺）与时间（640×360 / 1280×720，FAST/BALANCED），看能否跨过 债-200 的地板。若跨不过 ⟹ OIDN 整线关掉。
**失效条件**：设备换成有 CUDA 的 N 卡机器、或本机装 ROCm 并支持 semaphore 导入、或官方推出 Vulkan 后端时，本节的"不可行"结论要重估。
