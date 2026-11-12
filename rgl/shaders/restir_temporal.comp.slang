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
//   fresh（init 已 Finalize）：`weightSum = Σ(t_i/p_i)/(t̂·K)`，`t = lum(BRDF·L·cos)`
//     ⟹ 合并时 `risWeight = t̂ · weightSum · M = Σ_i t_i/p_i`  ← 含 BRDF，**与接收面有关**
//   历史（上帧已 Finalize）：`weightSum_H = Σ(t_i/p_i)/t̂_old`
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
//     ⟹ `temporalP = t̂` ⟹ `pi/piSum = 1/(t̂·(K+M_H))`，与朴素 Finalize **代数等价**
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
//  · 深度项 = 规格 §3.2 的**线性视深相对差**（实现 = `restirGiIsValidNeighbor`）。
//    本仓没有 motion 向量，但 `prevViewProj * P` 的 `.w` 就是规格式子里的
//    `expectedPrevViewDepth`；历史图里存的也是同一口径的 `view-space z`（`sceneViewDepth`）
//    ⟹ 两者直接比，不需要再合成 `motion.z`。静止机位下它与旧的世界距离判据都拒同样的遮挡物，
//    相机运动时则按规格只比深度方向、不再把横向位移算进深度差。
//
// ## 与规格的两处刻意偏离（其余逐条对齐）
//
//  ① **fallback 样本（零运动）保留，但它读的是本像素自己的历史**。规格 §3.2 里这条是给
//     "当前表面在上一帧不存在"（去遮挡）用的，且**跳过 normal/depth 相似度判据** —— 因为规格
//     有真上一帧 G-buffer 可验。本仓的 fallback 读的是本像素自己的历史 ⟹ 它在相机运动时会把
//     "这个像素之前那块表面的历史"接进来。⚠ 材质相似判据（`restirGiAreMaterialsSimilar`）
//     **不**随 fallback 跳过（规格同）：前一条跳过的是由运动向量解释的几何差，材质差不能这么解释。
//     ⚠ 实测它**今天一条都没接到**（fallback 占比 0.0%）：静止场景里重投影总能落在某块
//     有效表面上，5 邻域第一发就中 ⟹ 这条分支目前是死代码。它不是上面那条瞬态的原因
//     （消融实验里 cap=0 时它同样不工作，而瞬态消失了）。留着是因为删它等于改算法，
//     而真正的修法在 G-buffer 历史。
//  ② **ray-traced bias correction 未做**，本段只开 basic（规格 §5.2 的默认档）。
//     Basic **不追样本可见性**：最终可见性由 `restir_resolve` 对**被选中**的那一条追一根。
//     TLAS 绑定保留给 ray-traced 档（未开）。⚠ basic 只改归一化常数，不改"被选中的样本
//     来自哪个接收面"—— 这条偏置是规格 §8 第 3 行承认的缺陷，不是本实现的额外偏差；
//     该行同时列了三种档位的取舍（Basic / Pairwise / 追射线）。
//
// ## 沸腾过滤（boiling filter）：本 pass 的**最后一步**，在写四条输出之前
//
// 规格 §3.5 的组内判据，逐条对齐：
//  · **位置** = temporal resampling 之后、store 之前（规格 §3.5「位置」）。
//    本文件同一条位置 ⟹ 它清掉的是"本帧刚合并出来的那条亮样本"，而 spatial（若开）读到的
//    已经是清过的那份 —— 顺序反了就是把闪点先传播一轮再删。
//  · **默认档** = **启用** + `strength = 0.2` ⟹ 阈值 `10/0.2 − 9 =` **41 倍**
//    （规格 §5.2 的 `enableBoilingFilter` / `boilingFilterStrength`）。两枚值都走配置
//    （`rtgi.boiling_filter` / `rtgi.boiling_filter_strength`）经 push 进来，**shader 里不写默认值**
//    （与上面 `kMaxHistoryLength` 已删除同一条理由：写在这里就是两份真相）。
//  · **权重** `w = luminance(reservoir.radiance) · reservoir.weightSum`；**平均 = 组内非零权重的
//    平均**（分母 = 非零计数，🔴 不是线程数）。写成全组平均会让判据随"这一组里有多少天空像素"
//    松紧不同（天空恒 0，把分母摊薄 ⟹ 阈值降低 ⟹ 几何像素被误清），而规格 §3.5 明确分母是
//    非零计数。
//  · **处置** = 清空（`restirGiEmpty()`）+ 元数据清零；三张 reservoir 与元数据仍**每 texel 必写**
//    （`restir_resolve` 无条件读，未初始化 texel 会解出 M != 0 的"有效"reservoir）。
//  · **判据住在 `restir_gi.slang`**（`restirGiShouldBoil` / `restirGiBoilingWeight` 两条纯函数），
//    本文件只做组内归约那一半（要 `groupshared` 与 barrier）。拆开的理由、以及"我们和规格
//    到底差在哪"（答：**归约策略**不同，**集合**相同 —— 规格的 workgroup 也是 8×8 = 64，
//    两级归约只是中间层，§3.5 / §9 第 23 行）→ 那份文件的「沸腾过滤」段。
//
// 🔴 **早退与 barrier 的坑（本刀改掉的形态）**：原来 `main` 顶部是
// `if (tid.x >= halfW || tid.y >= halfH) return;`。workgroup 是 8×8，而半分辨率不是 8 的整除
// （1566/2 = 783 ⟹ 尾列线程越界）⟹ 尾线程早退、组内线程**不齐**，而 `groupshared` 的 barrier
// 要求全组一致到达（`ddgi_blend_distance` 那条"barrier 只在 border 分支里调 = 非一致执行"
// 是同一条纪律）。现在改成 `inBounds` 标志：越界线程照样过两条 barrier（权重写 0、
// 不参与判据、不写输出），只有 `inBounds` 线程执行原逻辑与最终写入。
// 门关（`boilingEnabled = 0`）时整段不进 ⟹ 连 barrier 都不发，算术与同步面与本刀之前逐位相同。
//
// ## 机制自证（任务书"如果历史长度仍然很高、拒绝率很低、瞬态不降，就是没咬住"）
//
// 三条读数都能从输出图直接取，不需要额外 pass：`restir_reservoir1.w` = 合并后的 **M**
// （历史被接受才会涨到 K+cap，恒等于 K = 一条历史都没接上）、`restir_reservoir2.w` = **age**
// （恒 0 = 同上）、可见性拒绝率要临时计数器（见任务报告的实现方式）。

import rtgi_hemi;   // hashU / u01（确定性随机数，与 init 同一个哈希、不同偏移，不撞流）
import restir_gi;   // reservoir 代数 + 三件时域 helper + 存储/元数据契约
import scene;       // worldFromDepth(22) / octDecode / readTaaPrevViewProj + mulM(30) / readSceneEyePos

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
    // ── 沸腾过滤（boiling filter，规格 §3.5；判据住在 `restir_gi.slang` 的两条纯函数）────────
    // 🔴 两枚都**追加在末尾**（第 9/10 格）：前八格偏移一格未动，`tests/test_compute_push_layout.cppm`
    //   里那组与 `RtgiTemporalPush` 的交叉断言、以及 `tMax == pad0` 那条全部照旧成立。
    //   插在中间会把 `historyWindow` 从 28 漂到 32，而 CPU 侧照抄的构造体不会报错 ——
    //   那正是本文件反复钉的那类静默错。
    // 🔴 **关的那条路是 `boilingEnabled = 0`**（配置 `rtgi.boiling_filter = false`），不是
    //   "把 strength 写成 0"：strength=0 被 `clamp(·, 1e-6, 1)` 兜住 ⟹ 阈值 1e7 倍 = 事实上
    //   不生效，但归约与两条 barrier 照跑（白付一次同步，且"关没关"在启动日志里说不清）。
    uint  boilingEnabled;   // 非 0 = 启用（规格 §5.2 默认启用）；0 = 整段不进，含两条 barrier
    float boilingStrength;  // 规格 §5.2 默认 0.2 ⟹ 阈值 41 倍
};

// ── 绑定面（避让 `scene.slang` 的 22 / 30 整段号）─────────────────────────────────────────
//   0  = depth（全分辨率）        1  = normal（全分辨率，oct）
//   2..5  = 本帧 init 的 reservoir 0/1/2 + 元数据
//   6..9  = **历史** reservoir 0/1/2 + 元数据（帧末 commit blit 写的上一帧 temporal 输出）
//   10..13 = RW 输出 reservoir 0/1/2 + 元数据
//   14 = TLAS（Basic 不用，ray-traced bias correction 预留）
//   15..16 = **历史** primary 接收面 pos/nrm（第 2.5 段）
//   17..18 = gbuffer_albedo / gbuffer_metalrough（target 的材质，2026-11-11 加）
//   19 = **历史** primary 接收面的材质（`(albedo.rgb, 12+12 bit packed metallic/roughness)`，
//        2026-11-12 加；通道契约 → `restir_gi.slang` 的「primary 接收面的三张图」段）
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
// 🔴 Basic 模式**不追样本可见性**（规格 §3.2 / §5.2 的 Basic 档）：最终
//    可见性由 `restir_resolve` 对**被选中**的那一条追一根。本绑定保留给 ray-traced bias
//    correction（规格 §5.2 的第三种档，未开；§9 第 6 行的架构约束），Basic 下 SPV 会把它当
//    未用资源。
[[vk::binding(14, 0)]] RaytracingAccelerationStructure g_tlas;
// ── 第 2.5 段：**上一帧的 primary 接收面**（init 的第 5/6/7 张输出，帧末三条 blit 提交）──
// 🔴 有了它，"上一帧那个屏幕位置是什么表面"才是**读**出来的而不是**近似**出来的：
//   `prevPrimaryPos`（Jacobian 的旧接收面）与相似度判据比的都是真正的上一帧表面。
//   通道契约 → `restir_gi.slang` 的「primary 接收面的三张图」段（读式 `restirGiUnpackSurface`）。
[[vk::binding(15, 0)]] Texture2D<float4> g_histSurfPos;
[[vk::binding(16, 0)]] Texture2D<float4> g_histSurfNrm;
// 上一帧接收面的材质：`(albedo.rgb, packed metal/rough)`。2026-11-12 起材质相似判据
// （规格 §3.2 的 temporal 在 normal/depth 之外还比材质）与 bias correction 的 `temporalP` 都吃它。
[[vk::binding(19, 0)]] Texture2D<float4> g_histSurfMat;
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
// `restirGiIsValidNeighbor`）。两枚都只住这里：spatial 通过共享 helper
// 吃同一套阈值语义，但各自保留自己的常量（规格两段默认值相同，改动时仍要分别确认）。
static const float kNormalThreshold = 0.6;
static const float kDepthThreshold = 0.1;

// ── 年龄上限（= 规格 §5.2 的 `maxReservoirAge`）──────────────────────────────────────────
// ⚠ 这里**没有** M 上限（maxHistoryLength）那枚常量：它是运行期值 `push.historyWindow`
//   （配置 `rtgi.restir_history`），理由见上面 push 结构里那条。窗长的物理含义照旧：
//   running average 的新样本权重 = K/(K+M_cap)，也是"复用有没有把历史无限攥着不放"的
//   机器上界，同时是**偏置的来源**（M 截断 = 丢掉 (M − cap) 个样本的权重）。
// age 上限 30（= 规格 §5.2 的 `maxReservoirAge` 默认）。它管的是"整条链冻在某个旧样本上"这种失效，
// 与 M 上限不重复（M 管权重、age 管血统）。规格每像素按 `0.5 + 0.5·u` 倍随机化（§3.2 的
// `ageLimit`），避免一整片像素同时死掉；随机化在 `main` 里做，不另立常量。
static const uint kMaxReservoirAge = 30u;

/// 邻域搜索的样本数（+ 1 条 fallback = 规格 §5.2「时域邻域样本数 5 (+1 fallback)」）。
static const uint kTemporalSampleCount = 5u;

// ── 沸腾过滤（boiling filter）的 workgroup 归约 ───────────────────────────────────────────
// 🔴 **判据本体不在这里**：`restir_gi.slang::restirGiShouldBoil` / `restirGiBoilingWeight`
//   两条纯函数（阈值算式 + 权重口径）。本文件只做"组内非零权重平均"那一半，因为它要
//   `groupshared` 与 barrier，属于**线程布局**而不是代数（拆开的完整理由 → 那份文件头）。
// 平均的集合 = **本 workgroup（8×8 = 64 线程）的非零权重**，与规格**同一条集合**
// （§3.5 / §9 第 23 行：规格的 wave + groupshared 两级只是中间层，最终归约的也是整个
//  workgroup 的非零权重平均；论证 → `restir_gi.slang` 那条 ①）。
static const uint kBoilingGroupSize = 8u;              // = [numthreads] 的 x/y，两处同值
static const uint kBoilingGroupThreads = 64u;          // = 8×8

groupshared float s_boilWeight[kBoilingGroupThreads];
groupshared float s_boilAverage;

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
    RestirGiReservoir r;       ///< 上一帧的 reservoir（已 Finalize 的那份，radiance = **裸 L**）
    TemporalSurface   surface; ///< **上一帧**接收面（读自 G-buffer 历史，第 2.5 段）
    bool              sky;     ///< 被选样本是不是天空方向（元数据 `.z`）
};

TemporalSurface emptySurface()
{
    TemporalSurface s;
    s.pos = float3(0.0, 0.0, 0.0);
    s.nrm = float3(0.0, 0.0, 0.0);
    s.material = restirGiMakeMaterial(float3(0.0, 0.0, 0.0), 0.0, 0.0);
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
    const int2 gpix = hp * 2;
    const float d = g_depth.Load(int3(gpix, 0));
    if (d >= kFarDepth)
        return emptySurface();  // 天空：没有"接收面"这个量
    const float2 uv = (float2(gpix) + 0.5) / float2(float(push.fullW), float(push.fullH));
    TemporalSurface s;
    s.pos = worldFromDepth(uv, d);
    s.nrm = octDecode(g_normal.Load(int3(gpix, 0)).xy);
    // 材质与 P/N 取**同一个全分辨率纹素**（块左上），口径逐字同 init 的 13/14。
    s.material = restirGiMakeMaterial(
        g_albedo.Load(int3(gpix, 0)).rgb,
        g_metalrough.Load(int3(gpix, 0)).r,   // .r = metallic
        g_metalrough.Load(int3(gpix, 0)).g);  // .g = roughness
    s.viewDepth = sceneViewDepth(s.pos);
    s.valid = true;
    return s;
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
        g_histSurfMat.Load(int3(hp, 0)));
    TemporalSurface s;
    s.pos = g.pos;
    s.nrm = g.nrm;
    s.material = g.material;
    s.viewDepth = g.viewDepth;
    s.valid = g.valid;
    return s;
}

/// 当前帧世界点 → 上一帧的**半分辨率**像素下标。
/// y 翻转与"写成 `0.5 + ndc.y*0.5` 只会让历史上下颠倒、静止机位看着仍收敛"那条教训
/// 逐字同 `rtgi_temporal.comp.slang` 的重投影段（那里有变异自检读数当证据），不重述。
/// @param inBounds 出画（w ≤ 0 或投到画面外）时 false ⟹ 只允许 fallback 那一支
int2 reprojectToHalf(float3 worldPos, out bool inBounds)
{
    const float4 prevClip = mulM(readTaaPrevViewProj(), float4(worldPos, 1.0));
    const float2 prevNdc = prevClip.xy / prevClip.w;
    // y 翻转：`worldFromDepth` 的正向是 ndc.y = 1 − uv·2，逆向即 uv = 0.5 − ndc·0.5。
    const float2 prevUv = float2(prevNdc.x * 0.5 + 0.5, 0.5 - prevNdc.y * 0.5);
    inBounds = prevClip.w > 0.0 && prevUv.x >= 0.0 && prevUv.x <= 1.0 && prevUv.y >= 0.0
        && prevUv.y <= 1.0;
    // floor 而不是 round：半像素 h 的代表纹素是全像素 2h，其 uv 中心 = (h + 0.25)/halfW，
    // floor(uv·halfW) 恰好回到 h（round 会在 h 与 h+1 的边界上偏一格）。
    return int2(prevUv * float2(float(push.halfW), float(push.halfH)));
}

/// 第一步：在重投影点附近找一条**表面匹配、reservoir 有效**的历史（= 规格 §3.2 的 5 邻域循环）。
///
/// @param inBounds 重投影是否在画面内。false = 当前表面在上一帧画外（≈ 去遮挡）⟹ 跳过 5 邻域、
///                 **只试 fallback**（本像素自己的历史），理由见文件头「两处刻意偏离 ①」。
/// @param expectedPrevViewDepth 规格 §3.2 的 `expectedPrevViewDepth`
///        （= 本像素世界点经上一帧矩阵投出的 `.w`；等价于 `viewDepth + motion.z`）
/// @return false = 没找到（本帧只用初始 reservoir）
bool gatherHistory(int2 curHalf, int2 prevHalf, bool inBounds, uint startIdx,
    const TemporalSurface cur, float expectedPrevViewDepth, out HistoryCandidate hc)
{
    const uint sampleCount = kTemporalSampleCount + 1u;  // 5 邻域 + 1 条 fallback
    // 出画时从 fallback 那一支起（前 5 支的 prevHalf 是未定义的屏幕外位置）。
    const uint firstSample = inBounds ? 0u : kTemporalSampleCount;
    for (uint i = firstSample; i < sampleCount; ++i)
    {
        const bool isFallback = i == kTemporalSampleCount;
        int2 hp = prevHalf;
        if (isFallback)
            hp = curHalf;  // 零运动：本像素自己
        else if (i != 0u)
            hp += restirGiNeighborOffset(startIdx + i, 1);
        // 第一条样本 = 重投影点本身（不轮转、不偏移），规格 §3.2 的 `i == 0` 同。

        // 🔴 第 2.5 段的核心一行：这里读的是**上一帧**的 G-buffer，不再是当前帧的。
        // 于是这条相似度判据从"重投影落点是不是同一块表面"（永远真）变成了规格 §3.2 的
        // **重投影遮挡校验**：上一帧那个屏幕位置上的表面，是不是就是我现在这个点。
        // 去遮挡处上一帧那里是**前面的遮挡物** ⟹ 视深差得远 ⟹ 拒。
        const TemporalSurface s = historySurfaceAt(hp);
        if (!s.valid)
            continue;
        // 相似度判据（fallback 跳过，见文件头 ①）。深度项 = 规格 §3.2 的线性视深相对差：
        // 左边是 `expectedPrevViewDepth`（当前世界点经上一帧矩阵投出的 clip.w），
        // 右边是历史图里存的上一帧 `sceneViewDepth`。两者同测度，直接比。
        if (!isFallback
            && !restirGiIsValidNeighbor(cur.nrm, s.nrm, expectedPrevViewDepth, s.viewDepth,
                   kNormalThreshold, kDepthThreshold))
            continue;
        // 材质相似（规格 §2.8 的三条阈值）：规格的 temporal 在 normal/depth 之外
        // **还比材质**（§3.2 的 `MaterialsSimilar`）。fallback 也要过这一条 —— 规格只对
        // normal/depth 跳过判据，材质不是"零运动就当然相同"的量（相机不动而材质编辑/延迟着色抖动
        // 都会让它变）。
        if (!restirGiAreMaterialsSimilar(cur.material, s.material))
            continue;
        // 历史 reservoir 有效性（M != 0）。
        const RestirGiReservoir h = restirGiUnpack(g_hist0.Load(int3(hp, 0)),
            g_hist1.Load(int3(hp, 0)), g_hist2.Load(int3(hp, 0)));
        if (!restirGiIsValid(h))
            continue;
        const float4 hm = g_histMeta.Load(int3(hp, 0));
        hc.r = h;
        hc.surface = s;
        hc.sky = restirGiUnpackSkyFlag(hm);
        // 🔴 这里**不再**读元数据 `.y` 当 `q_old`、也不再拿它做掠射拒绝：B′ 的 radiance 是裸 L，
        //   `q_new/q_old` 的分母已经烘在 `hc.r.weightSum` 里（文件头单位推导那条）。
        //   ⚠ **行为差异**：旧版会把"上一帧那个面恰好切向（q_old < 1e-3）"的历史直接拒掉，
        //   现在不拒。那是比值式重加权的**护栏**而不是算法判据（规格 §3.2 没有这一条），
        //   删掉它 ⟹ 掠射像素的历史接受率上升；常数场景的均值判据不受影响。
        return true;
    }
    return false;
}

/// 第二步：把历史样本搬到当前接收面，并过三道合法性判点（顺序 = 便宜的在前）。
///
///  ① Jacobian 合法性（`>10 / <0.1` 丢弃，否则钳到 `[1/3, 3]`）—— 立体角测度差太远 = 大概率
///     不是同一个表面，钳制会把鬼影硬接进来，所以**丢**而不是钳。
///  ② M 截断 + age++ + 年龄上限（顺序按规格 §3.2：先截 M、再 `age += 1`、再判 `ageLimit`）。
///  ③ `weightSum *= J`（副作用写回 `hc.r`）。🔴 **不动 `radiance`**：B′ 存裸 L，它是**样本的
///     属性**，换接收面不需要改写。旧写法在这里做 `f_new = f_old·q_new/q_old`，与 J 是
///     "乘在一起的一对"（文件头推论 ②）；B′ 里那一对的 q 半边改由 `restirGiTargetPdf`
///     在当前接收面上现算，所以这一句只剩 J 一个因子，**不是漏掉了另一半**。
///  ④ **不追样本可见性**（Basic 模式）：最终可见性在 resolve 对选中的那一条追一根。
/// @param historyWindow M 上限（`push.historyWindow` = 配置 `rtgi.restir_history`，0..20）。
///        🔴 它是**形参**而不是文件级常量：本文件曾经写着 `static const uint kMaxHistoryLength
///        = 20u`，那与配置是两份真相（配置改 0、这里还是 20）。0 = 历史权重归零 = k4n 透传。
/// @param ageLimit     本像素的 age 上限（`kMaxReservoirAge` 的 0.5..1 倍随机化，规格 §3.2 同）。
/// @return false = 这条历史不能用（本帧只用初始 reservoir）
bool acceptHistory(inout HistoryCandidate hc, const TemporalSurface cur, uint historyWindow,
    uint ageLimit)
{
    // ① Jacobian。
    float j = restirGiJacobian(cur.pos, hc.surface.pos, hc.r.position, hc.r.normal);
    if (!restirGiValidateJacobian(j))
        return false;
    // ② M 截断 + 变老。窗长 0 ⟹ M 归零 ⟹ `risWeight = t̂·weightSum·0 = 0` ⟹ 历史**权重**为 0
    // （它仍然"被接受"，探针的 `.w` 五分类照旧记接受，但输出里不占分量 —— 两条量法在 0 这一档
    // 必然分开，那不是自检失败，见 `build/rgl/restir_gi/pareto/pareto.md` 的口径注）。
    hc.r.M = min(hc.r.M, historyWindow);
    ++hc.r.age;
    if (hc.r.age > ageLimit)
        return false;
    // ③ 不做样本可见性（Basic 模式，规格 §3.2 / §4.2 同）：可见性由 resolve 对**被选中**的那一条
    //    追一根。这里再追一根 = 规格 Basic 档之外的 visibility reuse，会把邻居/历史按"当前面
    //    可见"预筛，既多花射线，又在表面边界处引入 Basic 档没有的偏置。
    hc.r.weightSum *= j;
    return true;
}

/// 时域合并的产物 = 四条输出面要写的两个东西（reservoir 三张 + 元数据一张）。
/// 🔴 它存在的全部理由：**沸腾过滤要在写盘之前插一脚**（规格 §3.5 的顺序 = temporal resampling
/// 之后、store 之前），所以"合并出来的东西"与"落盘"必须分成两步，原来那一版是合在一起的
/// （两条分支各自 `g_out*[px] = …; return;`）。
struct TemporalResult
{
    RestirGiReservoir r;
    float4 meta;
};

/// 空产物（越界线程用：它不进 `temporalResample`，但照样要参与组内 barrier，见 `main`）。
TemporalResult emptyTemporalResult()
{
    TemporalResult t;
    t.r = restirGiEmpty();
    t.meta = float4(0.0, 0.0, 0.0, 0.0);
    return t;
}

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
    //    `Combine(out, cur, 0.5, …)`）──────────────
    // 被选样本的两个属性必须**同行更新**（target / sky），理由见 init 里那条同型注释。
    // 🔴 B′ 起这里**不再有第三个"q̂"**：q 不跨帧存，target 每次在接收面上现算。
    RestirGiReservoir out = restirGiEmpty();
    bool selectedSky = restirGiUnpackSkyFlag(curMeta);
    // fresh 分支的 target：在**本像素这个接收面**上算（`cur` 是 init 刚写的、已 Finalize 的
    // reservoir，它的 t̂ 也是同一个函数在同一个面 + 同一份材质上算的 ⟹ 两处**逐位相同**）。
    float selectedTargetPdf = restirGiTargetPdf(cur.position, cur.radiance, cur.normal,
        selectedSky, cur0.pos, cur0.nrm, viewDir, cur0.material);
    restirGiCombine(out, cur, 0.5, selectedTargetPdf);
    const uint freshM = cur.M;

    // ── 第二步：找历史、换算、合并 ────────────────────────────────────────────────────────
    bool found = false;
    bool selectedPrevious = false;
    uint histM = 0u;
    TemporalSurface hist = emptySurface();
    if (push.historyValid != 0u)
    {
        bool inBounds = false;
        const int2 prevHalf = reprojectToHalf(cur0.pos, inBounds);
        // 规格 §3.2 的 `expectedPrevViewDepth`：当前世界点在上一帧矩阵下的 `.w`
        // （投影 w 行 = 视深）。本仓没有 motion 向量，但 `prevViewProj * P` 直接给出同一量，
        // 与历史图里的 `sceneViewDepth` 同测度；不要再改回“当前径向距离”或“当前视深直接
        // 比上一帧视深”（后者在相机平移时会系统性误杀历史）。
        const float expectedPrevViewDepth
            = mulM(readTaaPrevViewProj(), float4(cur0.pos, 1.0)).w;
        // 邻域起点每帧每像素各自随机（整数哈希 ⟹ 逐位确定）。乘 3 加 7 是为了不撞 init 的
        // `pixelIndex*K + k`（方向）与 `+k+2`（选中）两路（撞流 = 邻域起点与候选方向相关，
        // 症状是"某些像素的历史接受率异常高"，极难归因）。
        const uint salt = pixelIndex * 3u + 7u + push.frameIndex * 11u;
        const uint startIdx = hashU(salt) & 7u;
        // age 上限按规格 §3.2 每像素随机化到 0.5..1 倍（避免一整片像素同时死出历史）。
        // 哈希流乘 7 加 3：与 init（乘 K）、temporal 邻域（乘 3）、spatial（乘 5）都不撞。
        const uint ageLimit = uint(float(kMaxReservoirAge)
            * (0.5 + 0.5 * u01(hashU(pixelIndex * 7u + 3u + push.frameIndex * 13u))));
        HistoryCandidate hc;
        found = gatherHistory(px, prevHalf, inBounds, startIdx, cur0,
            expectedPrevViewDepth, hc);
        if (found)
            found = acceptHistory(hc, cur0, push.historyWindow, ageLimit);
        if (found)
        {
            histM = hc.r.M;
            hist = hc.surface;
            // 历史样本在**当前**接收面上的 target（现算，🔴 不改写 radiance；材质也吃**当前**
            // 那份 `cur0.material`，理由见上面 `viewDir` 那段）。
            const float targetNew = restirGiTargetPdf(hc.r.position, hc.r.radiance, hc.r.normal,
                hc.sky, cur0.pos, cur0.nrm, viewDir, cur0.material);
            selectedPrevious = restirGiCombine(out, hc.r, u01(hashU(salt + 6u)), targetNew);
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
    // 🔴 **静态机位下它与朴素 Finalize 代数等价**：那时历史接收面 == 当前接收面
    //   ⟹ temporalP = t̂
    //   ⟹ pi/piSum = t̂/(t̂·(K+M_H)·t̂) = 1/(t̂·(K+M_H))，与 `restirGiFinalize(out, t̂)` 同值。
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
        const float3 histViewDir = normalize(readSceneEyePos() - hist.pos);
    const float temporalP = restirGiTargetPdf(out.position, out.radiance, out.normal,
        selectedSky, hist.pos, hist.nrm, histViewDir, hist.material);
        pi = selectedPrevious ? temporalP : pi;
        piSum += temporalP * float(histM);
    }
    restirGiFinalizeBiasCorrected(out, pi, piSum * selectedTargetPdf);

    // 元数据：`.x` 方差**原样透传**本帧 init 的那一份（时域合并后的真实散布更小，透传是保守
    // 方向 = à-trous 敢多混；换成"时域方差"要 MIS，那是第 3 段的活）。这里必须用
    // `restirGiRetainMeta` 而不是 `restirGiPackMeta` —— 后者会再折一次亮度，每帧乘 0.2126。
    // `.z` = 被选样本的天空 flag（字段契约 → `restir_gi.slang`；`.y` 在 B′ 之后恒 0）。
    TemporalResult t;
    t.r = out;
    t.meta = restirGiRetainMeta(curMeta, selectedSky ? 1.0 : 0.0);
    return t;
}

/// 组内**非零**权重的平均（= 规格 §3.5 的组内平均；本仓按整个 workgroup 归约，规格是
/// wave + groupshared 两级 —— 等价，§9 第 23 行）。
/// 🔴 **调用契约：本函数含两条 barrier，必须被组内每一条线程调用恰好一次**（越界线程也要，
/// 给它传 0）。少一条线程到达 = barrier 的同步语义未定义（`ddgi_blend_distance` 的同一条
/// 纪律：barrier 只在 border 分支里调 = 非一致执行）。
/// @return 组内非零权重的平均；整组皆零 = 0（判据此时**不动**任何一条，见 `restirGiShouldBoil`）
float boilingGroupAverageNonzero(uint lane, float weight)
{
    s_boilWeight[lane] = weight;
    GroupMemoryBarrierWithGroupSync();
    // 归约集中在组内**一条**线程上扫 64 格：64 次 shared 读换掉"树形归约 + 6 道 barrier"，
    // 而这里只有一条需要向读者证明的性质——**每个线程都过了两道 barrier**。
    if (lane == 0u)
    {
        float sum = 0.0;
        uint nonzero = 0u;
        for (uint i = 0u; i < kBoilingGroupThreads; ++i)
        {
            const float w = s_boilWeight[i];
            if (w > 0.0)  // 🔴 非零才计入分母（规格 §3.5：分母用非零计数，不是线程数）
            {
                sum += w;
                ++nonzero;
            }
        }
        s_boilAverage = (nonzero > 0u) ? (sum / float(nonzero)) : 0.0;
    }
    GroupMemoryBarrierWithGroupSync();
    return s_boilAverage;
}

[shader("compute")]
[numthreads(8, 8, 1)]  // 与图侧装饰器申报的 workgroup 逐字一致（同链 8×8）
void main(uint3 tid : SV_DispatchThreadID, uint3 gtid : SV_GroupThreadID)
{
    // 边界：dispatch 组数按 ceil(half/8)，非整除时尾部线程越界。
    // 🔴 越界线程**不许 return**（这一条在本刀之前是 `return`，沸腾过滤来了就必须换形态）：
    //   `GroupMemoryBarrierWithGroupSync` 要求**全组一致到达**，尾线程早退 ⟹ 组内线程不齐
    //   ⟹ 同步语义未定义（现场不是崩，是"读到上一批留下的 s_boilAverage"这种静默错）。
    //   所以改成 inBounds 标志：越界线程照样过两条 barrier（权重写 0、不参与判据），
    //   只是不进 `temporalResample`、不写输出。
    // ⚠ 越界**写** storage image 是内存破坏（VVL 未必抓到），所以四条写必须留在 inBounds 里。
    const bool inBounds = tid.x < push.halfW && tid.y < push.halfH;

    TemporalResult res = emptyTemporalResult();
    if (inBounds)
        res = temporalResample(tid);

    // ── 沸腾过滤（规格 §3.5）：位置 = temporal resampling **之后**、写输出**之前** ────────────
    // 规格 §3.5 把这一步钉在"合并之后、写盘之前"。默认档 = **启用** + `strength = 0.2`
    // ⟹ 阈值 **41 倍**（规格 §5.2 的 `enableBoilingFilter` / `boilingFilterStrength`），
    // 两枚值都从配置来
    // （`rtgi.boiling_filter` / `rtgi.boiling_filter_strength`），shader 里**没有**默认值。
    // 🔴 整段被 `push.boilingEnabled` 这一条**组内一致**的分支包住 ⟹ 门关时连 barrier 都不发，
    //   本 pass 的算术与同步面与本刀之前**逐位相同**（判"关"的那条路是 enabled，不是 strength
    //   传 0，理由写在 push 结构那两条注释里）。
    if (push.boilingEnabled != 0u)
    {
        const uint lane = gtid.x + gtid.y * kBoilingGroupSize;
        // 越界线程交 0：它既不进分母（非零才计数），也不可能被判沸（`weight > avg·倍数` 恒假）。
        const float weight = inBounds ? restirGiBoilingWeight(res.r) : 0.0;
        const float average = boilingGroupAverageNonzero(lane, weight);
        if (inBounds && restirGiShouldBoil(weight, average, push.boilingStrength))
        {
            // 清空 = 规格 §7「沸腾命中」的同一条处置：reservoir 连同 `M` 一起清 ⟹ `restir_resolve` 按
            // "没有贡献"写零。元数据**一起**清零（方差与 sky flag 描述的都是被丢掉那条样本，
            // 留着就是拿"已经不存在的候选集"的散布去开 à-trous 的 σ_l）。
            res.r = restirGiEmpty();
            res.meta = float4(0.0, 0.0, 0.0, 0.0);
        }
    }

    if (!inBounds)
        return;
    const int2 px = int2(tid.xy);
    g_out0[px] = restirGiPack0(res.r);
    g_out1[px] = restirGiPack1(res.r);
    g_out2[px] = restirGiPack2(res.r);
    g_outMeta[px] = res.meta;
}
