// restir_gi_algebra.comp.slang —— [测试专用] 真 `restir_gi.slang` / `rtgi_denoise_shape.slang`
// 的设备端代数与去噪形状契约探针
//
// ## 为什么需要它
//
// `tests/test_restir_gi.cppm` 测的是 **CPU 侧抄写的同一套代数**（Make/Combine/Finalize/Shade
// 四条公式），它**不会**因为 `kdx/shaders/restir_gi.slang` 改错而变红——那正是「测试在教引擎
// 怎么写」的反面。本文件把**引擎真模块** import 进来，在设备上跑一遍闭式输入，让 shader 侧
// 的四则运算（含 0 分母、pdf<=0、随机选中判据）也有机器判据。
//
// 🔴 这里 import 的是**源模块本身**（`kdx/shaders/restir_gi.slang`，经
// `compile_slang_imports` 的 `-I` 找到），不是测试侧副本。别把它改成镜像：镜像与真文件的
// 漂移会让本用例在真模块改坏时保持全绿（先例 → `test_izb_engine_contract.cppm` 文件头）。
//
// ## 输入/输出都走 R32_SFLOAT storage image（不是 buffer）
//
// 理由只有一条：测试夹具已经验证过 `makeImage` / `writeImage` / `readImage` 这条回读链路
// （`test_device_primitives` 的 golden），复用它就不会把「buffer 映射错」混进「代数错」。
// 每个 case 占输入 32 个 float、输出 16 个 float；宽 = caseCount×32 / ×16，高 = 1。
// 这张表的字段位置**只在本文件与 `test_restir_gi_algebra.cppm` 各出现一次**，两边必须同步；
// 它只是测试协议，不是引擎契约（所以没有生成物）。
//
// ## 输入槽位（每个 case 32 个 float）
//
//   [0] op                    0=Make（`Push` 的 target 取 1）1=合并（`PushNormalized`）
//                             2=收尾 basic（`Close`）3=收尾 bias-corrected（`Close`）
//                             4=Shade 5=Pack 6=Unpack 7=空状态（零初始化）
//                             8=去噪 normal/roughness 9=去噪 radiance/hitDist
//                             10=去噪 motion 11=去噪 confidence 12=去噪 demod roundtrip
//                             13=Jacobian（**两因子** + 两条带的处置，成对判）14=TargetPdf（**标准 BRDF 口径**）
//                             15=（保留：原 boiling 判据，2026-11-13 删除，编号不复用）
//                             16=ValidNeighbor（表面匹配：法向 + 线性视深相对差）
//                             17=BrdfTimesNoL（BRDF 单方向闭式，见下面 op17 那条）
//                             18=MaterialSimilar（规格 §2.8 的三条判据，见下面 op18 那条）
//                             19=SurfaceMaterial（surface2 的 12+12 bit 打包/解包往返，见 op19）
//                             20=DiLight（DI 灯采样纯函数契约：点光/方向光 + target PDF）
//                             21=DiReservoir（DI reservoir 代数：pack/unpack 往返 / combine /
//                                finalize；被测 = `rtgi_di_reservoir.slang` 真模块）
//                             22=DenoiseAabb（邻域包围盒：逐通道 min/max 的盒钳住历史；被测 =
//                                `rtgi_denoise_shape.slang` 真模块，详见下面 op22 那一条）
//                             23=DenoiseReproject（半分辨率重投影的**对齐口径**：样本点 UV 与
//                                UV→下标的取整；被测 = 同一份真模块，详见下面 op23 那一条）
//                             24/25 = **保留空槽**（24 = 原 Catmull-Rom 重采样那一刀的探针，刀已
//                                整件回退，见 `git:docs/denoise_shape_plan.md` §6.1.0.19；25 = 原 à-trous
//                                径向圆盘核探针，同刀回退，归因见 §6.1.0.20。编号**不复用**）
//                             26=DenoiseNormHitDist（去噪命中距离归一化 `denoiseNormHitDist`；P1 真 hitDist，P1.5 加米刻度 s，
//                                详见下面 op26 那一条）
//                             27=DenoiseHistoryConfidence（历史置信度 `denoiseHistoryConfidence`；P3 真 mvZ
//                                与慢历史帽加成，详见下面 op27 那一条）
//                             28=DenoiseBilinearFold（2×2 双线性取格的坐标/权重 + 支撑折减 α；
//                                2026-11-19 噪点批，详见下面 op28 那一条）
//                             29=AtrousEdgeWeight（粗糙度感知法向门 σ_eff = σ_n + r⁴ 与共享核的
//                                权重；2026-11-19 噪点批，详见下面 op29 那一条）
//   [1] random                合并（`PushNormalized`）的随机数
//   [2] targetPdf             合并的 incoming 目标 PDF
//   [3] selectedTargetPdf     收尾 basic 档的被选中样本目标 PDF
//   [4] numerator             收尾 bias-corrected 档的分子
//   [5] denominator           收尾 bias-corrected 档的分母
//   [6..8]   A.position       [9..11]  A.normal       [12..14] A.radiance
//   [15]     A.pdf            [16]     A.weightSum    [17]     A.M          [18] A.age
//          ⚠ 上面这些槽名 = **C++ 侧协议 struct**（`Fields`）的字段，不是引擎 reservoir 的
//            字段；引擎侧对应 `est.weight` / `est.pooled` / `est.tenure`（规格 §2.1 的
//            `weightSum` / `M` / `age`）。协议名不跟着改：改它要连动 21 个 op 的期望表，
//            而它只是测试协议、不是引擎契约。
//   [19..21] B.position       [22..24] B.normal       [25..27] B.radiance
//   [28]     B.pdf
//   [29..31] 保留（op14 复用为 albedo 的 y/z，见下面那张表；其余 op 恒 0）
//
// ## op13 / op14 / op17 复用哪些槽（名字按各自的语义读，不是 reservoir 字段）
//
//   op13（Jacobian **两因子** + `restirGiKeepJacobian` 的两条带）  A.position = **当前接收面**位置，
//                     A.normal = **样本**位置，A.radiance = **样本法向**，B.position = **旧接收面**位置。
//     输出 [0]=距离因子原始值、[1]=朝向因子原始值、[2]=合成 J 原始值、[3]=kept（1 留 / 0 丢）、
//          [4]=判定后的 J、[5]=判定后的距离因子、[6]=判定后的朝向因子、[7]=1.0（跑到了）。
//     🔴 两条因子**分别**交回（而不只是一个合成 J）才有本轮的判据：乘积把"离得远近差很多"与
//        "看它的角度差很多"混成一个数，只有分开才看得出**哪一条轴**在拦这条样本。
//        [0..2] 是判点**之前**取的原始值，[4..6] 是判点钳过之后的值 —— 两组并排才钉得住
//        "钳在哪条轴、钳了多少"（丢弃时 [4..6] 全写 0 = 没有任何可用量）。
//     🔴 本 op 存在的理由 = 本仓把退化分支写成 `return 0`（而不是 1），而 CPU 那份镜像
//        不会因为 `restir_gi.slang` 改错而红。这条 op 打的是**引擎真模块**。
//   op14（TargetPdf，**2026-11-11 起是标准 BRDF 口径**）
//     A.position = 样本位置，A.normal = 样本存储法向，A.radiance = 样本裸 L，
//     A.pdf = sky flag（>0.5），**A.weightSum = metallic**，**A.M = roughness**，
//     B.position = 接收面位置，B.normal = 接收面法向，B.radiance = 接收面视线方向 V，
//     **B.pdf = albedo.x**，**[29] = albedo.y**，**[30] = albedo.z**（复用"保留"三格里的两格；
//     C++ 侧对未用的 [31] 仍写 0，哨兵判据要求"每个输入槽都被写过"）。
//     输出 [0]=target、[1]=余弦（`restirGiSamplePdf`）、[2]=`luminance(brdfTimesNoL)`、
//          [3]=真密度 p（`cosToSolidAnglePdf`，见下面那条为什么还留着它）。
//     🔴 **口径变了，说清免得读成笔误**：旧 op14 的 target 是 `lum(L)·cos/π`（B′ 的替身），
//        现在是 `lum(L ⊙ brdfTimesNoL)`，**不再含采样密度**。那为什么 [3] 还要交回密度？
//        因为 `p = cos/π` 这条测度**仍然承重**（`Push` 的 `est.weight = 1/p`、
//        `restirGiJacobian` 的测度对账都靠它），而 [1] 与 [3] 摆在一起才是它的机器判据：
//        `cosToSolidAnglePdf` 退化成 `return cosTheta` ⟹ [1] == [3]，本条红（M14）。
//        三条一起交回（target / 余弦 / 密度）还同时钉住"target 里**没有**密度"：
//        有人顺手把 `· p` 加回去，[0] 会偏离独立算出的期望，而 [1]/[3] 不动。
//   op17（BrdfTimesNoL，**本刀新增**）
//     A.normal = N，B.normal = V，B.position = L（shader 内 normalize），
//     A.radiance = albedo，A.pdf = metallic，A.weightSum = roughness。
//     输出 [0..2] = `brdfTimesNoL` 的 rgb、[3] = NdotL、[4] = 1.0（跑到本分支）。
//     🔴 存在的理由 = 把 BRDF 从 target 里**单独摘出来**钉：op14 的 [0] 是 `lum(L⊙b)`，
//        b 写错与 L 的乘法写错在那里混成一个标量，分不开归因。op17 直接交回 float3 b 本体，
//        于是"NdotL 忘了乘""F0 没用 metallic 混""GGX 的 epsilon 丢了"三种错各有独立的红点。
//   op18（MaterialSimilar，**本刀新增**）
//     A 材质：A.radiance = albedo、A.pdf = metallic、A.weightSum = roughness；
//     B 材质：B.radiance = albedo、B.pdf = metallic、B.weightSum = roughness。
//     两侧都经 `restirGiMakeMaterial` 构造（钳 roughness 下限 0.03，与产品同一个构造点）。
//     输出（16 槽）：
//       [0] = `restirGiSameSurfaceKey(ka, kb)` 的 bool（ka/kb = 两侧的表面键）
//       [1] = roughness 子判据 bool（`restirGiWithinRelativeTolerance`，阈值 0.5）
//       [2] = specularF0 子判据 bool（亮度差 ≤ 0.25）
//       [3] = albedo 子判据 bool（亮度差 ≤ 0.25）
//       [4] = `ka.reflectivity`（= `luminance(restirGiSpecularF0(a))`）
//       [5] = `kb.reflectivity`（= `luminance(restirGiSpecularF0(b))`）
//       [6] = `ka.albedoLuma`（= `luminance(a.albedo)`）
//       [7] = `kb.albedoLuma`（= `luminance(b.albedo)`）
//       [8] = 1.0（跑到本分支的哨兵）、[9..14] = 0、[15] = 1.0
//     🔴 存在的理由 = `restirGiSurfaceKeyOf` / `restirGiSameSurfaceKey` 是 `restir_gi.slang`
//        的**真函数**，
//        CPU 那份镜像不会因为它改错而红。三个子判据分别交回 ⟹ "整体恒真/恒假" 与
//        "某一半写反了" 分得开；[4..7] 又钉住 `restirGiSpecularF0` 的
//        `lerp(0.04, albedo, metallic)` 真的被算出来（不是只回一个 bool）。
//        阈值在测试侧各写一份（下面是 `kTestMaterial*Threshold`）：它们是对拍协议的一部分，
//        与产品具名常量分开，产品阈值漂了会让 [0] 与 [1..3] 的合取不一致，从而红。
//   op19（SurfaceMaterial，**本刀新增**）
//     A.radiance = albedo、A.pdf = metallic、A.weightSum = roughness、A.M = valid（1/0）。
//     用 `restirGiMakeMaterial` 构造表面并把 `valid` 写进去，然后**真走三张图的**
//     `restirGiPackSurface0/1/2` → `restirGiUnpackSurface` 往返。
//     输出：[0..2] = unpack 后的 albedo、[3] = metallic、[4] = roughness、[5] = valid、
//           [6] = 1.0（跑到本分支）、[7..14] = 0、[15] = 1.0。
//     🔴 容差按 1/4095 量级（12-bit 量化是设计的一部分），C++ 侧用 per-case 容差，不拿
//        1e-5 卡死；无效表面 = packSurface2 的 `-1.0` 哨兵 ⟹ unpack 出 valid=0 + 零材质
//        （roughness 仍经 `restirGiMakeMaterial` 的下限 = 0.03）。
//   op20（DiLight，**本刀新增**）
//     DiLight（A）：A.position = light.position、A.normal = light.direction、
//                   A.radiance = light.radiance、A.pdf = range、A.weightSum = type
//                   （0 = directional / 1 = point）。
//     接收面（B）：B.position = P、B.normal = N、B.radiance = V；
//                  albedo = (B.pdf, [29], [30])、metallic = A.M、roughness = A.age。
//     输出：[0..2] = sample.position、[3..5] = sample.normal、[6..8] = sample.radiance、
//           [9] = sample.solidAnglePdf、[10] = diLightTargetPdf、[11] = 1.0（跑到本分支）、
//           [12..14] = 0、[15] = 1.0。
//     🔴 存在的理由 = `rtgi_di_light.slang` 是 Stage 1 的**纯函数契约**（点光衰减走
//        `point_light_model.slang` 唯一实现、方向光远处点、target 必须过 BRDF）；
//        CPU 镜像按本仓灯模型手写，不抄 shader。op20 只喂普通点光（isFixture=false）。
//   op21（DiReservoir，2026-11-13：规格 §2.4 的**本仓**通道布局，六个逻辑字段）
//     被测 = `rtgi_di_reservoir.slang` 的 encode/decode/combine/finalize/stream（真模块）。
//     子模式 = `[3]`；random = `[1]`；targetNew/piSum = `[2]`。
//     基准 reservoir（A 侧）：lightIndex = A.pdf、u/v = A.pos.xy、weightSum = A.weightSum、
//       M = A.M、targetPdf = A.nrm.x、**age = A.age**。
//     邻居 reservoir（B 侧）：lightIndex = B.pdf、u/v = B.pos.xy、M = B.pos.z、
//       weightSum = B.weightSum、targetPdf = B.nrm.x、**age = B.reserved30**。
//     unpack 子模式（手工组装两张字）：A.pos = (uvLow, uvHigh, lightIndex)、
//       A.nrm = (weightSum, targetPdf, 0)、A.rad = (M, age, 0)。
//       （旧协议的 validBit / 可见性位 / 距离位都没有了。）
//     输出：
//       pack     → [0]=lightIndex [1]=**灯下标字的 bit31（必须恒 0）** [2]=uvLow [3]=uvHigh
//                  [4]=weightSum [5]=targetPdf [6]=M（res1.x，原值） [7]=age（res1.y，原值）
//                  [8]=res1.z（**必须恒 0**，保留槽） [9]=res1.w（**必须恒 0**）
//                  [10..12]=0 [13]=1 [14]=diReservoirIsValid(base, 0xffff) 的 bool [15]=1
//       unpack   → [0]=lightIndex [1]=u [2]=v [3]=weightSum [4]=M [5]=targetPdf [6]=age
//                  [7]=1 [8..14]=0 [15]=1
//       combine  → [0]=lightIndex [1]=weightSum [2]=M [3]=targetPdf [4]=age
//                  [5]=selected [6]=1 [7..14]=0 [15]=1
//       finalize / spatial-same / bias → [0]=weightSum [1]=M [2]=targetPdf [3]=1
//       （5）storeVisibility（**已删除，2026-11-13**）：编号不复用，[0..14]=0、[15]=1
//       （6）reuseVisibility（**已删除，2026-11-13**）：编号不复用，[0..14]=0、[15]=1
//       （9）已退役：原 boiling 判据（2026-11-13 删除）；编号不复用，本槽恒 0
//       bias-same（10）→ [0]=naive.weightSum [1]=bc.weightSum [2]=同值标志 [3]=M [4]=1
//       MFactor（11）  → [0]=factor [1]=1
//       pairWeight（12）→ [0]=weight [1]=1（w0=[1] w1=[2] m0=[4] m1=A.pdf）
//       stream（13）   → [0]=lightIndex [1]=weightSum [2]=M [3]=targetPdf [4]=age
//                        [5]=selected [6]=canonicalWeight(必须 0) [7]=1
//       pairwiseSeq（14）→ [0]=lightIndex [1]=weightSum [2]=M [3]=targetPdf [4]=age
//                        [5]=canonicalWeight [6]=1
//         （canonical=A、neighbor=B；nn=[2] nc=[4] cn=[5] cc=[6] numSpatial=[7]）
//       temporalSeq（15）→ [0]=lightIndex [1]=weightSum [2]=M [3]=targetPdf [4]=age
//                        [5]=selectedCur [6]=selectedHist [7]=isValid(held) [8]=hasCandidates(held)
//                        [9]=pi [10]=piSum [11]=canonicalWeight(必须 0) [13]=kFirstCandidateRandom
//         （cur=A、hist=B；cur 的首条随机数=A.pos.z、hist 的随机数=[1]、tHist=[2]、
//          temporalP=[4]、prevM=[5]。A 可以是「只有候选数」那一档 ⟹ 规格 §4.1 的遮挡产物，
//          本档是它唯一的数值落点）
//       [15] = 1.0（跑到本分支）
//   op22（DenoiseChanStats，2026-11-15 M2：邻域 μ±γσ = 慢历史的界；替掉 B 刀的邻域包围盒）
//     被测 = `rtgi_denoise_shape.slang` 的 `denoiseChanStatsNew` / `denoiseChanStatsAdd` / `denoiseChanStatsClip`
//     加 `denoiseLinearToYCoCg` / `denoiseYCoCgToLinear`（**真模块**：产品那条 3×3 循环吃的就是这五个）。
//     子模式 = `[3]`：0 = 吃输入的 gamma 档、1 = 吃**探针自带档** `kProbeClipGamma`(=2)、
//       2 = 无裁剪往返、其余 = 恒 0（编号不复用，与 op15/21 的退役槽同一条纪律；原「无盒往返」
//       那一档语义不变）。⚠ 子模式 1 在 2026-11-17 之前吃的是**产品常量** `kFastClipGamma`
//       （那时产品的 γ 与探针的 γ 是同一个符号）；产品的 γ 搬进配置（`rtgi.denoise.clip_gamma`
//       → push）之后 GPU 侧拿不到它，本档改成钉探针自己那份数，"出厂档 = 2"由 CPU 侧与
//       `RuntimeConfig{}.rtgiDenoise.clipGamma` 对账（判据在 `tests/test_restir_gi_algebra.cppm`）。
//     槽位：gamma = `[1]`、并入格数 = `[2]`、待钳值(线性 RGB) = A.pos、A.nrm = 未用（旧起盒格槽，
//       新算式没有"起点格"了：统计从**空**起底，这本身是被测项），
//       四格邻居 = (A.rad, A.pdf) (B.pos, B.pdf) (B.nrm, B.weightSum) (B.rad, B.reserved30)
//       —— 每格的 rgb 与其**帧数**成对给（帧数就是 valid：> 0.5 才参与），**四格都调 add**
//       （被拒的格喂 0），排除是 `denoiseChanStatsAdd` 内部的判断：测试侧先 `continue` 就等于替产品
//       把逻辑挪走、闸门失去执行者。
//     输出：[0..2] = 钳后的值（线性）、[3..5] = 累加和 sum（YCoCg）、[6..8] = sumSq（同）、
//           [9..10] = 生效 gamma（两格冗余）、[11] = 参与统计的格数 count、
//           [12..14] = 待钳值的 YCoCg（钳之前）、[15] = 1.0（跑到本分支）。
//     🔴 [3..8]/[11] 交的是被测函数的**原始累加态**，不是 μ/σ：探针一旦自己算 mean 与 sqrt，
//        就是抄一份被测物，"一起错"失明；C++ 侧从这些原始量独立算出 μ、σ、两条边。
//     🔴 存在的理由 = 这条钳位发生在**色空间**、混合发生在**线性域**，两步在画面上都只表现为
//        "边缘略不同"，而 `tests/test_restir_gi.cppm` 的源树锚点钉的是接线、不是数。
//        逐通道一/二阶矩、天空排除、γ 缩放、**空统计不钳**、**count=1 时 σ=0** 五件事各有一档
//        独立红点（见 C++ 侧用例 ①..⑩）。后两条是 M2 新算式特有的退化档，旧盒没有对应物。
//   op23（DenoiseReproject，2026-11-14：半分辨率重投影的**对齐口径**）
//     被测 = `rtgi_denoise_shape.slang` 的 `denoiseHalfSampleUv` / `denoiseHalfTexelAt`（**真模块**：
//     `rtgi_denoise_temporal` 重投影那两行吃的就是这两个）。
//     子模式 = `[3]`：0 = 只算样本点 UV（钉「样本住在全像素 `2px` 的中心」）｜1 = 只算 UV → 下标
//       （钉 `floor` 而不是 `round`/截断）｜2 = 组合（与产品那两行同一条式子：样本点 + mv 再量化）｜
//       其余 = 恒 0（编号不复用）。
//     槽位：`[6][7]` = px（子模式 1 = 直接喂的 uv）｜`[8][9]` = halfSize ｜`[12][13]` = mv（UV）。
//     输出：`[0][1]` = 落点下标（子模式 0 恒 0）｜`[2][3]` = UV｜`[15]` = 1.0（跑到本分支）。
//     🔴 存在的理由 = 这格错位**静态读不出来**：mv = 0 时块中心与样本点两种写法的 `floor` 都回到
//        `px` ⟹ 静态 burst / 三枚逐位锚全都不动，而它在运动时的形态是"历史沿 +uv 偏一格"，
//        画面上只表现为边缘发糊，量具读不出归因。取值全取 dyadic ⟹ 逐位判。
//
// ## 输出槽位（每个 case 16 个 float）
//
//   [0..3]   `restirGiPackPoint` = (`hit.point.xyz`, `est.weight`)   ← 规格 position/weightSum
//   [4..7]   `restirGiPackFacing` = (`hit.facing.xyz`, `est.pooled`) ← normal / M
//   [8..11]  `restirGiPackIncidence` = (`est.incidence.xyz`, `est.tenure`) ← radiance / age
//   [12..14] final shading = restirGiShade(r)
//   [15]     op1 = 合并（`PushNormalized`）的 selected 标志（1/0）；其余 op = restirGiIsValid(r)
//
// 🔴 **op22 是例外**（2026-11-14 邻域包围盒这一刀）：它没有 reservoir，输出槽**不按**上面这张
//    表摆，而按下面 op22 那一条自己的表（与 op13/14/17..21 同一种处理）。
//
// op6（Unpack）是唯一例外：它的 [0..11] 是**手工展开**的 unpacked 字段，而不是 pack 回去：
//   [0..2]=`hit.point` [3]=`est.weight` [4..6]=`hit.facing` [7]=`est.pooled`
//   [8..10]=`est.incidence` [11]=`est.tenure`
// 理由：如果 pack 与 unpack 在 `restir_gi.slang` 里被同一个通道交换同时改掉，pack→unpack→pack
// 的往返仍然会通过；只有让 C++ 侧按**语义字段**读回，才能让「位置读到法向」这种交换变红。

import material_transport;
import restir_gi;
import rtgi_units;     // cosToSolidAnglePdf（op14 要独立拿密度，不能只拿 target）
import rtgi_denoise_shape;  // 去噪形状语义契约（纯函数；本文件是它的 GPU 探针）
import rtgi_signal_grid;  // 信号格 ↔ 渲染格的换算（op23 的**显式档位档**测的就是这四个函数）
import rtgi_di_light;   // DI 灯采样纯函数契约（Stage 1；op20 的**被测真模块**）
import rtgi_di_reservoir;  // DI reservoir 代数（Stage 4a；op21 的**被测真模块**）
import rtgi_atrous_kernel;  // à-trous / 上采样**共用**的边缘停止核（op29 的**被测真模块**）

// A3c：测试用 OpaquePbr 材质的统一派生（与产品同一份公式：diffuseBase = albedo*(1-m)、
// specBase = lerp(0.04, albedo, m)）；roughness 保留旧构造点下限 0.03 以覆盖 RestirGiMaterial 钳制。
RestirGiMaterial testMakeMaterial(float3 albedo, float metallic, float roughness)
{
    SurfaceMaterial sm;
    sm.diffuseBase = albedo * (1.0 - saturate(metallic));
    sm.specBase = lerp(float3(0.04, 0.04, 0.04), albedo, saturate(metallic));
    sm.roughness = max(roughness, kRestirGiMinRoughness);
    sm.transmission = 0.0;
    sm.surfaceModel = 0u;
    sm.behaviorFlags = 0u;
    return restirGiMakeMaterial(sm);
}

[[vk::binding(0, 0)]] RWTexture2D<float> g_in;
[[vk::binding(1, 0)]] RWTexture2D<float> g_out;

static const uint kFloatsPerCase = 32u;
static const uint kOutFloats = 16u;

// 输入槽位（唯一声明点；C++ 侧按同一张表填充）
static const uint kOp = 0u;
static const uint kRandom = 1u;
static const uint kTargetPdf = 2u;
static const uint kSelectedTargetPdf = 3u;
static const uint kNumerator = 4u;
static const uint kDenominator = 5u;
static const uint kAPosition = 6u;
static const uint kANormal = 9u;
static const uint kARadiance = 12u;
static const uint kAPdf = 15u;
static const uint kAWeightSum = 16u;
static const uint kAM = 17u;
static const uint kAAge = 18u;
static const uint kBPosition = 19u;
static const uint kBNormal = 22u;
static const uint kBRadiance = 25u;
static const uint kBPdf = 28u;
static const uint kBWeightSum = 29u;  // op16 复用为 depthThreshold

// 去噪形状用例的 op（与 C++ 侧同名常量同步；输入槽位复用上面的 A/B 字段）
static const uint kOpDenoiseNormal = 8u;
static const uint kOpDenoiseRadiance = 9u;
static const uint kOpDenoiseMotion = 10u;
static const uint kOpDenoiseConfidence = 11u;
static const uint kOpDenoiseDemod = 12u;

// 测度口径用例的 op（与 C++ 侧同名常量同步；槽位复用见文件头那张表）
static const uint kOpJacobian = 13u;
// op14 = **标准 BRDF target**（2026-11-11 从 `lum(L)·cos/π` 换成 `lum(L ⊙ brdfTimesNoL)`）。
static const uint kOpTargetPdf = 14u;
// op15 = **保留空槽**（原"沸腾过滤判据"）。2026-11-13 沸腾过滤整条删除（公开论文没有这条
// 机制；规格 §9 第 30 行）⟹ 被测的真函数已不在 `restir_gi.slang` 里。
// 🔴 **编号不复用**（与 op21 的 8 号槽同一条纪律）：旧日志/旧案号指到 15 时不该打到别的 op 上。
// 该分支现在恒写 0 并置 [15]=1（"跑到本分支"），C++ 侧已没有 case 喂它。
static const uint kOpBoiling = 15u;
// 表面匹配判据（`restirGiSameReceiverSurface` + `restirGiWithinRelativeTolerance`）的 op。
// 槽位：A.normal = 当前法向、B.normal = 另一法向、A.pdf = 当前视深、B.pdf = 另一视深、
//       A.weightSum = normalThreshold、B.weightSum = depthThreshold。
static const uint kOpValidNeighbor = 16u;
// BRDF 单方向闭式的 op（🔴 2026-11-11 新增：`restirGiBrdfTimesNoL` 的**唯一**设备端判据）。
// 槽位：A.normal = N、B.normal = V、B.position = L、A.radiance = albedo、
//       A.pdf = metallic、A.weightSum = roughness。
static const uint kOpBrdfTimesNoL = 17u;
// 材质相似（规格 §2.8 的三条判据）的 op。槽位：
// A.radiance = albedo、A.pdf = metallic、A.weightSum = roughness（B 同）。
static const uint kOpMaterialSimilar = 18u;
// surface2 的 12+12 bit 打包/解包往返（见文件头 op19 那条）。槽位：
// A.radiance = albedo、A.pdf = metallic、A.weightSum = roughness、A.M = valid。
static const uint kOpSurfaceMaterial = 19u;
// DI 灯采样纯函数（`rtgi_di_light.slang`；Stage 1）。槽位见文件头 op20。
static const uint kOpDiLight = 20u;
// DI reservoir 代数（`rtgi_di_reservoir.slang`；Stage 4a）。槽位见文件头 op21。
static const uint kOpDiReservoir = 21u;
// 邻域一/二阶矩 + μ±γσ 裁剪（`rtgi_denoise_shape.slang` 的 `denoiseChanStats*` + YCoCg 对；M2 2026-11-15）。
// 槽位见文件头 op22 那一条。**被测的是产品真函数**：`rtgi_denoise_temporal` 那条 3×3 循环里跑的就是
// 这三个函数，本 op 用同一份 ⟹ 探针红的地方就是产品错的地方。
// ⚠ 编号 22 沿用 B 刀那一条（协议号不复用），但**语义已换**：`denoiseYccBox*` 整族已被 M2 删除。
static const uint kOpDenoiseChanStats = 22u;
// 半分辨率重投影的对齐口径（`denoiseHalfSampleUv` / `denoiseHalfTexelAt`；2026-11-14 半像素那一刀）。
// 槽位见文件头 op23 那一条；被测的同样是产品真函数（temporal 的重投影那两行）。
static const uint kOpDenoiseReproject = 23u;
static const uint kReprSubSampleUv = 0u;    // 只算样本点 UV
static const uint kReprSubTexelAt = 1u;     // 只算 UV → 下标（取整口径）
static const uint kReprSubProduct = 2u;     // 组合 = 产品那两行的形状
static const uint kReprSubTiered = 3u;      // 显式倍数档（2026-11-16：D=1/2/4 三档各自算得对不对）
static const uint kReprSubWrapper = 4u;     // 产品**无参**包装（倍数取模块常量；档位不变式档）
static const uint kReprSubUnknown = 9u;     // 未知子模式：恒 0（协议哨兵）
// 去噪命中距离归一化（`rtgi_denoise_shape.slang::denoiseNormHitDist`；P1 2026-11-17 真 hitDist）。
// 槽位：A.pdf = 命中距离（**世界米**）、A.weightSum = 接收面**线性视深**（可负，函数内取 abs）、
//       B.pdf = 接收面线性粗糙度。输出 [0] = 归一化值、[15] = 1（跑到本分支）。
// 🔴 **这条 op 补的是一个真空洞**：`denoiseNormHitDist` 在本探针之前**一个判据都没有** —— 它的两个
//   调用点（pack 的 `.w`、resolve 的 external 臂）都在门后进图，`just test` 摸不到设备；而 pack
//   侧此前写的是假常数 0.5，连"调用"都没有。它的值直接是外部参考实现 `IN_*_RADIANCE_HITDIST.w` 的语义，
//   写反/忘 abs/量纲错（欧氏距离当线性视深）全都不响亮。
// 🔴 探针**不重述**式子：只调产品函数，期望值全部由**测试侧手工推的二进制精确值**给出
//   （t/f 取 dyadic 有理数 ⟹ 逐位判，容差 0）。24/25 两个号位是已回退刀的保留槽，**不复用**。
static const uint kOpDenoiseNormHitDist = 26u;
static const uint kHitMeters = kAPdf;        // [15] 命中距离（引擎单位）
static const uint kHitViewZ = kAWeightSum;   // [16] 线性视深（可负）
static const uint kHitRough = kBPdf;         // [28] 线性粗糙度
// P1.5（2026-11-17）：米刻度 s（引擎单位 / 真实米）。**默认喂 1.0** ⟹ s=1 那批期望值与加这枚
// 参数之前**逐字同一条**（这就是"公式没变、只多了一个乘子"的机器形态：`3.0 * 1.0` 在 IEEE 下
// 逐位是 3.0）。s=0.01 那一组与它的大小关系另做性质判据（见 C++ 侧 ⑩⑪）。
static const uint kHitMeterScale = kBWeightSum;  // [29] 米刻度 s
static const float kHitMeterScaleDefault = 1.0;  // 探针默认档 = 外部参考实现标准档（旧行为）
// 历史置信度（`rtgi_denoise_shape.slang::denoiseHistoryConfidence`；P3 2026-11-18 真 mvZ + 慢历史帽）。
// 槽位：A.pdf = `prevZ`（历史那一格的线性视深）、A.weightSum = `prevViewZExpected`（上一帧相机
//       对**本帧这个点**的预测视深 = mvZ 的另一侧）、A.M = `normalDot`（本帧法向 · 历史格法向）。
// 输出 [0] = conf、[15] = 1（跑到本分支）。
// 🔴 与本文件反复同一条纪律：**探针不重述式子**，只调产品函数，期望值全部是测试侧手工推的
//   dyadic 有理数（0.5 / 0.0625 / 1.0 这些）。为什么这条必须有设备判据：`denoiseHistoryConfidence`
//   的两个消费点（pack 写 `guides0.z`、temporal 读它做帽子加成）**都在门后进图**，`just test`
//   只钉得到源树文本；而它的错全在数值边界上（阈值处该 0、完美处该 1、中间带单调），
//   文本锚点对"比较符号写反""少一次 clamp""幂指数错"这类改法完全失明。
static const uint kOpDenoiseHistoryConfidence = 27u;
static const uint kConfPrevZ = kAPdf;           // [15] prevZ
static const uint kConfPrevZExp = kAWeightSum;  // [16] prevViewZExpected
static const uint kConfNormalDot = kAM;         // [17] dot(n, nPrev)
static const uint kReprSubmode = kSelectedTargetPdf;  // [3]
static const uint kReprSlotX = kAPosition;            // [6]  px.x ／ uv.x
static const uint kReprSlotY = kAPosition + 1u;       // [7]  px.y ／ uv.y
static const uint kReprHalfX = kAPosition + 2u;       // [8]  halfSize.x
static const uint kReprHalfY = kANormal;              // [9]  halfSize.y
static const uint kReprDownscale = kANormal + 1u;     // [10] 显式倍数 D（**只有子模式 3 读**）
static const uint kReprMvX = kARadiance;              // [12] mv.x（UV 单位）
static const uint kReprMvY = kARadiance + 1u;         // [13] mv.y
// 2×2 双线性取格 + 支撑折减（`rtgi_denoise_shape.slang` 的 `denoiseBilinearTapsAt` / `denoiseBilinearTaps` /
// `denoiseSupportFoldedAlpha`；2026-11-19 噪点批）。**被测的是产品真函数**：交付臂 temporal 的取格
// 与折减跑的就是这三个函数（`rtgi_denoise_temporal.comp.slang::denoiseTemporalBilinear` 里只调它们）。
// 槽位：[3] = 子模式；[6][7] = s.xy（取格）或 alpha/sumW（折减）；[10] = 显式倍数 D（**只有子
//       模式 0 读**，子模式 1 走无参包装）。
// 输出：取格 = [0][1] = i0.xy、[2..5] = 四格双线性权、[6] = 四格权和、[7] = 生效倍数、[15] = 1；
//       折减 = [0] = alphaEff、[1] = sumW 回显、[15] = 1。
// 🔴 纪律同全文件：**探针不重述式子**，只调产品函数；期望值是测试侧手工推的 dyadic 有理数
//   （s 取 i+0.25 / i+0.5 / i+0.75 ⟹ f 精确、乘积精确）⟹ 逐位判、容差 0。
//   为什么这条必须有设备判据：对齐错位（少减一次 `0.5/D`）在**静止档读不出来**（2026-11-14 那
//   处 0.5 全像素错位的原话），而它是本刀最可能写错的一格（变异 M7 的靶）。
static const uint kOpDenoiseBilinearFold = 28u;
static const uint kFoldSubTapsTiered = 0u;    // 取格 + 显式 D
static const uint kFoldSubTapsProduct = 1u;   // 取格 + 产品无参包装（倍数取模块常量）
static const uint kFoldSubAlpha = 2u;         // 支撑折减 alphaEff = alpha · Σw
static const uint kFoldSubmode = kSelectedTargetPdf;  // [3]
static const uint kFoldAX = kAPosition;               // [6] s.x ／ alpha
static const uint kFoldAY = kAPosition + 1u;          // [7] s.y ／ sumW
static const uint kFoldDownscale = kAPosition + 2u;   // [8] 显式倍数 D（只有子模式 0 读）
// 粗糙度感知法向门（`rtgi_atrous_kernel.slang` 的 `rtgiNormalEdgeSigma` + `rtgiAtrousEdgeWeight`；
// 2026-11-19 噪点批）。**被测的是产品真函数**：三轮 à-trous、湿面后置滤波与上采样三条路共用它。
// 槽位：[3] = 子模式；[6] = base σ（子模式 0）／ dot(nQ,nC)（子模式 1）；[7] = roughness。
// 输出：子模式 0 = [0] σ_eff(base,r)、[1] σ_eff(base,0)、[2] σ_eff(0,r)（= 加项本身）、[15] = 1；
//       子模式 1 = [0] 核权重 w(base=σ_n, r)、[1] 同一格在 **r=0** 下的权重（= 本批之前的旧式，
//                  对照臂）、[2] 探针自己算的 dot（阳性锚点：证明喂进去的法向对确实是那个夹角）、
//                  [15] = 1。
// 🔴 子模式 1 的 [1] 是**用同一个被测函数**在 r=0 上取的（不是探针另写一份 exp）：
//   那条"r=0 逐位回旧式"的退化契约与"r>0 打开了门"的阳性锚点因此共享同一处实现，
//   而两者的差（0.65 处 ≈ 3e-37 vs ≈ 0.17）就是本刀要的效果。
static const uint kOpAtrousEdgeWeight = 29u;
static const uint kEdgeSubSigma = 0u;
static const uint kEdgeSubWeight = 1u;
static const uint kEdgeSubmode = kSelectedTargetPdf;   // [3]
static const uint kEdgeBase = kAPosition;              // [6] base σ ／ dot
static const uint kEdgeRough = kAPosition + 1u;        // [7] roughness
// op22 的子模式（选择子 = [3]）。🔴 编号是协议，删掉的不复用。
static const uint kStatsSubGammaInput = 0u;    // 用输入 [1] 的 gamma 钳
static const uint kStatsSubGammaDefault = 1u;  // 用探针自带档 `kProbeClipGamma`(=2) 钳
//   （原叫 `kStatsSubGammaProduct`：那时它吃的是 shape 里的产品常量。产品的 γ 搬进配置后
//    GPU 侧取不到，本档钉的是「γ=2 这一档算出来是什么」，与"出厂档就是 2"那条 CPU 侧对账配对）
static const uint kStatsSubNoClipRoundtrip = 2u;  // 无裁剪：只测 YCoCg 正反变换这一对（逐位档）
static const uint kStatsSubUnknown = 9u;       // 未知子模式：恒 0（协议哨兵，不许落到任何算式上）
// op22 子模式 1 的档：界 = μ ± γ·σ，取 **2**（`docs/denoiser_mechanism_spec.md` §4.1 的
// "1..3 可调，先 2"）。🔴 这一枚住在**探针**而不住在 `rtgi_denoise_shape.slang`：产品的 γ 已经
// 是配置键 `rtgi.denoise.clip_gamma`（经 push 进 temporal），shape 里再留一份同值的数 = 同一
// 物理量两份真相，而那份没人读。本枚存在的唯一理由 = 让子模式 1 有一个**不随输入漂**的具名档
// （写成字面量的话，改那一行就顺带改了期望值 = 判据自己给自己打分）。
static const float kProbeClipGamma = 2.0;
// op22 的输入槽复用（协议名按 M2 的语义读；待钳值用 A.pos，四格邻居 = 三条 B 侧 vec3 +
// A 的 radiance，每格的**帧数**紧跟它自己；A.nrm 是旧"起盒格"槽，本算式用不到，留空）：
//   [1]=gamma [2]=并入几格 [3]=子模式 [6..8]=待钳值(线性)
//   tap0 = a.rad + a.pdf ｜ tap1 = b.pos + b.pdf ｜ tap2 = b.nrm + b.weightSum ｜ tap3 = b.rad + b.reserved30
static const uint kStatsGammaSlot = kRandom;           // [1]
static const uint kStatsTaps = kTargetPdf;             // [2]
static const uint kStatsSubmode = kSelectedTargetPdf;  // [3]
static const uint kStatsValue = kAPosition;            // [6..8]
// op21 的子模式（选择子 = [3] selectedTargetPdf 槽；Stage 4c-2 起编号重排）。
// 🔴 编号是**协议**：删除的机制留下的号位不复用（下面 5/6/8/9），改名字可以、改号不行。
static const uint kDiResPack = 0u;             // 打包位布局（输出各分量的整数）
static const uint kDiResUnpack = 1u;           // 手工组装 packed 分量 → unpack（语义字段）
static const uint kDiResMergeUpstream = 2u;    // 流进一条已收尾的上游（选中/不选中，含 age 拷贝）
static const uint kDiResClose = 3u;            // 朴素收尾
static const uint kDiResSpatialSame = 4u;      // 同一 finalized reservoir 合并两次（spatial 自证）
// 5/6 号槽位原为 storeVisibility / reuseVisibility，随可见性复用删除（2026-11-13，规格 §9 第 31 行）；
// 编号**不复用**，分支恒写 0（"不适用"）。
static const uint kDiResStoreVisibility = 5u;
static const uint kDiResReuseVisibility = 6u;
static const uint kDiResCloseBias = 7u;        // bias-corrected 收尾
// 8 号槽位原为 permutation sampling，随"换回论文口径的单像素重投影"删除（规格 §9 偏离表）；
// 编号**不复用**，免得旧日志/旧案号指到别的子模式。
// 9 号槽位原为 DI 沸腾判据，随同一刀删除（2026-11-13）；编号**不复用**，分支恒写 0。
static const uint kDiResBoiling = 9u;
static const uint kDiResBiasSame = 10u;        // bias-corrected 同值自证（pi=t, piSum=t·M）
static const uint kDiResShrink = 11u;          // pairwise 的候选数因子
static const uint kDiResShare = 12u;           // pairwise 的平衡份额
static const uint kDiResMergeRaw = 13u;        // 流进一条原始候选（规格 §4.1；选中/不选中）
static const uint kDiResPairwiseSeq = 14u;     // 中心样本 + 0/1 个邻居的 pairwise 序列
static const uint kDiResTemporalSeq = 15u;      // temporal 的合并序列（含"只有候选数"那一档，§4.1/§4.2）
// op21 的 B 侧槽位补充（encode 把 B.reserved30 写在 [30]）。
static const uint kBReserved30 = 30u;

// 材质相似的三枚阈值 = 规格 §2.8 的三条判据（同值）。
// 本 op 把三个子判据分别交回，阈值因此也在测试侧各写一份；产品侧具名常量在 `restir_gi.slang`，
// 两者若漂开，[0]（产品判据）与 [1..3] 的合取会不一致。
static const float kTestMaterialRoughnessThreshold = 0.5;
static const float kTestMaterialReflectivityThreshold = 0.25;
static const float kTestMaterialAlbedoThreshold = 0.25;

// op14 复用「保留」两格装 albedo 的 y/z（x 在 B.pdf，见文件头那张表）。
static const uint kAlbedoY = 29u;
static const uint kAlbedoZ = 30u;

float inAt(uint caseIdx, uint slot)
{
    return g_in[uint2(caseIdx * kFloatsPerCase + slot, 0u)];
}

float3 inVec3(uint caseIdx, uint slot)
{
    return float3(inAt(caseIdx, slot), inAt(caseIdx, slot + 1u), inAt(caseIdx, slot + 2u));
}

void outAt(uint caseIdx, uint slot, float value)
{
    g_out[uint2(caseIdx * kOutFloats + slot, 0u)] = value;
}

/// A 侧的 reservoir：经引擎**真**累加器建出来 —— `Push` 的 target 取 1、random 取 0
/// ⟹ `est.weight` 恰等于这条候选自己的 `1/pdf`、`est.pooled` = 1、身份栏 = 这条候选，
/// 也就是规格 §3.1 Make 步的产物。测试侧**不**自己写 `1/pdf`：那样 op0 就是在测测试自己。
RestirGiReservoir makeA(uint caseIdx)
{
    RestirGiStream stream = {};
    stream.Push(inVec3(caseIdx, kAPosition), inVec3(caseIdx, kANormal),
        inVec3(caseIdx, kARadiance), inAt(caseIdx, kAPdf), 1.0, 0.0);
    return stream.acc;
}

/// B 侧同上（op1 用它当"被合并进来的上游 reservoir"）。
RestirGiReservoir makeB(uint caseIdx)
{
    RestirGiStream stream = {};
    stream.Push(inVec3(caseIdx, kBPosition), inVec3(caseIdx, kBNormal),
        inVec3(caseIdx, kBRadiance), inAt(caseIdx, kBPdf), 1.0, 0.0);
    return stream.acc;
}

/// 把 A 的 weight/pooled/tenure（规格的 `weightSum` / `M` / `age`）覆盖成输入值
/// （Close/Pack 用例要"不经过 Push 的累加状态"）。
void overrideWeightFields(inout RestirGiReservoir r, uint caseIdx)
{
    r.est.weight = inAt(caseIdx, kAWeightSum);
    r.est.pooled = uint(round(inAt(caseIdx, kAM)));
    r.est.tenure = uint(round(inAt(caseIdx, kAAge)));
}

/// 统一输出：pack 三行 + shade + flag。
void writePacked(uint caseIdx, const RestirGiReservoir r, float flag)
{
    const float4 p0 = restirGiPackPoint(r);
    const float4 p1 = restirGiPackFacing(r);
    const float4 p2 = restirGiPackIncidence(r);
    outAt(caseIdx, 0u, p0.x);
    outAt(caseIdx, 1u, p0.y);
    outAt(caseIdx, 2u, p0.z);
    outAt(caseIdx, 3u, p0.w);
    outAt(caseIdx, 4u, p1.x);
    outAt(caseIdx, 5u, p1.y);
    outAt(caseIdx, 6u, p1.z);
    outAt(caseIdx, 7u, p1.w);
    outAt(caseIdx, 8u, p2.x);
    outAt(caseIdx, 9u, p2.y);
    outAt(caseIdx, 10u, p2.z);
    outAt(caseIdx, 11u, p2.w);
    const float3 shade = restirGiShade(r);
    outAt(caseIdx, 12u, shade.x);
    outAt(caseIdx, 13u, shade.y);
    outAt(caseIdx, 14u, shade.z);
    outAt(caseIdx, 15u, flag);
}

[shader("compute")]
[numthreads(1, 1, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
    const uint caseIdx = tid.x;
    const uint op = uint(round(inAt(caseIdx, kOp)));

    // 每个 case 的默认返回值（op 分支一定会覆盖它；这里只是让编译器看到初始化）。
    // 🔴 `= {}` 就是引擎定义的"空状态"（`est.pooled == 0` ⟹ `restirGiIsValid` 为假），
    //   op7 钉的正是这件事；哪天零初始化不成立了，op7 会红而不是静默给出随机值。
    RestirGiReservoir r = {};
    float flag = 0.0;

    switch (op)
    {
    case 0u:  // Make（规格 §3.1 的第一步）：pdf>0 / pdf<=0 两条路径都由同一个 `Push` 覆盖
        r = makeA(caseIdx);
        flag = restirGiIsValid(r) ? 1.0 : 0.0;
        break;

    case 1u:  // 合并（`PushNormalized`）：选中/不选中两条路径
        {
            // A 先作为初始候选进累加器（= 上一条），再把 B 当"上游 reservoir"合进来 ——
            // 与生产链第 2/3 段走的是同一个成员函数，测试侧不另写合并式。
            RestirGiStream stream = {};
            stream.acc = makeA(caseIdx);
            const RestirGiReservoir incoming = makeB(caseIdx);
            const bool selected = stream.PushNormalized(incoming,
                inAt(caseIdx, kTargetPdf), inAt(caseIdx, kRandom));
            r = stream.acc;
            flag = selected ? 1.0 : 0.0;
        }
        break;

    case 2u:  // Close 的 basic 档（分母 = selectedTargetPdf · pooled）
        {
            RestirGiStream stream = {};
            stream.acc = makeA(caseIdx);
            overrideWeightFields(stream.acc, caseIdx);
            stream.Close(1.0, inAt(caseIdx, kSelectedTargetPdf) * float(stream.acc.est.pooled));
            r = stream.acc;
        }
        flag = restirGiIsValid(r) ? 1.0 : 0.0;
        break;

    case 3u:  // Close 的 basic bias correction 档（分子 / 分母都由输入给）
        {
            RestirGiStream stream = {};
            stream.acc = makeA(caseIdx);
            overrideWeightFields(stream.acc, caseIdx);
            stream.Close(inAt(caseIdx, kNumerator), inAt(caseIdx, kDenominator));
            r = stream.acc;
        }
        flag = restirGiIsValid(r) ? 1.0 : 0.0;
        break;

    case 4u:  // Shade：incidence · weight
        r = makeA(caseIdx);
        overrideWeightFields(r, caseIdx);
        flag = restirGiIsValid(r) ? 1.0 : 0.0;
        break;

    case 5u:  // Pack：C++ 侧按语义字段核对通道映射
        r = makeA(caseIdx);
        overrideWeightFields(r, caseIdx);
        flag = restirGiIsValid(r) ? 1.0 : 0.0;
        break;

    case 6u:  // Unpack：手工展开，见文件头“输出槽位”那条
        {
            const float4 i0 = float4(inVec3(caseIdx, kAPosition), inAt(caseIdx, kAWeightSum));
            const float4 i1 = float4(inVec3(caseIdx, kANormal), inAt(caseIdx, kAM));
            const float4 i2 = float4(inVec3(caseIdx, kARadiance), inAt(caseIdx, kAAge));
            const RestirGiReservoir u = restirGiUnpack(i0, i1, i2);
            outAt(caseIdx, 0u, u.hit.point.x);
            outAt(caseIdx, 1u, u.hit.point.y);
            outAt(caseIdx, 2u, u.hit.point.z);
            outAt(caseIdx, 3u, u.est.weight);
            outAt(caseIdx, 4u, u.hit.facing.x);
            outAt(caseIdx, 5u, u.hit.facing.y);
            outAt(caseIdx, 6u, u.hit.facing.z);
            outAt(caseIdx, 7u, float(u.est.pooled));
            outAt(caseIdx, 8u, u.est.incidence.x);
            outAt(caseIdx, 9u, u.est.incidence.y);
            outAt(caseIdx, 10u, u.est.incidence.z);
            outAt(caseIdx, 11u, float(u.est.tenure));
            const float3 shade = restirGiShade(u);
            outAt(caseIdx, 12u, shade.x);
            outAt(caseIdx, 13u, shade.y);
            outAt(caseIdx, 14u, shade.z);
            outAt(caseIdx, 15u, restirGiIsValid(u) ? 1.0 : 0.0);
        }
        return;

    case 7u:  // 空状态：pooled=0 + 全零（零初始化本身就是被测对象）
        r = {};
        flag = restirGiIsValid(r) ? 1.0 : 0.0;
        break;

    case kOpDenoiseNormal:  // 8：normal+roughness 打包往返
        {
            const DenoiseNormalRoughness u = denoiseUnpackNormalRoughness(
                denoisePackNormalRoughness(inVec3(caseIdx, kAPosition), inAt(caseIdx, kAPdf)));
            r.hit.point = u.normal;
            r.est.weight = u.roughness;
            flag = 0.0;
        }
        break;

    case kOpDenoiseRadiance:  // 9：radiance+hitDist 打包往返
        {
            const DenoiseRadianceHitDist u = denoiseUnpackRadianceHitDist(
                denoisePackRadianceHitDist(inVec3(caseIdx, kARadiance), inAt(caseIdx, kAPdf)));
            r.hit.point = u.radiance;
            r.est.weight = u.hitDist;
            flag = 0.0;
        }
        break;

    case kOpDenoiseMotion:  // 10：像素位移 → UV + viewZ 差
        {
            const float2 mvPixels = float2(inAt(caseIdx, kAPosition), inAt(caseIdx, kAPosition + 1u));
            const float2 extent = float2(inAt(caseIdx, kAM), inAt(caseIdx, kAAge));
            const float2 mvUV = denoiseMotionVectorUV(mvPixels, extent);
            const float mvZ = denoiseMotionVectorZ(inAt(caseIdx, kAPdf), inAt(caseIdx, kAWeightSum));
            const float4 mv = denoisePackMotion(mvUV, mvZ, 1.0);
            r.hit.point = mv.xyz;
            r.est.weight = mv.w;
            flag = 0.0;
        }
        break;

    case kOpDenoiseConfidence:  // 11：confidence 钳制
        r.hit.point = float3(denoisePackConfidence(inAt(caseIdx, kAPdf)), 0.0, 0.0);
        flag = 0.0;
        break;

    case kOpDenoiseDemod:  // 12：toOutgoing → toIncident 往返
        {
            const float3 incidentL = inVec3(caseIdx, kARadiance);
            const float3 diffFactor = inVec3(caseIdx, kANormal);
            const float3 outgoing = denoiseToOutgoing(incidentL, diffFactor);
            r.hit.point = denoiseToIncident(outgoing, diffFactor);
            r.hit.facing = outgoing;
            flag = 0.0;
        }
        break;

    case kOpJacobian:  // 13：Jacobian 两因子 + 两条带的处置（**成对**判，退化必须被丢）
        {
            // A.position = 当前接收面，A.normal = 样本位置，A.radiance = 样本法向，
            // B.position = 旧接收面。语义 ↔ `restirGiJacobian(cur, prev, samplePos, sampleNrm)`。
            RestirGiJacobian j = restirGiJacobian(inVec3(caseIdx, kAPosition),
                inVec3(caseIdx, kBPosition), inVec3(caseIdx, kANormal),
                inVec3(caseIdx, kARadiance));
            // 🔴 三条**原始**读数必须在判点**之前**取走：判点会就地钳制那两条轴，取晚了就只剩
            //    钳后的数，"钳了没有""钳在哪条轴"这两件事一起失明。
            const float rawDist = j.dist;
            const float rawCos = j.cos;
            const float rawValue = j.value;
            const bool kept = restirGiKeepJacobian(j);
            // 输出**不**走 reservoir 语义（这里没有 reservoir），按文件头那条槽位表放：
            // [0..2] = 原始两因子与合成、[3] = kept、[4..6] = 判定后的合成与两因子（丢弃时全
            // 写 0 = "没有任何可用量"）、[7] = 1.0 = "本 op 跑过了"。
            outAt(caseIdx, 0u, rawDist);
            outAt(caseIdx, 1u, rawCos);
            outAt(caseIdx, 2u, rawValue);
            outAt(caseIdx, 3u, kept ? 1.0 : 0.0);
            outAt(caseIdx, 4u, kept ? j.value : 0.0);
            outAt(caseIdx, 5u, kept ? j.dist : 0.0);
            outAt(caseIdx, 6u, kept ? j.cos : 0.0);
            outAt(caseIdx, 7u, 1.0);
            for (uint s = 8u; s < 15u; ++s)
                outAt(caseIdx, s, 0.0);   // 未用槽显式写 0（哨兵判据要求"每个槽都被写过"）
            outAt(caseIdx, 15u, 1.0);
        }
        return;

    case kOpTargetPdf:  // 14：target = lum(L ⊙ brdfTimesNoL)（**标准 BRDF 口径**）
        {
            const float3 samplePos = inVec3(caseIdx, kAPosition);
            const float3 storedNrm = inVec3(caseIdx, kANormal);
            const float3 rad = inVec3(caseIdx, kARadiance);
            const float3 recvPos = inVec3(caseIdx, kBPosition);
            const float3 recvNrm = inVec3(caseIdx, kBNormal);
            const float3 recvViewDir = inVec3(caseIdx, kBRadiance);
            const bool sky = inAt(caseIdx, kAPdf) > 0.5;
            // 材质（槽位见文件头那张表）：metallic / roughness 复用 A 的两个标量槽，
            // albedo 拆成 B.pdf + 保留两格。
            const RestirGiMaterial mat = testMakeMaterial(
                float3(inAt(caseIdx, kBPdf), inAt(caseIdx, kAlbedoY), inAt(caseIdx, kAlbedoZ)),
                inAt(caseIdx, kAWeightSum), inAt(caseIdx, kAM));
            const float t = restirGiTargetPdf(samplePos, rad, storedNrm, sky,
                recvPos, recvNrm, recvViewDir, mat);
            // 🔴 四条一起交回（口径见文件头 op14 那条）：target、余弦、BRDF 的亮度、真密度。
            // 少了 [2]，"target 里把 BRDF 写成 1"与"target 写成 lum(L)·BRDF"分不开；
            // 少了 [3]，`cosToSolidAnglePdf` 退化成恒等就没人管（它仍承重于 weightSum=1/p）。
            const float cosTheta = restirGiSamplePdf(samplePos, storedNrm, sky, recvPos, recvNrm);
            const float3 L = restirGiSampleDir(samplePos, storedNrm, sky, recvPos);
            const float3 brdf = restirGiBrdfTimesNoL(recvNrm, recvViewDir, L, mat);
            outAt(caseIdx, 0u, t);
            outAt(caseIdx, 1u, cosTheta);
            outAt(caseIdx, 2u, restirGiLuminance(brdf));
            outAt(caseIdx, 3u, cosToSolidAnglePdf(cosTheta));
            outAt(caseIdx, 4u, 1.0);
            for (uint s = 5u; s < 15u; ++s)
                outAt(caseIdx, s, 0.0);
            outAt(caseIdx, 15u, 1.0);
        }
        return;

    case kOpBrdfTimesNoL:  // 17：BRDF 单方向闭式（把 b 从 target 里**单独摘出来**钉）
        {
            const float3 N = normalize(inVec3(caseIdx, kANormal));
            const float3 V = normalize(inVec3(caseIdx, kBNormal));
            const float3 L = normalize(inVec3(caseIdx, kBPosition));
            const RestirGiMaterial mat = testMakeMaterial(
                inVec3(caseIdx, kARadiance), inAt(caseIdx, kAPdf), inAt(caseIdx, kAWeightSum));
            const float3 b = restirGiBrdfTimesNoL(N, V, L, mat);
            outAt(caseIdx, 0u, b.x);
            outAt(caseIdx, 1u, b.y);
            outAt(caseIdx, 2u, b.z);
            // [3] = NdotL 本体：钉"NdotL <= 0 必须整条归零"（反向用例拿背面 L 打这里）。
            outAt(caseIdx, 3u, dot(N, L));
            outAt(caseIdx, 4u, 1.0);   // 跑到本分支的哨兵
            for (uint s = 5u; s < 15u; ++s)
                outAt(caseIdx, s, 0.0);
            outAt(caseIdx, 15u, 1.0);
        }
        return;

    case kOpMaterialSimilar:  // 18：材质相似（**真函数**，规格 §2.8 的判据）
        {
            // 槽位见文件头 op18 那条：两侧材质都走产品同一条构造点（钳 roughness 下限）。
            const RestirGiMaterial a = testMakeMaterial(inVec3(caseIdx, kARadiance),
                inAt(caseIdx, kAPdf), inAt(caseIdx, kAWeightSum));
            const RestirGiMaterial b = testMakeMaterial(inVec3(caseIdx, kBRadiance),
                inAt(caseIdx, kBPdf), inAt(caseIdx, kBWeightSum));
            // 产品侧先把两侧材质各折成一枚表面键（[4..7] 交回键的两个亮度坐标，
            // 于是"键算错了"与"比较写反了"分得开），再比键。
            const MaterialCompatibility ka = restirGiMaterialCompatibilityOf(a);
            const MaterialCompatibility kb = restirGiMaterialCompatibilityOf(b);
            // 三个子判据分别交回：用的阈值是上面测试侧的 `kTestMaterial*Threshold`。
            const bool roughOk = restirGiWithinRelativeTolerance(
                a.roughness, b.roughness, kTestMaterialRoughnessThreshold);
            const bool reflOk = abs(ka.reflectivity - kb.reflectivity)
                <= kTestMaterialReflectivityThreshold;
            const bool albedoOk = abs(ka.diffuseLuma - kb.diffuseLuma)
                <= kTestMaterialAlbedoThreshold;
            outAt(caseIdx, 0u, restirGiSameMaterial(ka, kb) ? 1.0 : 0.0);
            outAt(caseIdx, 1u, roughOk ? 1.0 : 0.0);
            outAt(caseIdx, 2u, reflOk ? 1.0 : 0.0);
            outAt(caseIdx, 3u, albedoOk ? 1.0 : 0.0);
            outAt(caseIdx, 4u, ka.reflectivity);
            outAt(caseIdx, 5u, kb.reflectivity);
            outAt(caseIdx, 6u, ka.diffuseLuma);
            outAt(caseIdx, 7u, kb.diffuseLuma);
            outAt(caseIdx, 8u, 1.0);   // 跑到本分支的哨兵
            for (uint s = 9u; s < 15u; ++s)
                outAt(caseIdx, s, 0.0);
            outAt(caseIdx, 15u, 1.0);
        }
        return;

    case kOpSurfaceMaterial:  // 19：surface2 的 12+12 bit 打包 → unpack 往返（**真函数**）
        {
            // A = albedo / metallic / roughness / valid（valid 复用 A.M）。先构造真实表面，
            // 再走三张图的打包函数 —— 这样 pack0/pack1 的 valid 语义也一起被钉住。
            RestirGiSurface s = restirGiEmptySurface();
            s.pos = float3(1.0, 2.0, 3.0);
            s.nrm = float3(0.0, 1.0, 0.0);
            s.viewDepth = 10.0;
            s.material = testMakeMaterial(inVec3(caseIdx, kARadiance),
                inAt(caseIdx, kAPdf), inAt(caseIdx, kAWeightSum));
            s.valid = inAt(caseIdx, kAM) > 0.5;
            const RestirGiSurface u = restirGiUnpackSurface(
                restirGiPackSurface0(s), restirGiPackSurface1(s),
                restirGiPackSurface2(s), restirGiPackSurface3(s));
            outAt(caseIdx, 0u, u.material.diffuseBase.x);
            outAt(caseIdx, 1u, u.material.diffuseBase.y);
            outAt(caseIdx, 2u, u.material.diffuseBase.z);
            outAt(caseIdx, 3u, u.material.specBase.x);
            outAt(caseIdx, 4u, u.material.specBase.y);
            outAt(caseIdx, 5u, u.material.specBase.z);
            outAt(caseIdx, 6u, u.material.roughness);
            outAt(caseIdx, 7u, u.material.transmission);
            outAt(caseIdx, 8u, float(u.material.surfaceModel));
            outAt(caseIdx, 9u, float(u.material.behaviorFlags));
            outAt(caseIdx, 10u, u.valid ? 1.0 : 0.0);
            outAt(caseIdx, 11u, 1.0);   // 跑到本分支的哨兵
            for (uint s2 = 12u; s2 < 15u; ++s2)
                outAt(caseIdx, s2, 0.0);
            outAt(caseIdx, 15u, 1.0);
        }
        return;

    case kOpDiLight:  // 20：DI 灯采样纯函数（点光/方向光 + target PDF，**真函数**）
        {
            DiLight light;
            light.position = inVec3(caseIdx, kAPosition);
            light.direction = inVec3(caseIdx, kANormal);
            light.radiance = inVec3(caseIdx, kARadiance);
            light.range = inAt(caseIdx, kAPdf);
            light.radius = 0.0;      // 普通点光（线性衰减档；fixture 物理衰减另测）
            light.type = uint(round(inAt(caseIdx, kAWeightSum)));
            light.isFixture = false;
            const float3 P = inVec3(caseIdx, kBPosition);
            const float3 N = normalize(inVec3(caseIdx, kBNormal));
            const float3 V = normalize(inVec3(caseIdx, kBRadiance));
            const RestirGiMaterial material = testMakeMaterial(
                float3(inAt(caseIdx, kBPdf), inAt(caseIdx, kAlbedoY), inAt(caseIdx, kAlbedoZ)),
                inAt(caseIdx, kAM), inAt(caseIdx, kAAge));
            const DiLightSample sample = light.type == kDiLightTypeDirectional
                ? diSampleDirectionalLight(light, P)
                : diSamplePointLight(light, P);
            const float target = diLightTargetPdf(sample, P, N, V, material);
            outAt(caseIdx, 0u, sample.position.x);
            outAt(caseIdx, 1u, sample.position.y);
            outAt(caseIdx, 2u, sample.position.z);
            outAt(caseIdx, 3u, sample.normal.x);
            outAt(caseIdx, 4u, sample.normal.y);
            outAt(caseIdx, 5u, sample.normal.z);
            outAt(caseIdx, 6u, sample.radiance.x);
            outAt(caseIdx, 7u, sample.radiance.y);
            outAt(caseIdx, 8u, sample.radiance.z);
            outAt(caseIdx, 9u, sample.solidAnglePdf);
            outAt(caseIdx, 10u, target);
            outAt(caseIdx, 11u, 1.0);   // 跑到本分支的哨兵
            for (uint s2 = 12u; s2 < 15u; ++s2)
                outAt(caseIdx, s2, 0.0);
            outAt(caseIdx, 15u, 1.0);
        }
        return;

    case kOpValidNeighbor:  // 16：表面匹配（**真函数** = `restirGiSameReceiverSurface`，规格 §3.2）
        {
            const float3 ourNrm = normalize(inVec3(caseIdx, kANormal));
            const float3 theirNrm = normalize(inVec3(caseIdx, kBNormal));
            const float ourDepth = inAt(caseIdx, kAPdf);
            const float theirDepth = inAt(caseIdx, kBPdf);
            const float normalThreshold = inAt(caseIdx, kAWeightSum);
            const float depthThreshold = inAt(caseIdx, kBWeightSum);
            const float dotN = dot(ourNrm, theirNrm);
            const bool relative = restirGiWithinRelativeTolerance(
                ourDepth, theirDepth, depthThreshold);
            outAt(caseIdx, 0u, restirGiSameReceiverSurface(ourNrm, theirNrm, ourDepth, theirDepth,
                normalThreshold, depthThreshold) ? 1.0 : 0.0);
            outAt(caseIdx, 1u, relative ? 1.0 : 0.0);
            outAt(caseIdx, 2u, dotN);
            outAt(caseIdx, 3u, 1.0);
            for (uint s = 4u; s < 15u; ++s)
                outAt(caseIdx, s, 0.0);
            outAt(caseIdx, 15u, 1.0);
        }
        return;

    case kOpBoiling:  // 15：**保留空槽**（原沸腾过滤判据，2026-11-13 删除；编号不复用）
        {
            // 被测的真函数（`restirGiBoilingWeight` / `restirGiShouldBoil`）已不在
            // `restir_gi.slang` 里 ⟹ 本分支**不适用**，全部槽写 0，只有 [15] 置 1
            // （"跑到本分支"，槽位自检要求每个输入槽都被写过、每个未用输出槽显式 0）。
            // 🔴 别把它删掉换成复用编号：旧日志/旧案号指到 15 时不该打到别的 op 上。
            for (uint s = 0u; s < 15u; ++s)
                outAt(caseIdx, s, 0.0);
            outAt(caseIdx, 15u, 1.0);
        }
        return;

    case kOpDiReservoir:  // 21：DI reservoir（规格 §2.4 的通道形状 + §4.1–§4.3 的累加代数）
        {
            // 槽位（协议见文件头 op21 那条）：
            //   子模式 = [3]（selectedTargetPdf 槽）；random = [1]；target / targetNew = [2]。
            //   `MergeRaw` 另吃 sourcePdf = [4]、candidates = [5]；`diBalanceShare` 另吃
            //   ownCandidates = [4]、otherCandidates = A.pdf；pairwise 序列吃
            //   nn=[2] nc=[4] cn=[5] cc=A.pos.x counted=A.pos.y。
            //   基准（A 侧）= **中心** reservoir：lightIndex = A.pdf、u/v = A.pos.xy、
            //     weightSum = A.weightSum、M = A.M、targetPdf = A.nrm.x、age = A.age。
            //   邻居（B 侧）：lightIndex = B.pdf、u/v = B.pos.xy、M = B.pos.z、
            //     weightSum = B.weightSum、targetPdf = B.nrm.x、age = B.reserved30。
            // 🔴 A/B 两侧都**没有** pairwise 的过权记账那一栏：它是累加器的状态，不是 reservoir
            //   的字段（判据 = 它进不进那两张 UINT 图）。原来钉"合并时不许拷它"的那条因此变成
            //   结构性的，这里改钉另一面：四个流入动作都**不读不写**与本档无关的记账。
            const uint sub = uint(round(inAt(caseIdx, kSelectedTargetPdf)));

            DiReservoir base;
            base.lightIndex = uint(round(inAt(caseIdx, kAPdf)));
            base.sampleUV = inVec3(caseIdx, kAPosition).xy;
            base.weightSum = inAt(caseIdx, kAWeightSum);
            base.M = inAt(caseIdx, kAM);
            base.targetPdf = inAt(caseIdx, kANormal);
            base.age = uint(round(inAt(caseIdx, kAAge)));

            DiReservoir incoming;
            incoming.lightIndex = uint(round(inAt(caseIdx, kBPdf)));
            incoming.sampleUV = inVec3(caseIdx, kBPosition).xy;
            incoming.weightSum = inAt(caseIdx, kBWeightSum);
            incoming.M = inVec3(caseIdx, kBPosition).z;
            incoming.targetPdf = inAt(caseIdx, kBNormal);
            incoming.age = uint(round(inAt(caseIdx, kBReserved30)));

            if (sub == kDiResPack)
            {
                // 通道布局：第一张 = 样本身份与权重，第二张 = (M, age, 0, 0)（见文件头那张表）。
                const DiReservoirBits bits = diReservoirEncode(base);
                const uint4 s0 = bits.sample;
                const uint4 s1 = bits.evidence;
                outAt(caseIdx, 0u, float(s0.z));              // lightIndex（纯下标）
                outAt(caseIdx, 1u, float(s0.z >> 31));        // 高位必须恒 0（没有有效位）
                outAt(caseIdx, 2u, float(s0.w & 0xffffu));    // uv 低半
                outAt(caseIdx, 3u, float(s0.w >> 16));        // uv 高半
                outAt(caseIdx, 4u, asfloat(s0.x));            // weightSum（leaf 内部才 asuint）
                outAt(caseIdx, 5u, asfloat(s0.y));            // targetPdf
                outAt(caseIdx, 6u, float(s1.x));              // M（uint32，不压位）
                outAt(caseIdx, 7u, float(s1.y));              // age（uint32，不压位）
                outAt(caseIdx, 8u, float(s1.z));              // 保留槽：必须恒 0
                outAt(caseIdx, 9u, float(s1.w));              // 保留槽：必须恒 0
                outAt(caseIdx, 10u, 0.0);
                outAt(caseIdx, 11u, 0.0);
                outAt(caseIdx, 12u, 0.0);
                outAt(caseIdx, 13u, 1.0);
                // 有效性是**现算**的判据（不是位）：这里给 maxLights 一个够大的测试上界。
                outAt(caseIdx, 14u, diReservoirIsValid(base, 0xffffu) ? 1.0 : 0.0);
            }
            else if (sub == kDiResUnpack)
            {
                // 用**手工组装**的两张字调 decode（不经过 encode）⟹ 通道映射独立可归因。
                // 槽位：A.pos = (uvLow, uvHigh, lightIndex)、A.nrm = (weightSum, targetPdf, 0)、
                //       A.rad = (M, age, 0)。
                const uint uvPacked = uint(round(inVec3(caseIdx, kAPosition).x))
                    | (uint(round(inVec3(caseIdx, kAPosition).y)) << 16);
                const DiReservoir u = diReservoirDecode(
                    uint4(asuint(inVec3(caseIdx, kANormal).x), asuint(inVec3(caseIdx, kANormal).y),
                        uint(round(inVec3(caseIdx, kAPosition).z)), uvPacked),
                    uint4(uint(round(inVec3(caseIdx, kARadiance).x)),
                        uint(round(inVec3(caseIdx, kARadiance).y)), 0u, 0u));
                outAt(caseIdx, 0u, float(u.lightIndex));
                outAt(caseIdx, 1u, u.sampleUV.x);
                outAt(caseIdx, 2u, u.sampleUV.y);
                outAt(caseIdx, 3u, u.weightSum);
                outAt(caseIdx, 4u, u.M);
                outAt(caseIdx, 5u, u.targetPdf);
                outAt(caseIdx, 6u, float(u.age));
                outAt(caseIdx, 7u, 1.0);
                for (uint s1b = 8u; s1b < 15u; ++s1b)
                    outAt(caseIdx, s1b, 0.0);
            }
            else if (sub == kDiResMergeUpstream)
            {
                // 流进一条**已收尾**的上游（规格 §4.2 / §4.3 的合并步）：起点 = A、上游 = B。
                DiReservoirStream stream = {};
                stream.held = base;
                const bool selected = stream.MergeUpstream(incoming, inAt(caseIdx, kRandom),
                    inAt(caseIdx, kTargetPdf));
                outAt(caseIdx, 0u, float(stream.held.lightIndex));
                outAt(caseIdx, 1u, stream.held.weightSum);
                outAt(caseIdx, 2u, stream.held.M);
                outAt(caseIdx, 3u, stream.held.targetPdf);
                outAt(caseIdx, 4u, float(stream.held.age));
                outAt(caseIdx, 5u, selected ? 1.0 : 0.0);
                // 与 pairwise 无关的动作不得碰过权记账（原来这条钉在"不拷 incoming 的字段"上）。
                outAt(caseIdx, 6u, stream.canonicalCredit);
                outAt(caseIdx, 7u, 1.0);
                for (uint s2b = 8u; s2b < 15u; ++s2b)
                    outAt(caseIdx, s2b, 0.0);
            }
            else if (sub == kDiResStoreVisibility)
            {
                // **保留空槽**（原 storeVisibility，2026-11-13 随可见性复用删除；编号不复用）。
                // `diReservoirStoreVisibility` 已不在 `rtgi_di_reservoir.slang` 里 ⟹ 不适用：
                // 全部槽写 0，只有 [15] 置 1（跑到本分支）。
                for (uint s3b = 0u; s3b < 15u; ++s3b)
                    outAt(caseIdx, s3b, 0.0);
            }
            else if (sub == kDiResReuseVisibility)
            {
                // **保留空槽**（原 reuseVisibility，2026-11-13 随可见性复用删除；编号不复用）。
                for (uint s4b = 0u; s4b < 15u; ++s4b)
                    outAt(caseIdx, s4b, 0.0);
            }
            else if (sub == kDiResSpatialSame)
            {
                // 同一条已收尾的 reservoir 连吃两次再收尾：weightSum 回到原值、M 翻倍
                // （spatial 的 Basic 第一步 + 中心自证的算式）。
                DiReservoirStream stream = {};
                stream.MergeUpstream(base, 0.5, base.targetPdf);
                stream.MergeUpstream(base, 0.5, base.targetPdf);
                stream.Close();
                outAt(caseIdx, 0u, stream.held.weightSum);
                outAt(caseIdx, 1u, stream.held.M);
                outAt(caseIdx, 2u, stream.held.targetPdf);
                outAt(caseIdx, 3u, 1.0);
                for (uint s5 = 4u; s5 < 15u; ++s5)
                    outAt(caseIdx, s5, 0.0);
            }
            else if (sub == kDiResCloseBias)
            {
                DiReservoirStream stream = {};
                stream.held = base;
                stream.CloseBiasCorrected(inAt(caseIdx, kRandom), inAt(caseIdx, kTargetPdf));
                outAt(caseIdx, 0u, stream.held.weightSum);
                outAt(caseIdx, 1u, stream.held.M);
                outAt(caseIdx, 2u, stream.held.targetPdf);
                outAt(caseIdx, 3u, 1.0);
                for (uint s6 = 4u; s6 < 15u; ++s6)
                    outAt(caseIdx, s6, 0.0);
            }
            else if (sub == kDiResBoiling)
            {
                // **保留空槽**（原 DI 沸腾判据，2026-11-13 删除；编号不复用）。
                // `diReservoirShouldBoil` 已不在 `rtgi_di_reservoir.slang` 里 ⟹ 不适用：
                // 全部槽写 0，只有 [15] 置 1（跑到本分支）。
                for (uint s9 = 0u; s9 < 15u; ++s9)
                    outAt(caseIdx, s9, 0.0);
                outAt(caseIdx, 15u, 1.0);
            }
            else if (sub == kDiResBiasSame)
            {
                // `pi = targetPdf`、`piSum = targetPdf·M` 时 bias-corrected 收尾与朴素收尾同值。
                DiReservoirStream naive = {};
                DiReservoirStream bc = {};
                naive.held = base;
                bc.held = base;
                naive.Close();
                bc.CloseBiasCorrected(bc.held.targetPdf, bc.held.targetPdf * bc.held.M);
                outAt(caseIdx, 0u, naive.held.weightSum);
                outAt(caseIdx, 1u, bc.held.weightSum);
                outAt(caseIdx, 2u,
                    abs(bc.held.weightSum - naive.held.weightSum)
                        <= 1e-6 * max(1.0, abs(naive.held.weightSum)) ? 1.0 : 0.0);
                outAt(caseIdx, 3u, naive.held.M);
                outAt(caseIdx, 4u, 1.0);
                for (uint s10 = 5u; s10 < 15u; ++s10)
                    outAt(caseIdx, s10, 0.0);
            }
            else if (sub == kDiResShrink)
            {
                // 候选数因子：reference = [1]、other = [2]；输出 (factor, 1)。
                outAt(caseIdx, 0u, diCandidateShrink(inAt(caseIdx, kRandom),
                    inAt(caseIdx, kTargetPdf)));
                outAt(caseIdx, 1u, 1.0);
                for (uint s11 = 2u; s11 < 15u; ++s11)
                    outAt(caseIdx, s11, 0.0);
            }
            else if (sub == kDiResShare)
            {
                // 平衡份额：ownTarget=[1]、otherTarget=[2]、ownCandidates=[4]、
                // otherCandidates=A.pdf；输出 (share, 1)。
                outAt(caseIdx, 0u, diBalanceShare(inAt(caseIdx, kRandom), inAt(caseIdx, kTargetPdf),
                    inAt(caseIdx, kNumerator), inAt(caseIdx, kAPdf)));
                outAt(caseIdx, 1u, 1.0);
                for (uint s12 = 2u; s12 < 15u; ++s12)
                    outAt(caseIdx, s12, 0.0);
            }
            else if (sub == kDiResMergeRaw)
            {
                // 流进一条**原始候选**（规格 §4.1）：起点 = A、候选 = B；
                // random=[1]、target=[2]、sourcePdf=[4]、candidates=[5]。
                DiReservoirStream stream = {};
                stream.held = base;
                const bool selected = stream.MergeRaw(incoming, inAt(caseIdx, kRandom),
                    inAt(caseIdx, kTargetPdf), inAt(caseIdx, kNumerator),
                    inAt(caseIdx, kDenominator));
                outAt(caseIdx, 0u, float(stream.held.lightIndex));
                outAt(caseIdx, 1u, stream.held.weightSum);
                outAt(caseIdx, 2u, stream.held.M);
                outAt(caseIdx, 3u, stream.held.targetPdf);
                outAt(caseIdx, 4u, float(stream.held.age));
                outAt(caseIdx, 5u, selected ? 1.0 : 0.0);
                outAt(caseIdx, 6u, stream.canonicalCredit);   // 同样必须仍是 0
                outAt(caseIdx, 7u, 1.0);
                for (uint s13b = 8u; s13b < 15u; ++s13b)
                    outAt(caseIdx, s13b, 0.0);
            }
            else if (sub == kDiResPairwiseSeq)
            {
                // pairwise 序列（规格 §4.3）：中心 = A、邻居 = B。四格 target 与"合格邻居数"
                // 借槽：nn=[2] nc=[4] cn=[5] cc=A.pos.x counted=A.pos.y。
                // 🔴 `counted == 0` 时**没有邻居被流进来**（与生产同形：计数为 0 就意味着
                //   没有任何邻居通过表面/材质判据），只剩"补流中心 + 收尾"两步。
                const float neighborRandom = inAt(caseIdx, kRandom);
                const uint counted = uint(round(inVec3(caseIdx, kAPosition).y));
                DiPairwiseTargets targets;
                targets.neighborOnNeighbor = inAt(caseIdx, kTargetPdf);
                targets.neighborOnCenter = inAt(caseIdx, kNumerator);
                targets.canonicalOnNeighbor = inAt(caseIdx, kDenominator);
                targets.canonicalOnCenter = inVec3(caseIdx, kAPosition).x;
                DiReservoirStream stream = {};
                if (counted > 0u)
                {
                    stream.MergePairwiseNeighbor(incoming,
                        diPairwiseMergePlan(incoming, base, targets, counted),
                        targets.neighborOnCenter, neighborRandom);
                }
                // 第二步的随机数 = 第一条的确定性派生（本 op 不需要引擎哈希流）。
                stream.ReweightCenter(base, frac(neighborRandom * 0.6180339887 + 0.5), counted);
                stream.ClosePairwise(counted);
                outAt(caseIdx, 0u, float(stream.held.lightIndex));
                outAt(caseIdx, 1u, stream.held.weightSum);
                outAt(caseIdx, 2u, stream.held.M);
                outAt(caseIdx, 3u, stream.held.targetPdf);
                outAt(caseIdx, 4u, float(stream.held.age));
                outAt(caseIdx, 5u, stream.canonicalCredit);
                outAt(caseIdx, 6u, 1.0);
                for (uint s14b = 7u; s14b < 15u; ++s14b)
                    outAt(caseIdx, s14b, 0.0);
            }
            else if (sub == kDiResTemporalSeq)
            {
                // temporal 的合并序列（规格 §4.2 的第 ⑤ 步）：空累加器 → 先吃**本帧**那一条
                // （A = cur）→ 再吃**历史**那一条（B = hist）→ `CloseBiasCorrected`。
                // 槽位：cur 的首条随机数 = A.pos.z（用来验"任意 u ∈ [0,1) 等价"）、
                //   hist 的随机数 = [1]、`tHist`（历史样本在**当前**面的 target）= [2]、
                //   `temporalP`（同一灯在**上一帧**面的 target）= [4]、`prevM`（钳制后的 hist.M）= [5]。
                // 🔴 A 这一侧**允许**是「只有候选数」那一档（`weightSum`/`targetPdf`/age 全 0、`M` > 0）：
                //   initial 的遮挡分支（规格 §4.1，2026-11-14）交的就是这种流，而本档是它**唯一**的
                //   数值落点 —— initial 本体要 TLAS + G-buffer，探针进不去，那边只有源树判据。
                //   这里能钉住的是它 downstream 的全部后果：不选自己、只把 `M` 交进候选池、
                //   历史照常接得上、接不上时输出仍然过不了 `diReservoirIsValid`。
                const float firstRandom = inVec3(caseIdx, kAPosition).z;
                DiReservoirStream stream = {};
                const bool selectedCur = stream.MergeUpstream(base, firstRandom, base.targetPdf);
                const bool selectedHist = stream.MergeUpstream(incoming,
                    inAt(caseIdx, kRandom), inAt(caseIdx, kTargetPdf));
                float pi = stream.held.targetPdf;
                float piSum = stream.held.targetPdf * base.M;
                if (selectedHist)
                    pi = inAt(caseIdx, kNumerator);
                piSum += inAt(caseIdx, kNumerator) * inAt(caseIdx, kDenominator);
                stream.CloseBiasCorrected(pi, piSum);
                outAt(caseIdx, 0u, float(stream.held.lightIndex));
                outAt(caseIdx, 1u, stream.held.weightSum);
                outAt(caseIdx, 2u, stream.held.M);
                outAt(caseIdx, 3u, stream.held.targetPdf);
                outAt(caseIdx, 4u, float(stream.held.age));
                outAt(caseIdx, 5u, selectedCur ? 1.0 : 0.0);
                outAt(caseIdx, 6u, selectedHist ? 1.0 : 0.0);
                // 读端闸门：输出这条流"能不能拿来着色"与"有没有候选数"**必须**各说一件事。
                outAt(caseIdx, 7u, diReservoirIsValid(stream.held, 0xffffu) ? 1.0 : 0.0);
                outAt(caseIdx, 8u, diReservoirHasCandidates(stream.held) ? 1.0 : 0.0);
                outAt(caseIdx, 9u, pi);
                outAt(caseIdx, 10u, piSum);
                outAt(caseIdx, 11u, stream.canonicalCredit);   // 与 pairwise 无关 ⟹ 必须仍是 0
                outAt(caseIdx, 12u, 0.0);
                outAt(caseIdx, 13u, kFirstCandidateRandom);    // 具名常量的值（期望 0.5）
                outAt(caseIdx, 14u, 0.0);
            }
            else
            {
                DiReservoirStream stream = {};
                stream.held = base;
                stream.Close();
                outAt(caseIdx, 0u, stream.held.weightSum);
                outAt(caseIdx, 1u, stream.held.M);
                outAt(caseIdx, 2u, stream.held.targetPdf);
                outAt(caseIdx, 3u, 1.0);
                for (uint s7 = 4u; s7 < 15u; ++s7)
                    outAt(caseIdx, s7, 0.0);
            }
            outAt(caseIdx, 15u, 1.0);
        }
        return;

    case kOpDenoiseChanStats:  // 22：邻域 μ±γσ 裁剪（**真模块** = `rtgi_denoise_shape.slang` 的 denoiseChanStats* + YCoCg）
        {
            // 🔴 本 op 打的三个函数与产品那条 3×3 循环**同一份**（`kdx/shaders/rtgi_denoise_shape.slang`）。
            // 探针只负责"算出来的数对不对"；"界只来自快历史 / 钳在 lerp 之前"那类接线次序判据
            // 在 `tests/test_restir_gi.cppm` 的源树锚点——缺一个就有洞（A/A′ 两刀的实测教训）。
            const uint sub = uint(round(inAt(caseIdx, kStatsSubmode)));
            if (sub != kStatsSubGammaInput && sub != kStatsSubGammaDefault
                && sub != kStatsSubNoClipRoundtrip)
            {
                // 未知子模式：恒写 0（"没算"在回读里必须与"算出 0"可分——[15] 那格除外，
                // 它只证明跑到本分支）。协议编号不复用，所以旧的号不许悄悄落进任何一条算式。
                for (uint s0 = 0u; s0 < 15u; ++s0)
                    outAt(caseIdx, s0, 0.0);
                outAt(caseIdx, 15u, 1.0);
                return;
            }

            const float3 value = inVec3(caseIdx, kStatsValue);
            const float3 valueYcc = denoiseLinearToYCoCg(value);   // [12..14]：钳之前的色空间值
            float3 clamped = float3(0.0, 0.0, 0.0);
            float3 sum = float3(0.0, 0.0, 0.0);
            float3 sumSq = float3(0.0, 0.0, 0.0);
            float count = 0.0;
            float gammaUsed = 0.0;
            if (sub == kStatsSubNoClipRoundtrip)
            {
                // 无裁剪往返：只测 YCoCg 这一对正反变换（界不参与）。取**dyadic** 输入时正反变换
                // 的每一步都是二进制精确的 ⟹ C++ 侧可以按**逐位**判，而不必给容差。
                clamped = denoiseYCoCgToLinear(valueYcc);
            }
            else
            {
                // 累加统计：从**空**起底（没有"起盒格"了，这一步本身是被测项：统计起点不是 cur
                // 就不会有 count = 0 这一档，而「空统计不钳」是 M2 的语义而不是防御性写法）。
                // 再按各自的帧数并入前 nTaps 格邻居。**每一格都调 add**（超出 nTaps 的格喂 0），
                // 包括被拒的那些——排除是 `denoiseChanStatsAdd` 内部的判断，测试侧不许先 `continue`，
                // 否则产品里那条闸门就没有执行者，删掉它探针不会红。
                DenoiseChanStats stats = denoiseChanStatsNew();
                const uint nTaps = uint(round(inAt(caseIdx, kStatsTaps)));
                stats = denoiseChanStatsAdd(stats, denoiseLinearToYCoCg(inVec3(caseIdx, kARadiance)),
                    nTaps > 0u ? inAt(caseIdx, kAPdf) : 0.0);
                stats = denoiseChanStatsAdd(stats, denoiseLinearToYCoCg(inVec3(caseIdx, kBPosition)),
                    nTaps > 1u ? inAt(caseIdx, kBPdf) : 0.0);
                stats = denoiseChanStatsAdd(stats, denoiseLinearToYCoCg(inVec3(caseIdx, kBNormal)),
                    nTaps > 2u ? inAt(caseIdx, kBWeightSum) : 0.0);
                stats = denoiseChanStatsAdd(stats, denoiseLinearToYCoCg(inVec3(caseIdx, kBRadiance)),
                    nTaps > 3u ? inAt(caseIdx, kBReserved30) : 0.0);
                // gamma 两档：0 = 用输入槽（钉"塔到 μ"与"放大"两个方向），
                // 1 = 用探针自带档 `kProbeClipGamma`（钉"γ=2 这一档算出来是什么"；它与出厂
                //     配置档相等由 CPU 侧对账，见 tests/test_restir_gi_algebra.cppm）。
                gammaUsed = sub == kStatsSubGammaDefault ? kProbeClipGamma
                    : inAt(caseIdx, kStatsGammaSlot);
                clamped = denoiseChanStatsClip(stats, value, gammaUsed);
                // 回显的是 stats 的**原始累加态**（sum / sumSq / count），**不是** μ/σ：
                // 探针若自己算一遍 mean 与 sqrt(…)，就等于把被测物抄一份，"两者一起错"它失明
                // （本文件反复强调的那条）。C++ 侧从 sum/sumSq/count 独立算 μ、σ、两条边。
                sum = stats.sum;
                sumSq = stats.sumSq;
                count = stats.count;
            }
            outAt(caseIdx, 0u, clamped.x);
            outAt(caseIdx, 1u, clamped.y);
            outAt(caseIdx, 2u, clamped.z);
            outAt(caseIdx, 3u, sum.x);
            outAt(caseIdx, 4u, sum.y);
            outAt(caseIdx, 5u, sum.z);
            outAt(caseIdx, 6u, sumSq.x);
            outAt(caseIdx, 7u, sumSq.y);
            outAt(caseIdx, 8u, sumSq.z);
            // [9..10] = 生效 gamma 的**两格冗余**（不一致 = 有人把标量 gamma 写成了分量式）；
            // [11] = stats.count（参与统计的**格数**）。⑥⑦ 那对用例的靶就是这一格：
            // 帧数闸门写坏时 sum 也会变，但"只改闸门不改 count 累加"这种半对写法只有 count 红。
            outAt(caseIdx, 9u, gammaUsed);
            outAt(caseIdx, 10u, gammaUsed);
            outAt(caseIdx, 11u, count);
            outAt(caseIdx, 12u, valueYcc.x);
            outAt(caseIdx, 13u, valueYcc.y);
            outAt(caseIdx, 14u, valueYcc.z);
            outAt(caseIdx, 15u, 1.0);
        }
        return;

    case kOpDenoiseReproject:  // 23：半分辨率重投影的对齐口径（真模块 denoiseHalfSampleUv / denoiseHalfTexelAt）
        {
            // 🔴 本 op **不重述**任何一条式子：三档都只调产品的两个函数，连"先加位移再量化"的顺序
            //   也照产品写。探针自己算一遍"样本 = 2px+0.5"就等于把被测物抄一份，那种判据对
            //   "产品与探针一起错"完全失明（本文件反复强调的一条）。
            const uint sub = uint(round(inAt(caseIdx, kReprSubmode)));
            if (sub != kReprSubSampleUv && sub != kReprSubTexelAt && sub != kReprSubProduct
                && sub != kReprSubTiered && sub != kReprSubWrapper)
            {
                // 未知子模式：恒写 0（协议编号不复用 ⟹ 旧的/写错的号不许悄悄落进任何算式）。
                for (uint s0 = 0u; s0 < 15u; ++s0)
                    outAt(caseIdx, s0, 0.0);
                outAt(caseIdx, 15u, 1.0);
                return;
            }
            const float2 halfSize = float2(inAt(caseIdx, kReprHalfX), inAt(caseIdx, kReprHalfY));
            float2 uv = float2(0.0, 0.0);
            float2 idx = float2(0.0, 0.0);
            // 🔴 子模式 0 / 2 吃 **[10] 的显式倍数**而不是产品常量：C++ 侧那张字面量表是按
            //   D = 2 手工推的（401/2048 那一族），产品换档时**那份表本身要重推**才有意义
            //   （D=1 时"块中心假设"与"样本点假设"逐位同 ⟹ ① 的两条对比判据结构性失明）。
            //   产品实际取哪一档由子模式 4（无参包装）+ C++ 侧按 CPU 常量派的不变式钉。
            const float tier = inAt(caseIdx, kReprDownscale);
            if (sub == kReprSubSampleUv)
            {
                const int2 px = int2(int(round(inAt(caseIdx, kReprSlotX))),
                    int(round(inAt(caseIdx, kReprSlotY))));
                uv = rtgiSignalGridSampleUvAt(px, halfSize, tier);
            }
            else if (sub == kReprSubTexelAt)
            {
                uv = float2(inAt(caseIdx, kReprSlotX), inAt(caseIdx, kReprSlotY));
                const int2 got = denoiseHalfTexelAt(uv, halfSize);
                idx = float2(float(got.x), float(got.y));
            }
            else if (sub == kReprSubTiered)
            {
                // 显式倍数档（2026-11-16 分辨率实验刀）：同一个换算在 D = 1 / 2 / 4 下**各自**算得
                // 对不对。🔴 **本档钉不到产品用的是哪一档**——产品调的是无 `d` 参数的包装
                // （倍数取 `rtgi_signal_grid.slang` 的常量，调用点没有给错的余地），所以"产品声明的
                // 档 == CPU 的档"那一半住在 `tests/test_restir_gi.cppm` 的源树锚（两侧字面量
                // 相等 + 换算行必须吃 helper）。两半的分工写在那里，别把这里读成"三档都被产品跑过"。
                const int2 px = int2(int(round(inAt(caseIdx, kReprSlotX))),
                    int(round(inAt(caseIdx, kReprSlotY))));
                const uint d = uint(round(inAt(caseIdx, kReprDownscale)));
                const int2 full = rtgiSignalFullPixAt(px, d);
                const float2 sampleUv = rtgiSignalGridSampleUvAt(px, halfSize, float(d));
                // 往返恒等：渲染格 → 信号格必须回到原格（两条式子在**同一个** d 下互逆）。
                // 这条对"只改一半"的变异敏感：只改 full→grid 那半 ⟹ [4][5] 当场红。
                const int2 back = rtgiSignalGridPixAt(full, d);
                outAt(caseIdx, 0u, float(full.x));
                outAt(caseIdx, 1u, float(full.y));
                outAt(caseIdx, 2u, sampleUv.x);
                outAt(caseIdx, 3u, sampleUv.y);
                outAt(caseIdx, 4u, float(back.x));
                outAt(caseIdx, 5u, float(back.y));
                for (uint s0 = 6u; s0 < 15u; ++s0)
                    outAt(caseIdx, s0, 0.0);
                outAt(caseIdx, 15u, 1.0);
                return;
            }
            else if (sub == kReprSubProduct)   // 显式写出条件：下面还有 wrapper 分支，裸 else 之后不许再有 else if
            {
                // 与产品同一条式子（**顺序也算被测项**：先加位移、再量化。反过来先量化再加 UV
                // 位移是另一个数，而它在静态档同样看不出来）。
                const int2 px = int2(int(round(inAt(caseIdx, kReprSlotX))),
                    int(round(inAt(caseIdx, kReprSlotY))));
                const float2 mv = float2(inAt(caseIdx, kReprMvX), inAt(caseIdx, kReprMvY));
                uv = rtgiSignalGridSampleUvAt(px, halfSize, tier) + mv;
                const int2 got = denoiseHalfTexelAt(uv, halfSize);
                idx = float2(float(got.x), float(got.y));
            }
            else if (sub == kReprSubWrapper)
            {
                // 产品那两行的**原样**（倍数取 `rtgi_signal_grid.slang` 的常量，测试喂不进去）：
                // mv 恒 0，钉的是"无论产品在哪一档，样本点都在渲染纹素 D·px 的中心"这条不变式。
                // C++ 侧的期望 uv 与不变式里的 D 都取 **CPU 的** `kRtgiSignalDownscale` —— 两侧
                // 各派生一份再比，才是真正的跨侧对账（比只比字面量的源树锚多一层：它连算式一起比）。
                const int2 px = int2(int(round(inAt(caseIdx, kReprSlotX))),
                    int(round(inAt(caseIdx, kReprSlotY))));
                uv = denoiseHalfSampleUv(px, halfSize);
                const int2 got = denoiseHalfTexelAt(uv, halfSize);
                idx = float2(float(got.x), float(got.y));
            }
            outAt(caseIdx, 0u, idx.x);
            outAt(caseIdx, 1u, idx.y);
            outAt(caseIdx, 2u, uv.x);
            outAt(caseIdx, 3u, uv.y);
            for (uint s0 = 4u; s0 < 15u; ++s0)
                outAt(caseIdx, s0, 0.0);
            outAt(caseIdx, 15u, 1.0);
        }
        return;

    case kOpDenoiseNormHitDist:  // 26：去噪命中距离归一化（**真函数** denoiseNormHitDist）
        {
            // 🔴 本 case 只有"调一次产品函数"这一件事。在这里再写一遍 `saturate(t/f)` 就等于
            //   把被测物抄一份，对"产品与探针一起错"完全失明（本文件反复强调的那条）。
            outAt(caseIdx, 0u, denoiseNormHitDist(inAt(caseIdx, kHitMeters),
                inAt(caseIdx, kHitViewZ), inAt(caseIdx, kHitRough),
                inAt(caseIdx, kHitMeterScale)));
            for (uint s0 = 1u; s0 < 15u; ++s0)
                outAt(caseIdx, s0, 0.0);
            outAt(caseIdx, 15u, 1.0);
        }
        return;

    case kOpDenoiseHistoryConfidence:  // 27：历史置信度（**真函数** denoiseHistoryConfidence）
        {
            // 同 op26：这里只做一次调用，绝不在探针里再写一遍 `1 − |Δ|/denom` 那套。
            outAt(caseIdx, 0u, denoiseHistoryConfidence(inAt(caseIdx, kConfPrevZ),
                inAt(caseIdx, kConfPrevZExp), inAt(caseIdx, kConfNormalDot)));
            for (uint s0 = 1u; s0 < 15u; ++s0)
                outAt(caseIdx, s0, 0.0);
            outAt(caseIdx, 15u, 1.0);
        }
        return;

    case kOpDenoiseBilinearFold:  // 28：2×2 双线性取格 + 支撑折减（真模块 denoiseBilinearTaps* / denoiseSupportFoldedAlpha）
        {
            const uint sub = uint(round(inAt(caseIdx, kFoldSubmode)));
            if (sub == kFoldSubAlpha)
            {
                // 🔴 只调一次产品函数。**不许**在这里写 `alpha * sumW`：那等于探针自己实现一份，
                //    对"产品把折减写成归一化（alpha / sumW）或写成 max(alpha, sumW)"这类改法失明。
                const float alpha = inAt(caseIdx, kFoldAX);
                const float sumW = inAt(caseIdx, kFoldAY);
                outAt(caseIdx, 0u, denoiseSupportFoldedAlpha(alpha, sumW));
                outAt(caseIdx, 1u, sumW);
                for (uint s0 = 2u; s0 < 15u; ++s0)
                    outAt(caseIdx, s0, 0.0);
                outAt(caseIdx, 15u, 1.0);
                return;
            }
            int2 i0 = int2(0, 0);
            float4 w = float4(0.0, 0.0, 0.0, 0.0);
            const float2 s = float2(inAt(caseIdx, kFoldAX), inAt(caseIdx, kFoldAY));
            float tier = float(kRtgiSignalDownscale);
            if (sub == kFoldSubTapsTiered)
            {
                // 显式倍数档（D=1/2/4 各自算得对不对）。⚠ 它**钉不到产品用哪一档**（那一半由子
                // 模式 1 的无参包装 + C++ 侧按 CPU 常量派的期望钉），逐字同 op23 的分工。
                tier = inAt(caseIdx, kFoldDownscale);
                denoiseBilinearTapsAt(s, tier, i0, w);
            }
            else if (sub == kFoldSubTapsProduct)
            {
                denoiseBilinearTaps(s, i0, w);
            }
            else
            {
                // 未知子模式：恒写 0（协议编号不复用 ⟹ 旧的/写错的号不许悄悄落进任何算式）。
                for (uint s0 = 0u; s0 < 15u; ++s0)
                    outAt(caseIdx, s0, 0.0);
                outAt(caseIdx, 15u, 1.0);
                return;
            }
            outAt(caseIdx, 0u, float(i0.x));
            outAt(caseIdx, 1u, float(i0.y));
            outAt(caseIdx, 2u, w[0]);
            outAt(caseIdx, 3u, w[1]);
            outAt(caseIdx, 4u, w[2]);
            outAt(caseIdx, 5u, w[3]);
            outAt(caseIdx, 6u, w.x + w.y + w.z + w.w);
            outAt(caseIdx, 7u, tier);
            for (uint s0 = 8u; s0 < 15u; ++s0)
                outAt(caseIdx, s0, 0.0);
            outAt(caseIdx, 15u, 1.0);
        }
        return;

    case kOpAtrousEdgeWeight:  // 29：粗糙度感知法向门（真模块 rtgiNormalEdgeSigma / rtgiAtrousEdgeWeight）
        {
            const uint sub = uint(round(inAt(caseIdx, kEdgeSubmode)));
            const float rough = inAt(caseIdx, kEdgeRough);
            if (sub == kEdgeSubSigma)
            {
                // 🔴 三个读数都走产品函数：σ_eff(base, r) / σ_eff(base, 0) / σ_eff(0, r)。
                //    第三条把**加项本身**孤立出来（base=0 ⟹ 结果就是 r⁴），这样"加项写成 r² 或
                //    r"这类改法会直接红在 [2]，而不用测试侧知道 σ_n 是多少（那枚数是 shader 的常数，
                //    测试抄一份 = 第二份真相）。
                const float base = inAt(caseIdx, kEdgeBase);
                outAt(caseIdx, 0u, rtgiNormalEdgeSigma(base, rough));
                outAt(caseIdx, 1u, rtgiNormalEdgeSigma(base, 0.0));
                outAt(caseIdx, 2u, rtgiNormalEdgeSigma(0.0, rough));
                for (uint s0 = 3u; s0 < 15u; ++s0)
                    outAt(caseIdx, s0, 0.0);
                outAt(caseIdx, 15u, 1.0);
                return;
            }
            if (sub == kEdgeSubWeight)
            {
                // 喂一组**深度完全相同**（dd=0 ⟹ 深度项逐位 = 1）、夹角余弦 = [6] 的法向，于是输出
                // 只剩法向那一项。nC = (1,0,0)、nQ = (cos,0,0) ⟹ dot 恰等于喂进去的那个数。
                // [1] 是同一格在 r=0 下的权重（旧式对照，同一个被测函数）；[2] 回显 dot 供阳性自证。
                const float cosT = inAt(caseIdx, kEdgeBase);
                const float3 nC = float3(1.0, 0.0, 0.0);
                const float3 nQ = float3(cosT, 0.0, 0.0);
                outAt(caseIdx, 0u, rtgiAtrousEdgeWeight(0.0, 0.0, nC, nQ, rough));
                outAt(caseIdx, 1u, rtgiAtrousEdgeWeight(0.0, 0.0, nC, nQ, 0.0));
                outAt(caseIdx, 2u, dot(nQ, nC));
                for (uint s0 = 3u; s0 < 15u; ++s0)
                    outAt(caseIdx, s0, 0.0);
                outAt(caseIdx, 15u, 1.0);
                return;
            }
            // 未知子模式：恒 0。
            for (uint s0 = 0u; s0 < 15u; ++s0)
                outAt(caseIdx, s0, 0.0);
            outAt(caseIdx, 15u, 1.0);
        }
        return;

    default:  // 不可达（C++ 侧只发 0..23、26..29）；写成显式分支是为了不让未初始化 r 漏到输出
        r = {};
        flag = 0.0;
        break;
    }

    writePacked(caseIdx, r, flag);
}
