// restir_temporal.comp.slang —— ReSTIR GI 第 2 段：**时域复用**（规格 §3.2）。
//
// ## 这一段回答的问题
//
// **把上一帧的 reservoir 按规格 §3.2 的时域复用合并进本帧的初始 reservoir，均值还是不是
// 那个均值。** 第 1 段钉的是"一个 reservoir 表示 K 个候选"（无偏，实测 ±0.25%），本段在它后面
// 加**唯一一个新自由度**：跨帧合并。空间复用（spatial）明确**不做**（第 3 段）。
//
// ## 单位推导（🔴 先读 `restir_gi.slang` 文件头那条「为什么密度必须是真立体角密度」与三件时域代数）
//
// 记 `p_r(s) = cosToSolidAnglePdf(max(0, N_r · dir(s,r))) = max(0, N_r · dir(s,r))/π`
// = 样本 s 在接收面 r 上的**真立体角采样密度**（sr⁻¹）。J 是它的测度比，两者同源。
// reservoir 存的是**裸入射 L**（B′，与规格 §2.1 的 `radiance` 字段同义）—— 🔴 本 pass **不改写**
// `radiance`，它只换"被选中的是哪一个样本"。
//
//   fresh（init 已收尾）：`weightSum = Σ(t_i/p_i)/(t̂·K)`，`t = lum(BRDF·L·cos)`
//     ⟹ 合并时 `risWeight = t̂ · weightSum · M = Σ_i t_i/p_i`  ← 含 BRDF，**与接收面有关**
//   历史（上帧已收尾）：`weightSum_H = Σ(t_i/p_i)/t̂_old`
//   本帧：`t_new = lum(BRDF_cur·L̂·cos_cur)`（`restirGiTargetPdf` 在**当前**接收面 + **当前**
//        材质上现算）
//        `risWeight_H = t_new · (weightSum_H · J) · M_H = (t_new/t̂_old) · M_H · mean_H(t/p) · J`
//
// 🔴 `t_new/t̂_old` 这一项**不需要任何跨帧元数据**：分母 `t̂_old` 已经烘在 `weightSum_H` 里
// （那条除的就是它），分子 `t_new` 由本像素现算。旧写法（方案 A）
// 把 q 折进 radiance，于是必须显式改写 `f_new = f_old·q_new/q_old` 并跨帧存 `q_old` ——
// B′ 删掉那一步的代价是"resolve 要在 shade 之后乘一次 BRDF"，收益是 radiance 变成纯样本属性。
//
// ⚠ **本段之前写的是**「`t = lum(L)·p` ⟹ `risWeight = Σ lum(L_i)`，与接收面无关」与
// 「`risWeight_H = M_H·mean_H(lum L)·J·(p_new/p_old)`」。**那两条随 target 换口径一起作废**
// （2026-11-11 换成 BRDF target）：target 里不再有 p，`t/p` 不再等于 `lum(L)`，`risWeight`
// 也不再与接收面无关 —— 它现在**该**依赖接收面（那正是 BRDF 进选择的意义）。
// 下面两条推论因此换了式子（保持的量从 `mean lum(L)` 变成 `mean(t/p)`），
// 而"没有把复用做成又一层平均"的论证一字不改。
//
// 两条被 `tests/test_restir_gi.cppm` 钉住的推论：
//
//  ① **静态机位 ⟹ J = 1 且 t_new = t̂_old**（同一个接收面、同一份材质——材质读的是同一个纹素）
//     ⟹ `risWeight_H = M_H·mean_H(t/p)`，与 fresh 项 **同形** ⟹ 合并**精确保持 `mean(t/p)`**
//     （常数 baseColor / 常数天空 / 变亮度三种输入都验）。
//     这就是任务书那条解析判据，也是"没把复用做成又一层平均"的机器形式。
//     ⚠ basic bias correction 在这一条里**不添乱**：静态机位下历史接收面 == 当前接收面
//     ⟹ `temporalP = t̂` ⟹ `pi/piSum = 1/(t̂·(K+M_H))`，与 basic 档（`Close(1.0, t̂·M)`）
//     **代数等价**
//     （不是逐位：`w·t̂/((t̂·M)·t̂)` 与 `w/(t̂·M)` 差一个结合顺序的舍入，相对 ~1e-7。
//     推导在下面归一化那段注释里，独立断言在 `tests/test_restir_gi.cppm`）。
//  ② 常数辐射 + 常数材质下均值保持 ⟺ `J · (t_new/t̂_old) = 1` ⟹ 这两个因子是**乘在一起的一对**，
//     不是重复修正。它们分别住在两处（J 乘 `weightSum`、t 比值由"target 在哪个面 + 哪份材质上算"
//     给出），少算一个就偏一个：只乘 J 而 target 不吃当前面（或反之）都会让常数场景在相机平移下
//     偏亮/偏暗。
//     ⚠ 一般运动下 `J·(t_new/t̂_old) ≠ 1`，**算法本身就是有偏的**（这是跨面复用的定义性偏置，
//     bias correction 就是为它存在的；规格 §8 第 3 行）。本段按规格 §3.2 开 basic bias
//     correction，**不**为了让静态判据在运动下也绿而改公式；运动下的真实表现由推拉协议读数说话。
//
// ## 🔴 上一帧 G-buffer：第 2 段没有它 ⟹ 判据结构上失效（实测），第 2.5 段补上了
//
// 规格做法（§3.2）是**读上一帧 G-buffer 的表面**，与当前表面比相似度，
// 并把它的 worldPos 当作 Jacobian 的旧接收面。
//
// ### 第 2 段没有它时发生了什么（读数留档，别把它当"精度差一点"）
//
//  ① **表面匹配判据在切机位后仍然 100% 通过**（`restir_temporal_meta` 探针实测：邻域匹配
//     100.0%、fallback 0.0%、无历史 0.0%，M 中位恒等于上限 24 —— cut 后第 0/8/25/60/200 帧
//     全部如此）。原因不是判据写错，而是它**结构上看不见**相机动了：拿"当前 G-buffer 在
//     重投影像素处"当上一帧表面，而场景静止 ⟹ 那两个 3D 点**本来就是同一块表面的两个点**，
//     距离只有视差量级（≪ 2%·视深）⟹ 永远通过。
//     ⚠ 当时文件头写的"退化成'重投影落点是不是同一块表面'，仍是有用的去遮挡/边缘判据"
//       **是错的**，被这条读数推翻并已删除。
//  ② 可见性射线同样不拒（这一条是对的）：场景没变，那个次级表面**确实**还看得见。
//     问题不在"看不看得见"，在"这个样本是按**哪个接收面**重加权来的"。
//  ③ 于是没有任何一道判据挡得住错误历史，而窗长 20 让它占 `20/24 = 83%` 权重
//     ⟹ 规格算法在运动下的已知偏置（`J·pr ≠ 1`，§8 第 3 行；见上面推论 ②）以 83% 权重压进来。
//  ④ **消融证明就是它**：同一条管线、同一份代码，只把时域窗长从 20 改成 0
//     （= 合并退化成"历史权重 0"，其余一字不动），推拉协议的**运动瞬态 mAD** 从
//     **18.0 → 2.95**（对照现有 EMA 链 4.16）。有符号均值同步：cap=20 时 −2.24 且 10 个样本
//     **全部同号**（系统性偏暗 = 偏置），cap=0 时 +0.03（无系统项）。
//
// ### 第 2.5 段的修法（本文件现在就是这一版）
//
//  · `restir_init` 多写三张半分辨率图 = **本帧的 primary 接收面**（position+线性视深 /
//    normal+有效位 / 材质），帧末三条 `restir_commit_surface*` blit 提交成下一帧的历史。
//    通道契约唯一真相源 → `restir_gi.slang` 的「primary 接收面的三张图」段。
//  · 本 pass 的 `historySurfaceAt()` 读那三张历史图，**取代**第 2 段拿当前 G-buffer 近似的做法。
//    于是相似度判据从"重投影落点是不是同一块表面"（恒真）变成规格 §3.2 的**重投影遮挡校验**：
//    上一帧那个屏幕位置上的表面，是不是就是我现在这个点。去遮挡处上一帧那里是**前面的遮挡物**
//    ⟹ 视深差得远 ⟹ 拒。
//  · Jacobian 的 `prevPrimaryPos` 与 bias correction 的历史接收面**同一个来源**（历史图），
//    不再用"当前帧在重投影像素处的那个点"。
//    ⟹ 静止几何 + 运动相机下 `prevPrimaryPos ≈ curPrimaryPos`（P 上一帧就在 prevHalf 那里）
//    ⟹ **J ≈ 1 且 qr ≈ 1** ⟹ 第 1 节那个闭式偏置应当自己消失。
//    ⚠ 这是**预测**，不是读数。读数在任务报告里；如果偏置没消失，先查历史图的读取与
//      坐标系（uv 口径、半→全纹素、y 翻转），**不要**放宽阈值或调窗长 `rtgi.restir_history`。
//  · 深度项 = 规格 §3.2 的**线性视深相对差**（实现 = `restirGiSameReceiverSurface`）。
//    本仓没有 motion 向量，但 `prevViewProj * P` 的 `.w` 就是规格式子里的
//    `expectedPrevViewDepth`；历史图里存的也是同一口径的 `view-space z`（`sceneViewDepth`）
//    ⟹ 两者直接比，不需要再合成 `motion.z`。静止机位下它与旧的世界距离判据都拒同样的遮挡物，
//    相机运动时则按规格只比深度方向、不再把横向位移算进深度差。
//
// ## 候选图案与扫描结构（2026-11-13 换成自研构造；构造细节 → `temporalDiscOffset` 函数头）
//
// 原来这里是「8 项 3×3 环表 + 环形轮转 + 固定 6 次循环 + `i == 5` 切换 fallback 语义」。
// 换掉它的理由不是风格，是三条可核对的事实：
//
//  ① **名义"5 邻域"，实际只扫 4 条。** 循环上界是「样本数 + 1」，而第一条（`i == 0`）不吃
//    偏移 = 重投影点本身 ⟹ 6 次迭代 = 中心 + **4** 条邻域 + 1 条 fallback，配置与规格注释
//    里写的「5 邻域」从来没有过。
//  ② **有的像素永远不试最近的邻居。** 环表把四个角（距离 √2）排在四条边（距离 1）前面，
//    而每次只扫起点之后**连续** 4 项 ⟹ `startIdx == 7`（1/8 的像素×帧）扫到的四项**全是角**，
//    一条距离 1 的边中点都不试。同一相位的整片像素共享同一组盲区。
//  ③ **扫描次序里没有"近"这个概念。** 首条命中即停 ⟹ 次序直接决定接到的是哪块表面，
//    而环表的半径序列先远后近。
//
// 现在：候选 0 = 重投影纹素 → 候选 1..5 = **自研低差异圆盘**（面积分层半径 + 黄金角推进，
// 半径随 k 单调不减，尺度 2 个半分辨率纹素）→ 最后一条 = 本像素自己（零运动位置）。
// **首条命中即停**保留，含义随次序变成「取最近的可用历史」。三处口径与旧版不同：
//  · 半径 1 → 2：半径 1 的圆盘在纹素网格里只有 8 个落点，序列根本没有展开的余地
//    （实测：R=1 / N=5 有 20% 的候选落回中心，而 R=2 只有 3.2%）；而放宽半径的代价
//    ——「把真历史误杀」——在本仓的判据口径下是可以算的：横向挪 d 个半分辨率纹素，
//    45° 倾斜面的**线性视深**相对差 ≈ 2d/焦距像素 ≈ 0.09%·d（1600×900 / fov 45° 的交付档
//    焦距 ≈ 1100 px），d=2 就是 0.18%，比深度判据的预算（10%，`kDepthThreshold`）低两个量级。
//    ⟹ 连续表面上半径 2 几乎不多杀一条，被多杀掉的都是真几何间断（那正是判据要杀的）。
//  · 🔴 最后那条**零运动候选不再豁免几何判据**（旧版只判材质与有效性）。豁免的用处是给
//    "当前表面在上一帧不存在"兜底，而自第 2.5 段起几何判据比的已经是**真正的**上一帧表面
//    ⟹ 豁免等于在这一个位置把唯一能认出"这块历史不是这块面"的校验关掉，而那正是拖影的
//    结构入口。方向由本仓自己的消融读数定：同一管线只把时域窗长 20 → 0，推拉运动瞬态 mAD
//    18.0 → 2.95（上面「第 2 段没有它时发生了什么」第 ④ 条）——**错的**历史比**没有**历史贵。
//  · 出画分两种处置（旧版一种 `inBounds` 管两种）：投到画面外但 `.w > 0` ⟹ 视深参考量有效
//    ⟹ 只试零运动那条并照判全部判据；点在上一帧相机**背后**（`.w ≤ 0`）⟹ 参考量本身就是
//    垃圾 ⟹ 整帧不用历史（旧版在这里会**不校验**地把本像素历史接进来）。
//
// ## 与规格的一处刻意偏离（其余逐条对齐）
//
//  ① **ray-traced bias correction 未做**，本段只开 basic（规格 §5.2 的默认档）。
//     Basic **不追样本可见性**：最终可见性由 `restir_resolve` 对**被选中**的那一条追一根。
//     ⚠ Basic 下本段**一根射线都不追**，所以 2026-11-14 起连 TLAS 绑定都没有了（原先那枚
//     "保留给未开的 ray-traced 档"的绑定在 SPV 里是纯死资源）；接回追射线那一档时要连
//     绑定一起加回来。⚠ basic 只改归一化常数，不改"被选中的样本来自哪个接收面"——
//     这条偏置是规格 §8 第 3 行承认的缺陷，不是本实现的额外偏差；
//     该行同时列了三种档位的取舍（Basic / Pairwise / 追射线）。
//
// ⚠ 零运动候选的实测占比照旧是 **0.0%**（静止场景里重投影第一发就中，走不到它），而静止
//   机位下它与候选 0 是同一个纹素 ⟹ 被去重跳过。这一整条搜索**在静止档上不被行使**，
//   所以它的改动在第 64 帧的三档截图上逐位不可见（读数 → `git:docs/restir_cleanroom_plan.md`
//   §10 的 W5 段）；信息只在运动档。
//
// ## 🔴 本 pass 没有沸腾过滤（boiling filter，2026-11-13 删）
//
// 参考实现在 temporal 末尾做组内"高权重样本清空"（`10/clamp(s)−9` 倍阈值）。公开论文没有
// 这条机制，本仓已按净室口径删除：本 pass 的产物**直接**写进四张输出图，中间不再有裁决。
// 判决与接回时机 → 规格 §9 第 30 行。⚠ 早退形态也跟着回来了：没有 `groupshared` 就没有
// barrier，越界线程在 `main` 首行直接 return（越界**写** storage image 仍是内存破坏，
// 所以守卫留在写之前）。
//
// ## 机制自证（任务书"如果历史长度仍然很高、拒绝率很低、瞬态不降，就是没咬住"）
//
// 三条读数都能从输出图直接取，不需要额外 pass：`restir_reservoir1.w` = 合并后的 **M**
// （历史被接受才会涨到 K+cap，恒等于 K = 一条历史都没接上）、`restir_reservoir2.w` = **age**
// （恒 0 = 同上）、可见性拒绝率要临时计数器（见任务报告的实现方式）。

import rtgi_hemi;   // hashU / u01（确定性随机数，与 init 同一个哈希、不同偏移，不撞流）
import restir_gi;   // reservoir 代数 + 三件时域 helper + 存储/元数据契约
import scene;       // worldFromDepth(22) / octDecode / readTaaPrevViewProj + mulM(30) / readSceneEyePos
                    // + sceneToRtSpace(35)：只有与 RT 样本混算的接收面才搬，重投影仍吃渲染空间
import rtgi_signal_grid;  // 信号网格 ↔ 渲染网格的换算本体（倍数不在本文件写死）
import temporal_reprojection;  // 重投影纯数学（prevClip / prevUv / 原始差量，零 binding）
import material_transport;  // A3c：SurfaceMaterial / MaterialCompatibility 传输契约
import material_surface;  // A3c：G-buffer 事实 + ObjectMaterialExt → 统一派生 SurfaceMaterial

/// push constant（compute-push 反射管线提取，C++ 侧 = compute_push_types_generated 同名 struct）。
/// 布局 = 8 个 4B 槽、零 padding（scalar block layout）；尺寸契约单一落点 = 反射生成物。
struct RestirTemporalPush
{
    uint  frameIndex;      // 帧号（只进邻域起点与选中随机数的哈希输入 —— 不参与任何算式）
    uint  halfW;           // 输出图宽（= dispatch 覆盖的像素数，越界守卫）
    uint  halfH;
    uint  fullW;           // 渲染网格宽（半→全纹素换算与 uv 归一化）
    uint  fullH;
    uint  historyValid;    // 1 = 可以用上一帧的历史（0 = 首帧 / resize / 历史图换代）
    float tMax;            // 天空样本可见性射线的远界（Basic 不用；ray-traced bias correction
                           //   预留。🔴 与 init 的 tMax 同一个值，装配层给）
    // 🔴 时域窗长 = M 上限（配置 `rtgi.restir_history`，合法域 0..20，判点在唯一消费点
    //   `RtgiRestirTemporal` 构造函数）。它**必须**走 push 而不是 shader 常量：本文件原先那个
    //   `static const uint kMaxHistoryLength = 20u` 已删除 —— 留着就是两份真相，配置写 0
    //   而算式里还写着 20，"哪个生效"没有任何地方说过（任务书红线：单一来源）。
    //   0 = 历史权重归零（temporal 退化成透传，即 k4n 臂）；20 = Stage 2.5 那条完整 temporal。
    uint  historyWindow;
};

// ── 绑定面（避让 `scene.slang` 的 22 / 30 整段号）─────────────────────────────────────────
//   0  = depth（全分辨率）        1  = normal（全分辨率，oct）
//   2..5  = 本帧 init 的 reservoir 0/1/2 + 元数据
//   6..9  = **历史** reservoir 0/1/2 + 元数据（帧末 commit blit 写的上一帧 temporal 输出）
//   10..13 = RW 输出 reservoir 0/1/2 + 元数据
//   （14 号**已空出来**：原先那枚 TLAS 绑定 Basic 档一次都不 trace，2026-11-14 删；
//     接回 ray-traced bias correction 时再占用它）
//   15..16 = **历史** primary 接收面 pos/nrm（第 2.5 段）
//   17..18 = gbuffer_albedo / gbuffer_metalrough（target 的材质，2026-11-11 加）
//   19 = **历史** primary 接收面的材质（`(albedo.rgb, 12+12 bit packed metallic/roughness)`，
//        2026-11-12 加；通道契约 → `restir_gi.slang` 的「primary 接收面的三张图」段）
//  22 / 30 / 35 = sceneHeader / sceneTaa / rtgiParams（`sceneToRtSpace` 的 rtgiGridShift，债-210）。
// 节点体只映射 SPV 真声明的那些（先例 = `RtgiUpsample` / `restir_resolve` 那两段注释）。
[[vk::binding(0, 0)]] Texture2D<float> g_depth;
[[vk::binding(1, 0)]] Texture2D<float2> g_normal;
[[vk::binding(2, 0)]] Texture2D<float4> g_cur0;
[[vk::binding(3, 0)]] Texture2D<float4> g_cur1;
[[vk::binding(4, 0)]] Texture2D<float4> g_cur2;
[[vk::binding(5, 0)]] Texture2D<float4> g_curMeta;
[[vk::binding(6, 0)]] Texture2D<float4> g_hist0;
[[vk::binding(7, 0)]] Texture2D<float4> g_hist1;
[[vk::binding(8, 0)]] Texture2D<float4> g_hist2;
[[vk::binding(9, 0)]] Texture2D<float4> g_histMeta;
[[vk::binding(10, 0)]] RWTexture2D<float4> g_out0;
[[vk::binding(11, 0)]] RWTexture2D<float4> g_out1;
[[vk::binding(12, 0)]] RWTexture2D<float4> g_out2;
[[vk::binding(13, 0)]] RWTexture2D<float4> g_outMeta;
// ── 第 2.5 段：**上一帧的 primary 接收面**（init 的第 5/6/7 张输出，帧末三条 blit 提交）──
// 🔴 有了它，"上一帧那个屏幕位置是什么表面"才是**读**出来的而不是**近似**出来的：
//   `prevPrimaryPos`（Jacobian 的旧接收面）与相似度判据比的都是真正的上一帧表面。
//   通道契约 → `restir_gi.slang` 的「primary 接收面的三张图」段（读式 `restirGiUnpackSurface`）。
[[vk::binding(15, 0)]] Texture2D<float4> g_histSurfPos;
[[vk::binding(16, 0)]] Texture2D<float4> g_histSurfNrm;
// 上一帧接收面的材质：`(albedo.rgb, packed metal/rough)`。2026-11-12 起材质相似判据
// （规格 §3.2 的 temporal 在 normal/depth 之外还比材质）与 bias correction 的 `temporalP` 都吃它。
[[vk::binding(19, 0)]] Texture2D<float4> g_histSurfMat;
// A3c：历史接收面第 4 张材质图（specBase + 打包 model/behavior/transmission）。
[[vk::binding(20, 0)]] Texture2D<float4> g_histSurfMat2;
// A3c：当前像素 objectIndex 来源（gbuffer_position.w），配合 binding 54 材质扩展表求 MaterialLobes。
[[vk::binding(21, 0)]] Texture2D<float4> g_position;
// ── target 的两条材质输入（2026-11-11 这一刀加的，口径逐字同 `restir_init` 的 13/14）──
// 🔴 **fresh 与历史合并**两条 target 调用吃**当前像素**这一份材质与 V：target 问的是"这个样本
//   对**我**有多重要"，规格 §3.2 的 `target(样本, 当前的接收面)` 里那个接收面就是当前表面。
//   ⚠ 例外 = basic bias correction 的 `temporalP`：规格 §3.2 要求在**历史接收面**上求值，
//   2026-11-12 起吃 `hist.material` 与 `normalize(eyePos - hist.pos)`（历史面的材质与 V），
//   不再复用当前面那一份。历史材质来自 binding 19（见上面那段）。
//   这条偏离已补，不再是"没有上一帧材质 G-buffer"的架构约束。
[[vk::binding(17, 0)]] Texture2D<float4> g_albedo;
[[vk::binding(18, 0)]] Texture2D<float4> g_metalrough;

[[vk::push_constant]] RestirTemporalPush push;

// 天空判据：逐字同链上其余 pass 的 kFarDepth（两边必须同一个数，理由在 rtgi_temporal 那条注释）。
static const float kFarDepth = 0.9999;


// ── 表面匹配阈值（规格 §5.2 的 temporal 组：`normalThreshold` 0.6 / `depthThreshold` 0.1）──
// 法向 0.6 / 深度 0.1 是规格默认值，且深度项口径 = **线性视深**（view-space z，见
// `restirGiSameReceiverSurface`）。两枚都只住这里：spatial 通过共享 helper
// 吃同一套阈值语义，但各自保留自己的常量（规格两段默认值相同，改动时仍要分别确认）。
static const float kNormalThreshold = 0.6;
static const float kDepthThreshold = 0.1;

// ── 同一世界点校验（债-216 / 规格 §3.2「同一接收面」）──────────────────────────────────────
/// 历史 reservoir 若带着为**另一个接收面**算出的 t̂_old 进来，`t_new/t̂_old` 的重加权前提就没了：
/// 半分辨率历史面把 2×2 全像素折成一面，细腿那一格的代表面常是旁边的亮躯干/地面。法向 0.6 /
/// 视深 0.1（9 m 处 = 0.9 m）/ 同材质三道**全过** ⟹ 必须在世界位置上再设一道（根因定位见
/// `docs/在飞帧_plan.md` §4.2.9）。容差按**半分辨率足迹**推，不是试出来的：
///   · 透视投影下 uv 平移 1 个全分辨率纹素 ↔ 世界位移 z/f（f = 竖向焦距 px），半分辨率纹素 =
///     2 个全像素 ⟹ 1 texel = 2z/f（参考档 1280×720 / fov45° f≈869，z=9 m ⟹ 2.07 cm）。
///   · 2×2 下采样取块左上全像素为代表点，世界点偏离块中心 ≤ 半个 texel = z/f；重投影量化再
///     摊 ≤ 半个 texel；两者上界 2z/f = 1 texel。取 kTexels=1 即留 2× 余量给 fp16 深度抖动。
///   · 腿与躯干/地面分离 ~10 cm ≈ 5 texel，远超容差；同一表面逐点远小于它。
/// 语义 = **串联拒收**：只有能拒的判据才修得了 false positive；并联（同点直接过、否则走原三道）
/// 是原接受的**超集**，一条也拒不掉，腿白照旧。运动不靠并联放行 —— `readTaaMotion()` =
/// `prevSpin·inverse(curSpin)` 已把当前面精确搬进上一帧渲染空间（`scene_data.cppm:396`），
/// 静止/推拉下"同一世界点"不变量都成立；被拒的是"2×2 代表面换了"的块，正是要杀的那类。
/// 敏感度：kTexels = 1（采纳）vs 2 各测一次，读数见 §4.2.9 收账段。
static const float kRestirHistorySamePointTexels = 0.5;

/// 逐像素运动窗（2026-11-24 原型）：本像素的重投影位移 ≥ 本值时，把 M 上限压到 1。
/// 为什么不是全帧一个窗：wallhalo 速度扫描（0.005→0.667 m/帧）显示光晕从 ≈1.6 px/帧
/// 开始抬头，而同一帧里远处墙面只有亚像素位移；全帧窗会把远处也一起压短（拿噪声换光晕），
/// 逐像素窗只压真正在动的像素。
static const float kRestirPixelMotionWindowPx = 0.25f;
/// 第二输入：**逐像素深度相对变化**。halo2（视深 ~23 m）实测：屏幕位移 <0.25 px 的中心
/// 像素仍会被历史糊亮，而 `|ΔviewZ|/viewZ ≈ 0.7%`（0.1667 m/帧）。单看屏幕位移是全局参数
/// 思维；深度项把「前向推进但屏幕几乎不动」的像素也纳入。静止机位两项都 0 ⟹ 仍保留 8。
static const float kRestirPixelDepthRelWindow = 0.002f;
static const uint kRestirPixelMotionWindow = 1u;

// ── 年龄上限（= 规格 §5.2 的 `maxReservoirAge`）──────────────────────────────────────────
// ⚠ 这里**没有** M 上限（maxHistoryLength）那枚常量：它是运行期值 `push.historyWindow`
//   （配置 `rtgi.restir_history`），理由见上面 push 结构里那条。窗长的物理含义照旧：
//   running average 的新样本权重 = K/(K+M_cap)，也是"复用有没有把历史无限攥着不放"的
//   机器上界，同时是**偏置的来源**（M 截断 = 丢掉 (M − cap) 个样本的权重）。
// age 上限 30（= 规格 §5.2 的 `maxReservoirAge` 默认）。它管的是"整条链冻在某个旧样本上"这种失效，
// 与 M 上限不重复（M 管权重、age 管血统）。上限逐像素取 `[15, 30)` 内的一档（§3.2 的
// `ageLimit`），避免一整片像素同时死出历史；🔴 **档位的随机数不吃 frameIndex**（2026-11-13
// 这一刀，理由见下面 `ageLimitAtPixel` 的函数头），所以这里只留基值一枚常量，档位由函数现算。
static const uint kMaxReservoirAge = 30u;

/// 逐像素年龄上限的**分层块边长**取 2 的几次幂（半分辨率纹素，边长 = 1 << 本值）。
/// 块内纹素数 = 边长² 同时就是档位的**槽数**，所以这一枚常数同时定了两件事：
/// 块有多大（"整片同时死"的上界）与每块把值域铺多匀（每块每档 ⌊槽数/档数⌋ 个纹素）。
/// 4 ⟹ 16×16 块 / 256 槽；3 ⟹ 8×8 块 / 64 槽（值域 15 档摊不匀到 ±17%），故取 4。
static const uint kAgeLimitTileBits = 4u;

// ── 时域候选图案与扫描次序（规格 §3.2 / §5.2；构造与选型理由 → `temporalDiscOffset` 函数头）─
/// 圆盘候选条数（不含「重投影点本身」与「本像素自己」这两条固定候选）。
static const uint kTemporalDiscSamples = 5u;

/// 单位圆盘到纹素的尺度，**半分辨率纹素**（1 = 2 个全分辨率像素）。
static const int kTemporalDiscRadius = 2;

/// 黄金角占一整圈的比例 = (3 − √5) / 2（= 0.38196601125010515 ⟹ 137.5077°）。
/// 相邻候选的方向差恒等于它：任意前缀都是圆周上分布最好的几条（低差异的 Kronecker 序列）。
static const float kGoldenTurn = 0.38196601125010515;

// 2π **不在这里另立一份**：吃的是本文件已经 `import` 的 `rtgi_hemi.slang::kTwoPi`
// （那里是实时链角度参数化的 2π，`cosineHemiDir` 用的就是它；再声明一份会被 slang 报
// ambiguous reference，而这正好挡住了"同一个数两处写"）。
// ⚠ 它与 `rtgi_units.slang` 那个「π 的唯一出处」无关：那是**测度 / BRDF** 的 π（链上只准
//   乘一次的地方），这里要的只是几何角度。

/// 一个"接收面"的最小描述：世界位置 + 法向 + 材质 + 线性视深。`valid = false` = 天空或越界。
struct TemporalSurface
{
    float3 pos;
    float3 nrm;
    RestirGiMaterial material;  ///< 该接收面的材质（相似度判据与 bias correction 的 target 用）
    float  viewDepth;  ///< view-space z（= `clip.w`，与 `prevViewProj * P` 的 `.w` 同测度）
    bool   valid;
};

/// 邻域搜索的产物：一条**候选**历史（还没做重加权与可见性）。
struct HistoryCandidate
{
    RestirGiReservoir r;       ///< 上一帧的 reservoir（已归一化的那份，`est.incidence` = **裸 L**）
    TemporalSurface   surface; ///< **上一帧**接收面（读自 G-buffer 历史，第 2.5 段）
    bool              sky;     ///< 被选样本是不是天空方向（元数据 `.z`）
};

TemporalSurface emptySurface()
{
    TemporalSurface s;
    s.pos = float3(0.0, 0.0, 0.0);
    s.nrm = float3(0.0, 0.0, 0.0);
    s.material = restirGiEmptyMaterial();
    s.viewDepth = 0.0;
    s.valid = false;
    return s;
}

bool inHalf(int2 hp)
{
    return hp.x >= 0 && hp.y >= 0 && uint(hp.x) < push.halfW && uint(hp.y) < push.halfH;
}

/// 半分辨率像素 → 它代表的**当前帧**表面（取块左上那个全分辨率纹素，口径逐字同 init/trace）。
/// 🔴 第 2.5 段起本函数**只用于当前像素自己**（`cur0`）。上一帧的表面一律走
///   `historySurfaceAt`——第 2 段那版拿本函数在重投影像素处近似"上一帧表面"，
///   静止场景下拿到的是同一块表面的另一个点，判据因此永远通过（读数 → 文件头）。
TemporalSurface currentSurfaceAt(int2 hp)
{
    if (!inHalf(hp))
        return emptySurface();
    const int2 gpix = rtgiSignalFullPix(hp);  // 信号格 → 渲染格：取块左上渲染纹素（倍数的唯一来源 = rtgi_signal_grid.slang）
    const float d = g_depth.Load(int3(gpix, 0));
    if (d >= kFarDepth)
        return emptySurface();  // 天空：没有"接收面"这个量
    const float2 uv = (float2(gpix) + 0.5) / float2(float(push.fullW), float(push.fullH));
    TemporalSurface s;
    s.pos = worldFromDepth(uv, d);
    s.nrm = octDecode(g_normal.Load(int3(gpix, 0)).xy);
    // 材质与 P/N 取**同一个全分辨率纹素**（块左上），口径逐字同 init 的 13/14。
    const uint objectIndex = uint(g_position.Load(int3(gpix, 0)).w + 0.5);
    s.material = restirGiMakeMaterial(surfaceMaterialFromExt(
        g_albedo.Load(int3(gpix, 0)).rgb,
        g_metalrough.Load(int3(gpix, 0)),
        readSurfaceMaterialExt(objectIndex)));
    s.viewDepth = sceneViewDepth(s.pos);
    s.valid = true;
    return s;
}

/// 当前深度处**一个半分辨率纹素**的世界尺寸（= 2·z/f，各向同性近似，见上面阈值推导）。
/// 用相邻全分辨率纹素在同一深度上的世界位移现算，不新增 binding / 焦距常量：
/// uv 平移 1/fullW ↔ 世界 z/f，半分辨率 = 2 全像素 ⟹ 乘 2。任何分辨率/FOV 下自动正确，
/// 且抖动只是投影的平移、不影响这个差分的尺度。
float halfResTexelWorld(float2 uv, float depth, float3 P)
{
    const float3 Px = worldFromDepth(uv + float2(1.0 / float(push.fullW), 0.0), depth);
    return 2.0 * length(Px - P);
}

/// 半分辨率像素 → **上一帧**的 primary 接收面（读第 2.5 段那三张 history 图）。
///
/// 有效性由 `restirGiUnpackSurface` 判（三张图各自的 `.w` 都算，任一不过就当没有表面）——
/// 三条 commit blit 是独立拷贝，换代那一帧可能一张新一张旧。
/// ⚠ 越界返回 invalid：屏幕外的历史不存在，这不是"匹配失败"而是"没有可比的对象"，
///   让调用点把它与相似度失败分开计（机制自证要报的就是这两个数）。
TemporalSurface historySurfaceAt(int2 hp)
{
    if (!inHalf(hp))
        return emptySurface();
    const RestirGiSurface g = restirGiUnpackSurface(
        g_histSurfPos.Load(int3(hp, 0)), g_histSurfNrm.Load(int3(hp, 0)),
        g_histSurfMat.Load(int3(hp, 0)), g_histSurfMat2.Load(int3(hp, 0)));
    TemporalSurface s;
    s.pos = g.pos;
    s.nrm = g.nrm;
    s.material = g.material;
    s.viewDepth = g.viewDepth;
    s.valid = g.valid;
    return s;
}

/// 当前帧世界点 → 上一帧的落点，**连同两条可用性判点**。
///
/// 为什么要连落点一起返回两条判点、而不是一个 `inBounds` 布尔：出画有两种，处置不同
/// （旧版一种判点管两种情况，于是"投到画面外"与"在上一帧相机背后"走的是同一条支路，
/// 而后者连**几何判据的参考量**都没有 —— 见 `depthRefUsable` 那条）。
/// y 翻转与"写成 `0.5 + ndc.y*0.5` 只会让历史上下颠倒、静止机位看着仍收敛"那条教训
/// 重投影段与已退役的旧 temporal 同源（那里有变异自检读数当证据），不重述。
struct Reprojection
{
    int2  texel;          ///< 上一帧的半分辨率纹素（`neighborhoodUsable` 为假时是画外的无意义下标）
    float2 prevUv;        ///< 上一帧的归一化屏幕坐标（逐像素运动窗用；与 texel 同一路投影）
    float prevViewDepth;  ///< 规格 §3.2 的 `expectedPrevViewDepth` = `prevViewProj · P` 的 `.w`
                          ///  （= 本点在**上一帧**的线性视深，与历史图里的 `sceneViewDepth` 同测度）
    bool  neighborhoodUsable;  ///< 落在画面内 ⟹ 可以拿 `texel` 当圆心展开邻域
    bool  depthRefUsable;      ///< `.w > 0` ⟹ `prevViewDepth` 是一个**有意义的**视深，
                               ///  几何判据可比（`.w ≤ 0` = 点在上一帧相机背后 ⟹ 没有任何
                               ///  一块历史能说"它就是我现在这个点"，本像素整帧不用历史）
};

Reprojection reprojectToHalf(float3 worldPos)
{
    // 🔴 worldPos = 渲染空间的当前接收面点（cur0.pos，见 `acceptHistory` 那条）：先乘
    //   `readTaaMotion()`（ΔO 跳变 + 场景自旋的复合）投到上一帧渲染空间，再投 prevViewProj，
    //   口径才同 `taa.frag` / `velocity.frag` 那一族消费点。天空 / 无效由调用方 `cur0.valid`
    //   早退挡掉，这里不必再判。
    const ObjectMatrix prevViewProj = readTaaPrevViewProj();
    const ObjectMatrix motion = readTaaMotion();
    const float4 prevClip = prevClipFromWorld(
        reprojectionMatrix(prevViewProj.c0, prevViewProj.c1, prevViewProj.c2, prevViewProj.c3),
        reprojectionMatrix(motion.c0, motion.c1, motion.c2, motion.c3), worldPos);
    // y 翻转：`worldFromDepth` 的正向是 ndc.y = 1 − uv·2，逆向即 uv = 0.5 − ndc·0.5。
    const float2 prevUv = reprojectionUv(prevClip);
    Reprojection r;
    r.prevViewDepth = prevViewDepth(prevClip);
    r.prevUv = prevUv;
    r.depthRefUsable = depthRefUsable(prevClip);
    r.neighborhoodUsable = r.depthRefUsable && prevUvInFrame(prevUv);
    // floor 而不是 round：半像素 h 的代表纹素是全像素 2h，其 uv 中心 = (h + 0.25)/halfW，
    // floor(uv·halfW) 恰好回到 h（round 会在 h 与 h+1 的边界上偏一格）。
    r.texel = int2(prevUv * float2(float(push.halfW), float(push.halfH)));
    return r;
}

/// 第 k 条（k = 1..`kTemporalDiscSamples`）圆盘候选的**纹素偏移**（半分辨率单位）。
///
/// ## 构造（规格 §3.2；低差异序列 → 单位圆盘 → 就近落到纹素，**不做整数量化**）
/// ```
/// r_k = R · sqrt((k − 0.5) / N)              // 第 k 个**等面积**环带的中位半径
/// θ_k = 2π · frac(φ + k · (3−√5)/2)          // 黄金角推进 + 每像素每帧随机相位
/// off = round(r_k · (cos θ_k, sin θ_k))
/// ```
/// 三条性质就是它替掉「8 项 3×3 环表 + 环形轮转」的理由（每一条都可核对，不是风格偏好）：
///  ① **半径随 k 单调不减**（`sqrt` 单调）⟹ 配上"首条命中即停"，选到的是**最近的**可用历史。
///    环表做不到：它的半径序列是「四个角(√2) 在前、四条边(1) 在后」，实测 8 个起点里有
///    **1 个**（`startIdx = 7`）扫到的连续 4 项**全是 √2**，一条距离 1 的边中点都不试 ——
///    静止机位下无所谓（第一条就中），运动时它就是"能用的历史在眼前却不去拿"那一格。
///  ② **各向同性**：黄金角是圆周上"最无理"的推进量，任意前缀的角分布都是最好的那一档；
///    每像素再叠一个随机相位去相关。环表的盲区是结构性的：一个像素每帧只吃 8 项里连续的
///    4 项，**哪 4 项**由 `startIdx` 决定，同一相位的整片像素共享同一组盲区。
///  ③ **按面积均匀**：`sqrt` 让每条候选代表圆盘上等面积的一块环带，而不是整张贴在半径 1
///    的格点上（半径 1 的圆盘在纹素网格里只有 8 个落点，低差异序列根本没有展开的余地）。
///
/// 🔴 分量**不经过任何整数量化**：`r_k` / `θ_k` 全程 float，只有"落到纹素下标"这一步要取整。
///   取整口径是**就近**（`round`，.5 远离零）而不是空间那条的**向零截断**（`int2()`，规格 §2.7
///   明令那一处不许改）：半径 32 时两者只差 1 个像素、不影响任何判据；半径 2 时截断会毁掉
///   **对称性** —— `int2(−1.4) = −1` 而 `int2(+1.4) = +1`，于是"取到 −2"要求分量 ≤ −1.5
///   （圆盘上够得着），而"取到 +2"要求分量 ≥ +1.5（`r_k < 2`，永远够不着）⟹ 整张图案
///   系统性朝右上偏。就近取整没有这个偏置。
/// @return `(0,0)` = 最内环的那条舍回圆心（= 候选 0 已经试过的那个纹素），调用点直接跳过。
///         实测 N=5 / R=2 下这种退化占全部候选的 **3.217%**、候选之间互撞 **0%**、
///         可达落点 **21** 个纹素（旧图案恒为 8 个）；三条期望值都由
///         `tests/test_restir_gi.cppm` 的「时域圆盘图案」用例钉住（独立镜像 + 相位扫描）。
int2 temporalDiscOffset(float phase, uint k)
{
    const float r = sqrt((float(k) - 0.5) / float(kTemporalDiscSamples))
        * float(kTemporalDiscRadius);
    const float turns = frac(phase + float(k) * kGoldenTurn);
    return int2(round(float2(cos(turns * kTwoPi), sin(turns * kTwoPi)) * r));
}

// ## 年龄上限：逐像素固定，**不吃帧号**（2026-11-13 第四阶段 W6）
//
// 旧口径 `ageLimit = 30·(0.5 + 0.5·u)`，u 每帧每像素各掷一次 ⟹ **同一条链的上限逐帧变**：
// 一条年龄 20 的历史这一帧被收、下一帧被丢，而这两帧之间画面什么都没变 —— 丢历史这个动作
// 本身成了抖动源（本 pass 下游是 à-trous + 上采样，链上**没有**时域平滑去摊它）。
// 这条随机门**不在**规格 §8 那张"设计自带缺陷"表里 —— 它不是算法自带的，是我们自己多加的
// 第二个时域随机源（第一个是"选中哪一条"，那是 RIS 无偏性的定义性要求，删不掉，也不是本轮
// 的对象）。症状与 §8 第 6 行"概率性亮一帧又消失"同一类，但根因不同：那行是**采样**方差，
// 这条是**判决**方差 —— 采样方差无解，判决方差可以搬走。
// 所以改成：**档位是像素的属性**（跨帧固定），随机性只留一个用途 —— 让不同像素断开历史的
// 时刻互相错峰，别在一帧里同步断。"什么时候断"这件事从此只由链自身的年龄决定。
//
// **档数与值域一字不改**（15 档、[15, 30)，与旧口径同一个整数集合）；均值 21.97 vs 旧 22.01、
// 每档占比 6.64..7.03% vs 旧的 6.60..6.74% —— 这零点几档的差别**不是**刻意调参，而是"把 256
// 个槽摊到 15 档"在有限网格上的必然结果（有的档摊 17 槽、有的 16 槽），如实记在这里。
// 本轮只问"重掷 vs 固定"，把值域一起改了就没法把读数变化归到哪一个因子上（§10.2 明令不动数值）。
// 换掉的只是抽样方式：由「每帧白噪声」换成「逐像素分层置换」——**理由不是好看**，是旧的
// 白噪声在同一条链上每帧重抽 ⟹ 分布只需整体均匀；换成固定映射后，**每个像素只抽一次**，
// 于是"局部必须铺满各档"从可忽略升格成硬要求（否则一片像素共享同一个短上限，一起死）。
// 实测（交付档半分辨率 640×360 全域，脚本与全部读数 → `git:docs/restir_cleanroom_plan.md`
// §10.9）：每个 16×16 块内 256 个槽两两不同（双射）、15 档全齐（880/880 块）；任一 2×2 子块
// 的 4 个像素必落 4 个不同四分位（57 600/57 600 = 100.000%，硬保证）；相邻同值率 0.403%/0.432%
// （旧口径同一帧是 6.588%/6.583%）；同值最大连通块 3 个纹素（旧口径 9）——"一整片同时死出
// 历史"的上界从 9 个纹素压到 3 个。
// ⚠ **刻意不选**「按块连成片」的形态：块内共享上限 = 一块像素在同一帧一起扔历史，那正是
//   本条机制要防的同步断链；要的是"任何一小片里各档都有"，而这一条只有分层给得起。
// ⚠ 一条没验的：跨帧固定 ⟹ 一条冻结链的重置从"随机时刻"变成"该像素的固定周期"（上限+1
//   帧）。周期信号比随机信号更显眼是通识，但本量具分不出这个差别（读数 → §10.9）。
//
// 构造与全部性质断言 → 函数头与 `tests/test_restir_gi.cppm` 的「时域年龄上限」用例；
// 跨帧稳定性**只有**源树锚点钉得住（镜像没有帧参数，它测不出有人把帧号接回来）。

/// 低 `bits` 位**反序**（更高位丢弃）。纯整数 ⟹ 逐位确定（跨驱动/跨机器同值）。
uint reverseBits(uint value, uint bits)
{
    uint r = 0u;
    for (uint i = 0u; i < bits; ++i)
    {
        r = (r << 1u) | (value & 1u);
        value >>= 1u;
    }
    return r;
}

/// 二维 Morton 交织：`x` 的位落**偶数位**、`y` 的位落**奇数位**（各取低 `bits` 位 ⟹ 2·bits 位）。
uint mortonInterleave(uint x, uint y, uint bits)
{
    uint m = 0u;
    for (uint i = 0u; i < bits; ++i)
        m |= (((x >> i) & 1u) << (2u * i)) | (((y >> i) & 1u) << (2u * i + 1u));
    return m;
}

/// 本像素的**年龄上限**（规格 §3.2 的 `ageLimit`；为什么是这个形状 → 上面「年龄上限」那一整段）。
///
/// ```
/// slot  = 位反序( Morton( 块内下标 ) )                        // 二维 (0,2) 数字网
/// limit = kMaxReservoirAge/2 + (slot + 块级循环平移)·(kMaxReservoirAge/2) / 槽数
/// ```
/// 三条性质，前两条各对应一个**实测挡回来的失败形态**（数值 → §10.9）：
///  ① **任一对齐 2^k × 2^k 块（k ≤ 块位宽）里的 4^k 个槽恰好把 [0,1) 等分成 4^k 份**
///     ⟹ 2×2 内四点必落四个不同四分位、相邻像素不同档。这是"分层"而不是"碰巧均匀"：
///     白噪声要靠样本多才均匀，数字网在 4 个像素上就均匀。
///  ② **各向同性**靠 Morton 交织拿到：直接写 `(位反序(x) << bits | 位反序(y))`（Hammersley
///     拼法）水平相邻同值率也只有 0.4%，但垂直相邻的差别全落在码的**低位**、跨不过档位边界
///     ⟹ 实测垂直同值率 **52.9%** = 一整片等高线。交织把两个轴的位**交替**塞进高位，
///     两个方向的相邻才都翻档。
///  ③ **块级循环平移**：数字网只保证**对齐**块的分层，滑窗跨块边界时同档可以连成一条线；
///     每个块加一个自己的平移量把它错开。平移是"常数 + 模加" ⟹ **不破坏** ① 的双射与
///     四分位性质（模加是集合上的置换），只把块与块之间的相关性打掉。
uint ageLimitAtPixel(int2 hp)
{
    const uint2 u = uint2(hp);
    const uint mask = (1u << kAgeLimitTileBits) - 1u;           // 块内下标掩码（16 ⟹ 0xF）
    const uint slots = (mask + 1u) * (mask + 1u);               // 每块槽数 = 2^(2·bits) = 256
    const uint net = reverseBits(mortonInterleave(u.x & mask, u.y & mask, kAgeLimitTileBits),
                                 2u * kAgeLimitTileBits);
    const uint tilesX = (push.halfW + mask) >> kAgeLimitTileBits;
    const uint2 tile = u >> kAgeLimitTileBits;
    // 块级平移的哈希流乘 19 加 5：与 init（乘 K、+2）、temporal 图案（乘 3 加 7）、spatial
    //（乘 5 加 13）都不撞；旧的 age 那一路（乘 7 加 3、加帧号）本轮整条退役。输入是**块号**
    //（交付档 40×23 = 920 个）而不是像素号 ⟹ 与逐像素那三路本来就没有对应关系，乘数只是再隔一层。
    const uint shift = hashU((tile.y * tilesX + tile.x) * 19u + 5u) & (slots - 1u);
    const uint span = kMaxReservoirAge / 2u;                    // 档数 15（上限取 [15, 30)）
    return span + ((net + shift) & (slots - 1u)) * span / slots;
}

/// 一条候选位置的全部判据（四道，顺序 = 便宜的在前）：上一帧**有**表面 → 重投影遮挡校验
/// （法向 + 线性视深）→ 材质相似 → 历史 reservoir 非空。全过才算"可用历史"。
///
/// 🔴 写成一个函数、且**所有**候选都走它，是这一版的结构要求：旧版在同一段里有一份
///   `isFallback` 的语义分叉（零运动那条跳过前两道判据），而"哪条候选可以不过几何判据"
///   正是最容易在改动里被悄悄改宽的那一格。判据现在只有一条路径，没有旁路可言。
/// 深度项的口径 = 规格 §3.2 的线性视深相对差：左边是 `expectedPrevViewDepth`（当前世界点经
/// 上一帧矩阵投出的 clip.w），右边是历史图里存的上一帧 `sceneViewDepth`；两者同测度，直接比。
bool temporalHistoryCandidate(int2 hp, const TemporalSurface cur,
    const MaterialCompatibility curKey, float expectedPrevViewDepth, float samePointTol,
    out HistoryCandidate hc)
{
    // 🔴 第 2.5 段的核心一行：这里读的是**上一帧**的 G-buffer，不再是当前帧的。
    // 于是这条相似度判据从"重投影落点是不是同一块表面"（永远真）变成了规格 §3.2 的
    // **重投影遮挡校验**：上一帧那个屏幕位置上的表面，是不是就是我现在这个点。
    // 去遮挡处上一帧那里是**前面的遮挡物** ⟹ 视深差得远 ⟹ 拒。
    const TemporalSurface s = historySurfaceAt(hp);
    if (!s.valid)
        return false;
    // 债-216：先比世界点，再走原三道。cur.pos 是当前帧渲染空间，s.pos 是上一帧渲染空间；
    // readTaaMotion() 把前者搬进后者的空间（scene_data.cppm:396，与 reprojectToHalf 同款），
    // 于是静止/推拉/场景自旋下"同一表面"两位置都该落进 1 texel 的半分辨率足迹。
    const ObjectMatrix motion = readTaaMotion();
    const float3 curPrev = prevWorldPos(
        reprojectionMatrix(motion.c0, motion.c1, motion.c2, motion.c3), cur.pos);
    const float3 dP = worldPointDelta(s.pos, curPrev);
    if (dot(dP, dP) > samePointTol * samePointTol)
        return false;
    if (!restirGiSameReceiverSurface(cur.nrm, s.nrm, expectedPrevViewDepth, s.viewDepth,
           kNormalThreshold, kDepthThreshold))
        return false;
    // 材质相似（规格 §2.8 的三条阈值）：temporal 在 normal/depth 之外**还比材质**。
    // 材质不是"零运动就当然相同"的量（相机不动而材质编辑/延迟着色抖动都会让它变），
    // 所以它对**每一条**候选都要判，包括"本像素自己"那条。
    const MaterialCompatibility histKey = restirGiMaterialCompatibilityOf(s.material);
    if (!restirGiSameMaterial(curKey, histKey))
        return false;
    // 历史 reservoir 有效性（候选数 != 0）。
    const RestirGiReservoir h = restirGiUnpack(g_hist0.Load(int3(hp, 0)),
        g_hist1.Load(int3(hp, 0)), g_hist2.Load(int3(hp, 0)));
    if (!restirGiIsValid(h))
        return false;
    hc.r = h;
    hc.surface = s;
    hc.sky = restirGiUnpackSkyFlag(g_histMeta.Load(int3(hp, 0)));
    // 🔴 这里**不再**读元数据 `.y` 当 `q_old`、也不再拿它做掠射拒绝：B′ 的 radiance 是裸 L，
    //   `q_new/q_old` 的分母已经烘在 `hc.r.est.weight` 里（文件头单位推导那条）。
    //   ⚠ **行为差异**：旧版会把"上一帧那个面恰好切向（q_old < 1e-3）"的历史直接拒掉，
    //   现在不拒。那是比值式重加权的**护栏**而不是算法判据（规格 §3.2 没有这一条），
    //   删掉它 ⟹ 掠射像素的历史接受率上升；常数场景的均值判据不受影响。
    return true;
}

/// 第一步：按**由近及远**的次序试候选位置，返回**第一条**通过全部判据的历史（规格 §3.2 的搜索段）。
///
/// 候选次序（本仓自定，构造见 `temporalDiscOffset`）：
///  ```
///  0        reproj.texel            重投影点本身（最大似然位置，永远第一个试）
///  1..N     reproj.texel + 圆盘偏移  半径单调不减 ⟹ 首条命中 = 最近命中
///  最后     curHalf                  本像素自己的上一帧（零运动位置），只在前面全灭时才试
///  ```
/// 🔴 **保留"首条命中即停"，但把图案排成由近及远**，两件事合起来才是这条规则的意义：
///  - 为什么必须停在第一条：一次时域合并只能并**一条**历史（规格 §3.2 的算式里历史侧只有
///    一次 `Combine`，没有跨候选的 MIS），所以"扫完 N 条再挑一条"要么退化回"挑了哪条由
///    一个没定义的规则决定"，要么得先补一条 MIS。
///  - 那"挑哪条"就完全由**次序**决定 ⟹ 次序必须是有理由的次序，而不是轮转出来的随机次序。
///    由近及远 ⟹ 拿到的是重投影误差最小的那块历史；旧的环表次序把 √2 排在 1 前面，
///    等于系统性优先接受更远的表面。
///  - 代价（本 pass **Basic 档一根射线都不追**，所以代价只有纹理 Load）：最坏探测次数
///    旧 6（中心 + 4 邻域 + fallback）→ 新 7（中心 + 5 圆盘 + 零运动），最多多 **7 次
///    Load**，而多出来的那一条只会在"其它全灭"的像素上跑到；静止机位下中心第一条就中，
///    两侧都是 1 次探测（`temporalHistoryCandidate` 一次 = 7 次 Load，与旧版同形）。
/// @param reproj 重投影结果。`neighborhoodUsable` 为假时圆心不可用 ⟹ 只走"零运动位置"那条；
///               `depthRefUsable` 为假时连视深参考都没有 ⟹ 一条都不试（见 `Reprojection`）。
/// @param phase  本像素本帧的圆盘相位 ∈ [0,1)（Cranley–Patterson 平移，随机源见调用点）
bool gatherHistory(int2 curHalf, const Reprojection reproj, float phase,
    const TemporalSurface cur, float samePointTol, out HistoryCandidate hc)
{
    if (!reproj.depthRefUsable)
        return false;
    // 当前面的材质键只算一次（所有候选共用；旧版在循环里逐候选重复折一次）。
    const MaterialCompatibility curKey = restirGiMaterialCompatibilityOf(cur.material);
    if (reproj.neighborhoodUsable)
    {
        if (temporalHistoryCandidate(reproj.texel, cur, curKey, reproj.prevViewDepth,
                samePointTol, hc))
            return true;
        for (uint k = 1u; k <= kTemporalDiscSamples; ++k)
        {
            const int2 off = temporalDiscOffset(phase, k);
            // 最内环舍回圆心：那条纹素上一发刚试过，判据是纯函数 ⟹ 答案必然一样，不重复探测。
            if (off.x == 0 && off.y == 0)
                continue;
            // 邻域可以投到画外：不必在这里判，`historySurfaceAt` 对画外纹素返回 invalid。
            if (temporalHistoryCandidate(reproj.texel + off, cur, curKey,
                    reproj.prevViewDepth, samePointTol, hc))
                return true;
        }
    }
    // 最后一条候选：**本像素自己**的上一帧（零运动位置）。它与圆心重合时（静止机位下恒重合）
    // 已经在第一轮试过并被判据拒过，判据确定 ⟹ 不再重复探测。
    if (!all(curHalf == reproj.texel))
        return temporalHistoryCandidate(curHalf, cur, curKey, reproj.prevViewDepth,
            samePointTol, hc);
    return false;
}

/// 第二步：把历史样本搬到当前接收面，并过三道合法性判点（顺序 = 便宜的在前）。
///
///  ① Jacobian 合法性（**两条失配轴各自判界**：距离比 > 9 倍或朝向比 > 9 倍 ⟹ 丢弃；各自
///     钳到 `[1/3, 3]`，规格 §3.2）—— 距离差太多 = 大概率不是同一个表面，朝向差太多 = 掠射处
///     测度比发散，两种病各自的界；钳制会把鬼影硬接进来，所以超界是**丢**而不是钳。
///  ② M 截断 + age++ + 年龄上限（顺序按规格 §3.2：先截 M、再 `age += 1`、再判 `ageLimit`）。
///  ③ `est.weight *= J`（副作用写回 `hc.r`）。🔴 **不动 `est.incidence`**（规格 §2.1 的
///     `radiance`）：B′ 存裸 L，它是**样本的
///     属性**，换接收面不需要改写。旧写法在这里做 `f_new = f_old·q_new/q_old`，与 J 是
///     "乘在一起的一对"（文件头推论 ②）；B′ 里那一对的 q 半边改由 `restirGiTargetPdf`
///     在当前接收面上现算，所以这一句只剩 J 一个因子，**不是漏掉了另一半**。
///  ④ **不追样本可见性**（Basic 模式）：最终可见性在 resolve 对选中的那一条追一根。
/// @param historyWindow M 上限（`push.historyWindow` = 配置 `rtgi.restir_history`，0..20）。
///        🔴 它是**形参**而不是文件级常量：本文件曾经写着 `static const uint kMaxHistoryLength
///        = 20u`，那与配置是两份真相（配置改 0、这里还是 20）。0 = 历史权重归零 = k4n 透传。
/// @param ageLimit     本像素的 age 上限（`ageLimitAtPixel` 现算，跨帧固定；规格 §3.2.3）。
/// @return false = 这条历史不能用（本帧只用初始 reservoir）
bool acceptHistory(inout HistoryCandidate hc, const TemporalSurface cur, uint historyWindow,
    uint ageLimit)
{
    // ① Jacobian（两条失配轴：距离比 / 朝向比，各自的界见 `restir_gi.slang` 那四枚常量）。
    // 样本 `hc.r.hit.point` 住 RT 空间（TLAS 命中点跨帧冻结）；当前接收面住本帧渲染空间（直接
    // 过 sceneToRtSpace），历史接收面住**上一帧**渲染空间 ⟹ 先用 prevSceneToScene 搬回本帧
    // 再进 sceneToRtSpace（债-210 管当前帧平移；债-211 管历史点的原点跨帧差）。
    // ⚠ 重投影（reprojectToHalf）仍吃渲染空间 cur0.pos，两件事互不混。
    const float3 prevReceiverPos = prevSceneToScene(hc.surface.pos);
    RestirGiJacobian j = restirGiJacobian(sceneToRtSpace(cur.pos),
        sceneToRtSpace(prevReceiverPos), hc.r.hit.point, hc.r.hit.facing);
    if (!restirGiKeepJacobian(j))
        return false;
    // ② M 截断 + 变老。窗长 0 ⟹ M 归零 ⟹ `risWeight = t̂·weight·0 = 0` ⟹ 历史**权重**为 0
    // （它仍然"被接受"，探针的 `.w` 五分类照旧记接受，但输出里不占分量 —— 两条量法在 0 这一档
    // 必然分开，那不是自检失败，见 `build/kdx/restir_gi/pareto/pareto.md` 的口径注）。
    hc.r.est.pooled = min(hc.r.est.pooled, historyWindow);
    ++hc.r.est.tenure;
    if (hc.r.est.tenure > ageLimit)
        return false;
    // ③ 不做样本可见性（Basic 模式，规格 §3.2 / §4.2 同）：可见性由 resolve 对**被选中**的那一条
    //    追一根。这里再追一根 = 规格 Basic 档之外的 visibility reuse，会把邻居/历史按"当前面
    //    可见"预筛，既多花射线，又在表面边界处引入 Basic 档没有的偏置。
    hc.r.est.weight *= j.value;
    return true;
}

/// 时域合并的产物 = 四条输出面要写的两个东西（reservoir 三张 + 元数据一张）。
/// 存在理由：`temporalResample` 有多条早退（天空 / 空 reservoir / 拿不到当前表面）且每条都要
/// 写满四张图，把"这一个像素要落盘的东西"打包成一个返回值，`main` 就只有一条写路径
/// （不会再出现"某条分支忘了写某张图 ⟹ resolve 解出未初始化的 texel"那种静默错）。
struct TemporalResult
{
    RestirGiReservoir r;
    float4 meta;
};

/// 本像素的 temporal resampling（规格 §3.2；主体是从原来的 `main` 原样挪出来的，只是不再落盘）。
TemporalResult temporalResample(uint3 tid)
{
    const int2 px = int2(tid.xy);
    const uint pixelIndex = tid.y * push.halfW + tid.x;
    const float4 curMeta = g_curMeta.Load(int3(px, 0));
    const RestirGiReservoir cur = restirGiUnpack(
        g_cur0.Load(int3(px, 0)), g_cur1.Load(int3(px, 0)), g_cur2.Load(int3(px, 0)));

    // 天空 / 空 reservoir / 拿不到当前表面：**原样透传**四条输出（不写垃圾、也不清零）。
    // 🔴 必须写：`restir_resolve` 无条件读这四张图，未初始化 texel 会解出一个 M != 0 的
    // "有效" reservoir（那正是第 1 段文件头记的"某些像素随机亮一块、重启就换位置"的形态）。
    // 透传而不是写空：init 已经按同一判据写过空 reservoir，这里再写一遍是重复裁决。
    // 第三条判据（当前表面拿不到 = 深度天空而 init 给了有效 reservoir）不该发生（两边同
    // kFarDepth 同纹素），真发生了症状是"这一像素没有历史"，而不是垃圾。
    const TemporalSurface cur0 = currentSurfaceAt(px);
    if (!restirGiIsValid(cur) || !cur0.valid)
    {
        TemporalResult t;
        t.r = cur;
        t.meta = curMeta;
        return t;
    }

    // ── 当前接收面的视线方向（fresh / 历史合并两条 target 共用）────────────────────────────
    // 材质来自 `cur0.material`（`currentSurfaceAt` 已在**同一个**全分辨率纹素上构造好，
    // 口径逐字同 `restir_init`）。
    // ⚠ basic bias correction 的 `temporalP` 是**例外**：它按规格 §3.2 吃**历史接收面**的材质与 V，
    //   见第三步那段（2026-11-12 起历史材质 G-buffer 存在了，这条偏离已补）。
    const float3 viewDir = normalize(readSceneEyePos() - cur0.pos);

    // ── 第一步：把本帧的初始 reservoir 放进输出（random = 0.5，规格 §3.2 的
    //    「合并(out, cur, 0.5, …)」）──────────────
    // 被选样本的两个属性必须**同行更新**（target / sky），理由见 init 里那条同型注释。
    // 🔴 B′ 起这里**不再有第三个"q̂"**：q 不跨帧存，target 每次在接收面上现算。
    RestirGiStream stream = {};
    bool selectedSky = restirGiUnpackSkyFlag(curMeta);
    // fresh 分支的 target：在**本像素这个接收面**上算（`cur` 是 init 刚写的、已归一化的
    // reservoir，它的 t̂ 也是同一个函数在同一个面 + 同一份材质上算的 ⟹ 两处**逐位相同**）。
    float selectedTargetPdf = restirGiTargetPdf(cur.hit.point, cur.est.incidence, cur.hit.facing,
        selectedSky, sceneToRtSpace(cur0.pos), cur0.nrm, viewDir, cur0.material);
    stream.PushNormalized(cur, selectedTargetPdf, 0.5);
    const uint freshM = cur.est.pooled;

    // ── 第二步：找历史、换算、合并 ────────────────────────────────────────────────────────
    bool found = false;
    bool selectedPrevious = false;
    uint histM = 0u;
    TemporalSurface hist = emptySurface();
    if (push.historyValid != 0u)
    {
        // 落点 + 视深参考 + 两条可用性判点**同源**（一次 `prevViewProj · P`）。规格 §3.2 的
        // `expectedPrevViewDepth` 就是投影的 w 行 = 本点在上一帧的线性视深，与历史图里的
        // `sceneViewDepth` 同测度；不要再改回“当前径向距离”或“当前视深直接比上一帧视深”
        //（后者在相机平移时会系统性误杀历史）。
        const Reprojection reproj = reprojectToHalf(cur0.pos);
        // 同一世界点容差 = 当前深度处一个半分辨率纹素的 kRestirHistorySamePointTexels 倍。
        // uv/深度取当前像素的块左上全分辨率纹素（与 currentSurfaceAt / init 逐字同口径）。
        const int2 curGpix = rtgiSignalFullPix(px);
        const float2 curUv = (float2(curGpix) + 0.5) / float2(float(push.fullW), float(push.fullH));
        const float samePointTol = kRestirHistorySamePointTexels
            * halfResTexelWorld(curUv, g_depth.Load(int3(curGpix, 0)), cur0.pos);
        // 圆盘图案的相位每帧每像素各自随机（整数哈希 ⟹ 逐位确定）。乘 3 加 7 是为了不撞 init 的
        // `pixelIndex*K + k`（方向）与 `+k+2`（选中）两路（撞流 = 候选图案与方向样本相关，
        // 症状是"某些像素的历史接受率异常高"，极难归因）。这条流旧版喂的是 8 项环表的起点
        //（`hashU(salt) & 7`），现在喂相位 ⟹ 取值域变宽（8 档 → 2^32 档），不需要新哈希流。
        const uint salt = pixelIndex * 3u + 7u + push.frameIndex * 11u;
        const float discPhase = u01(hashU(salt));
        // 年龄上限 = **本像素固定**的一档（不吃帧号；形状与理由 → 上面「年龄上限」那一整段与
        // `ageLimitAtPixel` 函数头）。旧写法在这里每帧重掷 `0.5..1 倍`，同一个哈希流（乘 7 加 3
        // 加帧号乘 13）本轮整条退役 —— 它不需要"另一路随机数"，需要的是"一个像素一个档"。
        const uint ageLimit = ageLimitAtPixel(px);
        HistoryCandidate hc;
        found = gatherHistory(px, reproj, discPhase, cur0, samePointTol, hc);
        // 本像素重投影位移（全分辨率像素）：**与 samePointTol 同一个 curUv**（块左上全
        // 分辨率纹素中心）。不要换半分辨率像素中心——cur0.pos 对应的是块左上点，两者差
        // ~0.5 全像素，静止机位会被误判成运动、静态锚当场漂（2026-11-24 实测）。
        const float pixelMotionPx = length((reproj.prevUv - curUv)
            * float2(float(push.fullW), float(push.fullH)));
        const float depthRel = viewDepthRel(reproj.prevViewDepth, cur0.viewDepth);
        const bool pixelMoving = pixelMotionPx >= kRestirPixelMotionWindowPx
            || depthRel >= kRestirPixelDepthRelWindow;
        const uint pixelWindow = pixelMoving
            ? min(push.historyWindow, kRestirPixelMotionWindow) : push.historyWindow;
        if (found)
            found = acceptHistory(hc, cur0, pixelWindow, ageLimit);
        if (found)
        {
            histM = hc.r.est.pooled;
            hist = hc.surface;
            // 历史样本在**当前**接收面上的 target（现算，🔴 不改写 `est.incidence`；材质也吃**当前**
            // 那份 `cur0.material`，理由见上面 `viewDir` 那段）。
            const float targetNew = restirGiTargetPdf(hc.r.hit.point, hc.r.est.incidence,
                hc.r.hit.facing, hc.sky, sceneToRtSpace(cur0.pos), cur0.nrm, viewDir,
                cur0.material);
            selectedPrevious = stream.PushNormalized(hc.r, targetNew, u01(hashU(salt + 6u)));
            if (selectedPrevious)
            {
                selectedTargetPdf = targetNew;
                selectedSky = hc.sky;
            }
        }
    }

    // ── 第三步：归一化（basic bias correction）────────────────────────────────────────────
    // 算式（规格 §3.2「归一化（basic bias correction，默认档）」）：`pi = t̂`、`piSum = t̂·K`；若历史可用则
    //   `temporalP = t(被选样本, 历史接收面)`  ← **直接在那个面上求值**，不是比值
    //   `pi = selectedPrevious ? temporalP : pi`、`piSum += temporalP · M_H`
    // 最后 `weightSum ·= pi / (piSum · t̂)`。
    // 🔴 **静态机位下它与 basic 档（`Close(1.0, t̂ · 候选数)`）代数等价**：那时历史接收面 == 当前接收面
    //   ⟹ temporalP = t̂
    //   ⟹ pi/piSum = t̂/(t̂·(K+M_H)·t̂) = 1/(t̂·(K+M_H))，与 basic 档同值。
    //   ⚠ "同值"是**实数域**的：两条算式的 float32 结合顺序不同，差一个舍入（相对 ~1e-7），
    //     所以测试写的是相对容差。这条等式是判据 1（静态不改均值）在 bias correction 这一侧
    //     的半边，`tests/test_restir_gi.cppm` 里有它的独立断言（含"运动下两支必须分开"的
    //     反向半边，那条才是 bias correction 真在承重的证据）。
    // ⚠ B′ 删掉了旧版那个 `selectedPdf > kMinBiasPdf` 的门槛：旧版要除 `q̂_cur`，掠射时那个除法
    //   本身会放大成火点，所以拿 1e-3 挡一下。现在 `temporalP` 是**一次求值**而不是一个比值，
    //   分母里没有 q ⟹ 没有可放大的东西，门槛连同它的"掠射时整段 bias correction 退回朴素"
    //   这个副作用一起消失（那是**行为差异**，见 gatherHistory 里同一条注）。
    float pi = selectedTargetPdf;
    float piSum = selectedTargetPdf * float(freshM);
    if (found)
    {
        // 🔴 **吃历史接收面**（规格 §3.2 的 `t(被选样本, 上一帧那个面)`）：
        //   材质 = `hist.material`（上一帧材质 G-buffer 解出来的），视线方向 = 从**历史点**指向
        //   相机 `normalize(eyePos - hist.pos)`。2026-11-12 之前历史 G-buffer 只有 position/normal，
        //   这一处被迫吃当前材质与当前 viewDir —— 那是"没有上一帧材质"的已知偏离，**已补**。
        //   静态机位下历史面 == 当前面，这一处与旧写法逐位等价（判据 1 覆盖的就是这一档）。
        // 历史接收面住上一帧渲染空间（债-211）：先搬回本帧渲染空间，视线方向与进 target 前
        // 的 sceneToRtSpace 才共用同一套空间口径。
        const float3 histScenePos = prevSceneToScene(hist.pos);
        const float3 histViewDir = normalize(readSceneEyePos() - histScenePos);
        const float temporalP = restirGiTargetPdf(stream.acc.hit.point, stream.acc.est.incidence,
            stream.acc.hit.facing, selectedSky, sceneToRtSpace(histScenePos), hist.nrm, histViewDir,
            hist.material);
        pi = selectedPrevious ? temporalP : pi;
        piSum += temporalP * float(histM);
    }
    stream.Close(pi, piSum * selectedTargetPdf);

    // 元数据：`.x` 方差**原样透传**本帧 init 的那一份（时域合并后的真实散布更小，透传是保守
    // 方向 = à-trous 敢多混；换成"时域方差"要 MIS，那是第 3 段的活）。这里必须用
    // `restirGiRetainMeta` 而不是 `restirGiPackMeta` —— 后者会再折一次亮度，每帧乘 0.2126。
    // `.z` = 被选样本的天空 flag（字段契约 → `restir_gi.slang`；`.y` 在 B′ 之后恒 0）。
    TemporalResult t;
    t.r = stream.acc;
    t.meta = restirGiRetainMeta(curMeta, selectedSky ? 1.0 : 0.0);
    return t;
}

[shader("compute")]
[numthreads(8, 8, 1)]  // 与图侧装饰器申报的 workgroup 逐字一致（同链 8×8）
void main(uint3 tid : SV_DispatchThreadID)
{
    // 边界：dispatch 组数按 ceil(half/8)，非整除时尾部线程越界。
    // ⚠ 越界**写** storage image 是内存破坏（VVL 未必抓到）⟹ 守卫必须在四条写之前。
    //   本 pass 没有 `groupshared`/barrier（沸腾过滤已删，见文件头），所以这里可以早退：
    //   没有"组内一致到达"要照顾，早退就是最便宜的形状。
    if (tid.x >= push.halfW || tid.y >= push.halfH)
        return;

    const int2 px = int2(tid.xy);
    const TemporalResult res = temporalResample(tid);
    g_out0[px] = restirGiPackPoint(res.r);
    g_out1[px] = restirGiPackFacing(res.r);
    g_out2[px] = restirGiPackIncidence(res.r);
    g_outMeta[px] = res.meta;
}
