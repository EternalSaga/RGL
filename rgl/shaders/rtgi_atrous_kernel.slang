// rtgi_atrous_kernel.slang —— à-trous 边缘停止权重的**共享纯函数层**（零绑定、叶子模块）。
//
// ## 为什么这是一条缝（判据 = 同一份判式有两个消费者，而它们必须逐位同）
//
// 深度 / 法向那两项边缘停止原本只住在 `rtgi_atrous.comp.slang` 的滤波循环体里。P4a
// （`docs/denoiser_replay_plan.md` §5.5「参数化尾 + 能力组」）要在 spec 那一路的三轮之后挂一条
// **独立的能力组 pass**（`rtgi_wet_spec_filter`，只作用在湿面），它的邻居权重**必须**与 à-trous
// 用的那一条是同一个式子，理由不是省代码：
//
//  · 对撞可比性。P2a 起两路（diffuse / specular）共用一个 SPV、`static_assert` 钉死逐轮 step
//  相同，为的就是"两路的差里不许掺进核之差"。P4a 的开档 vs 关档也是同一族对撞（同一帧、同一
//  历史、只差这一条 pass）；权重式子若另写一份，两条链的边缘停止强度不同 ⟹ "湿面变干净了"
//  与"用了另一种核"在读数上分不开。
//  · 抄本会漂。本仓对"两份真相"的判据从来没变过：`rtgi_signal_grid.slang`（半→全纹素换算）、
//  `rtgi_nrd_shape.slang`（pack/unpack 的通道语义）都是同一形态的解法。
//
// **不是**把整个滤波循环搬进来：à-trous 的循环还吃 m1/m2/方差引导的亮度项与逐像素 σ_l 尺度档
// （`push.lumaSigmaCalibrated`），而 P4a 那条 pass 今天**不**吃亮度项（spec 那一路的方差住在
// 另一张图上，接它 = 第二刀的裁决）。搬整个循环 = 把两个消费者的参数面强行并成一个，
// 而那正是"什么都能塞的公共工具文件"的起点。共享的边界 = **权重本身**。
//
// ## 逐位不变的前提（改这里的人必读）
//
// 抽取是**纯搬移**：表达式与运算顺序逐字照搬原 à-trous 循环体（`exp(-(dd*dd)/(2σ_d²))` 先算、
// 再 `*=` 法向那一项）。三个 `exp` 的相乘顺序承重（浮点乘法不满足结合律），别"顺手优化"成
// `exp(-(a+b))` —— 那一条改动的后果是三枚门关截图锚当场红，而红的位置离真正的改动很远。
// 判点 = `tests/test_restir_gi.cppm` 的「共享边缘停止核源树契约」（两个消费者各钉一条
// "必须调用本函数、不许在本地再写一份 exp"）。
//
// 🔴 2026-11-20 B′ 起本层的**法向那一项有两份编译态**（宏 `RGL_NORMAL_ROUGH_OFF`，分叉做在函数
//   签名上）：逐位两档（门关 / legacy 截图锚）吃 OFF 态 = 基线原文，交付臂吃 ON 态 = 粗糙度感知。
//   理由不是风格：运行时门（push 位）挡不住"σ 从常量变运行时值"带来的浮点重排，实测漏出
//   38 / 43 个 1-LSB 像素。全文 + 判点 → 下面那段「编译期两态」。
//
// ## 生命周期
//
// 无状态、同帧、纯函数 ⟹ 与 `rtgi_signal_grid.slang` / `rtgi_units.slang` 同族的**叶子模块**：
// 不 import 任何其它 shader 模块（`octDecode` 由调用方解好再传进来，本层只吃 `float3` 法向），
// 任何着色器 import 它都不引入新的 binding / 依赖边。

// 深度项的 σ_d。**相对深度域**的绝对阈值（与 `rtgi_temporal.comp.slang` 的 `kDepthTol` 同量级
// 同口径）。🔴 已知不足照原样继承：相对深度在远景被投影压缩，同一个 σ 近处严远处松（远景该断
// 的边缘断不掉），正确形态是世界空间距离 —— 与 history-fix 一起还，不在本层修（原文理由 →
// `rtgi_atrous.comp.slang` 文件头「边缘停止的三项」）。
static const float kSigmaDepth = 0.001;

// 法向项的 σ_n（`nd = 1 − max(dot(nQ,nC),0)` 的域上）——**光滑面**那一端的下界。
// 🔴 它不是"整条链的法向容差"：粗糙面的 lobe 本来就横跨几十度，用一个光滑面的 σ 去判
//   粗糙面的邻居，等于把"该混的"判成"跨边"（2026-11-19 噪点批的实测：干鹅卵石邻域 nd 中位
//   0.65 / 灌木 0.45 ⟹ 旧式 w = exp(-(0.65²)/(2·0.05²)) = exp(-84.5) ≈ 0 ⟹ 邻居全部下溢，
//   à-trous 与上采样在这些区域退化成"只采中心" = 4 spp 裸噪声直漏到交付面）。
//   粗糙度怎么进这条 σ ⟹ 下面 `rtgiNormalEdgeSigma`（推导在那里；它**只在交付态编译单元里存在**，
//   两态的分界见那条「编译期两态」）。
static const float kSigmaNormal = 0.05;

// Rec.709 亮度系数。**P4b（2026-11-19）从 `rtgi_atrous.comp.slang` 搬进来**（纯搬移、同一个数），
// 理由与 `rtgiAtrousEdgeWeight` 同一条：现在有两个消费者要在**同一个"亮度"定义**上比数——
// à-trous 的亮度边缘停止，与湿面后置滤波的**火点判式**（中心 luma ÷ 邻域 luma 中值）。两份系数
// 一旦不同，"这颗是火点"与"这轮该断边"就在两种亮度下各说各话。
// ⚠ `rgl/shaders/ddgi_blend_irradiance.comp.slang` 里还有一份同名系数（`kLuma`，DDGI 那条链
//   自己用）；本层不去"统一全仓"（那是另一刀的射程），只保证**本链**两个消费者同源。
static const float3 kLumaCoef = float3(0.2126, 0.7152, 0.0722);

/// Rec.709 亮度（与量具脚本 `rtgi_tools/rtgi_temporal_arm.py`（build 目录，未入库）的
/// `luma_bytes` 同一组数——方差、边缘停止、火点判式、验收读数四者必须在同一个亮度定义上）。
float rtgiLuma(float3 rgb)
{
    return dot(rgb, kLumaCoef);
}

/// 25 个标量里第 `k` 小（k 从 0 起）的**下标**，并列时取下标最小者。
///
/// 为什么用「数比我小的个数」而不是排序：① 排序要交换两份数组（luma 与它的 rgb 载荷），
/// 两份的并列顺序必须一致，而那正是"看起来对、实际会漂"的地方；② 计数法**不改数组**，
/// 调用方拿到的下标直接对应原始格子（中值要取那一格的 rgb，不能只取值）；
/// ③ 并列时按"同值者取最小下标"定序 ⟹ 与线程/加载顺序无关，仍是确定的（本 pass 的
///   逐位可比前提）。O(25²)=625 次比较，纯标量、无动态内存。
/// ⚠ NaN：所有比较都为 false ⟹ NaN 的 rank = 0 且没有任何格子判成"比它小"，因此
///   `k > 0` 的选择永远选不到 NaN 格（火点判式与截尾都因此不会把 NaN 当中值/成员）。
int rtgiKthSmallestIndex(float v[25], int k)
{
    for (int i = 0; i < 25; ++i)
    {
        int rank = 0;
        for (int j = 0; j < 25; ++j)
            if (v[j] < v[i])
                ++rank;
        for (int j = 0; j < i; ++j)
            if (v[j] == v[i])
                ++rank;
        if (rank == k)
            return i;
    }
    return 0;  // 不可达：25 个格子的 rank 恰好覆盖 0..24
}

// ═══════════════════════════════════════════════════════════════════════════
// 🔴 **编译期两态**（2026-11-20 B′）：下面这段法向边缘停止有**两份定义**，由宏
// `RGL_NORMAL_ROUGH_OFF` 选，**不是**运行时分支。改这里之前先读这四条：
//
// ① **为什么必须两份编译产物**（而不是一个 `if` / 一枚 push 位）：σ 一旦从编译期常量变成
//    运行时值，`/(2σ²)` 就从"折成乘倒数（一次舍入）"变成"真除法（两次舍入）"——ULP 级差被
//    时域累积（`alpha = 1/n`，64 帧）放大成肉眼可查的像素差。2026-11-19 第一版就是吃运行时
//    门（push 位）做的，门关锚差 38 个像素、legacy 锚差 43 个（各 1 LSB），单变量实验把根因
//    钉在这一条上（全文 → `/tmp/opencode/noisefix/impl/README.md` §4.2）。**push 位门不住
//    浮点重排**，本仓已两次实测：`light.frag` 的 `IZB_CONSUME`（2026-10-02，105401 像素）与
//    本批。既定解法 = 同一 `.slang` 出两枚 SPV（`cmake/RglSlang.cmake::rgl_shader_defined`），
//    逐位那一档**选原版编译单元**，让"新代码连出现在编译单元里"的扰动都不存在。
// ①b **2026-11-20 有人想把这条换掉，实测没换成**（读数 → `/tmp/opencode/noisefix/impl/P_attempt.md`）：
//    试过"一份源一枚产物 + 门关/legacy 由 push 位把粗糙度取成 0 + 高斯写成显式两步
//    （`inv = 1/(2σ²)` 先算倒数再乘）+ 只给这两枚 entry 加 `-fp-mode precise`"。产物面确实按预期
//    变了（SPV 里数得到"以常量 1.0 为被除数的 `OpFDiv`"），但两枚逐位锚**更差**：
//      · 不带 precise（写法改成显式两步）：门关 `2bc126ef` = 与 ① 那版**同一组哈希**（38 / 43 像素）
//        ⟹ 写法本身不动数值，漂的是"σ 是运行时值"这件事；
//      · 带 precise：门关 **385** 个像素、legacy **296** 个（仍各 1 LSB）——precise 连
//        `σ_d = 0.001` 这种**编译期常量**的分母也不折了，深度项一并变成运行时除法。
//    ⟹ "取 0 + 换个写法/换个 fp 模式"救不回逐位，别在第 N 次重试。想要逐位就得让那一档的
//      编译单元里**没有**这条式子（= 下面 ② 的按臂出产物）。
// ② **宏名是否定式的理由**：默认编译（不带 `-D`）= **交付态**（带粗糙度感知）。这样
//    反射接口表（`cmake/RglReflection.cmake` 的 compute-access 那条**不带任何 `-D`**）天然
//    反射到两臂 binding 的**并集**，`rgl/shaders/rtgi_upsample.comp.slang` 的 import 也只在
//    默认态存在，而设备探针（`tests/shaders/restir_gi_algebra.comp.slang`）与只存在于交付臂的
//    `rtgi_wet_spec_filter` 都不用改一行就能吃到 r⁴。带 `-DRGL_NORMAL_ROUGH_OFF` 的那一枚
//    专供两枚逐位截图锚（门关 `93be0118` / legacy `7dc038e7`）所在的档。
// ③ **OFF 态这一支的纪律 = 注释剥离后与基线源文本逐字相同**（基线 = HEAD `87e440c8` 的本文件
//    与两份入口）。做得到逐字，是因为分叉做在**函数签名**上（4 参 ↔ 5 参），于是调用点在 OFF 态
//    也回到基线那行 4 参写法，两个入口的 OFF 文本都不含新符号。产物端的硬对账 = 那枚 SPV 与
//    `/tmp/opencode/noisefix/base/bin_baseline/generated_shaders/` 的对应枚**逐字节相同**
//    （sha 表 → `/tmp/opencode/noisefix/bprime/README.md`）。判点 = `tests/test_restir_gi.cppm`
//    的「B′ 编译期变体」源树锚（把 OFF 态预处理文本喂进同一套字符串判据）+ 产物锚。
// ④ **两支都编**：`just build` 每次都编两枚（两态各一枚）⟹ 只改一支导致另一支编不过，
//    当场红，不会留"看起来已完工"的半代产物。
// ═══════════════════════════════════════════════════════════════════════════
#ifdef RGL_NORMAL_ROUGH_OFF

/// 一项邻居的**深度 + 法向**边缘停止权重（乘性组合，未含亮度项）。
///
/// @param depthC   中心格深度（相对深度，`worldFromDepth` 那一套口径）
/// @param depthQ   邻居格深度
/// @param normalC  中心格**世界**法向（调用方用 `scene.slang::octDecode` 解好再传 —— 本层不认识
///                 G-buffer 布局，这是它能当叶子模块用、且两个消费者的解码口径仍各自单一来源的前提）
/// @param normalQ  邻居格世界法向
/// @return ∈ (0,1] 的权重；中心格自己（dd=nd=0）时两个 `exp(0)` 逐位 = 1
float rtgiAtrousEdgeWeight(float depthC, float depthQ, float3 normalC, float3 normalQ)
{
    // 深度边缘停止（相对深度域，已知不足见上面 σ_d 那条 🔴）。
    const float dd = depthQ - depthC;
    float w = exp(-(dd * dd) / (2.0 * kSigmaDepth * kSigmaDepth));
    // 法向边缘停止（octDecode 单一来源在调用方）。
    const float nd = 1.0 - max(dot(normalQ, normalC), 0.0);
    // 🔴 这一行 = 基线原文，**承重的是 `2.0 * kSigmaNormal * kSigmaNormal` 全是编译期常量**：
    //    slang 因此把它折成 `× (-199.999985)`（一次舍入）。改成任何运行时值（哪怕是常量 0 的
    //    运行时表达式）都会变成 `OpFDiv`（两次舍入）⟹ 门关 / legacy 两枚逐位截图锚当场红。
    //    产物判点 = `tests/test_compute_bindings.cppm` 的「B′ 产物面」用例（扫两枚 SPV 的
    //    float 常量表：OFF 态必须有这个折好的倒数、ON 态必须没有）。
    w *= exp(-(nd * nd) / (2.0 * kSigmaNormal * kSigmaNormal));
    return w;
}

#else  // RGL_NORMAL_ROUGH_OFF —— 以下 = 交付态（默认编译）

/// 法向边缘停止项的**有效 σ**（粗糙度感知；2026-11-19 噪点批）。共享核与 `rtgi_upsample`
/// 各自那一项都吃它 —— 这条式子有**两个**消费者，第三份写法就是第二份真相（同本文件头那条判据）。
///
/// ## 推导（为什么加项是 `roughness⁴`，系数为什么取 1 = 不标定）
///
/// ① **判据所在的域**：法向项吃的是 `nd = 1 − cosθ ≈ θ²/2`，也就是**角偏差的平方**域，
///    不是角度域。所以"容差该有多大"要拿**角方差**去比，而不是拿角度去比。
/// ② **粗糙度与角方差的关系**：本引擎的 `roughness` 是 **perceptual**（r），下游 GGX 用
///    `α = r²`（Disney/Karis 惯例，见 `normalmap.slang` 文件头那句「域换算对齐 Filament：
///    本引擎 roughness = perceptual（下游 a = roughness²）」）。GGX lobe 的**角散布**与 α
///    同量级 ⟹ 它的**平方**（要落进 ① 那个平方域）就是 `α² = r⁴`。
/// ③ **同一个域、同一个惯例的先例**：`normalmap.slang::normalFiltering` 做微面 specular AA 时
///    把 kernel 方差加在 `a² = pr⁴` 上再开四次方回 perceptual（`r2*r2 + kernelRoughness`）。
///    本函数不是"另一种粗糙度感知"，是把**那条已定的惯例**用到边缘停止上；差别只在 ④。
/// ④ **系数取 1**（不引入新的标定常数）：加项与 σ_n 同量纲，`r = 1`（完全粗糙）时给 `+1`
///    ⟹ `nd ≤ 1` 全域几乎不断边（正确：一块完全粗糙的面上"法向差一点"本来不构成边缘）。
///    三档自检（无需拟合）：`r = 0` ⟹ `+0` **逐位**回到旧式（光滑面 / 门关位传 0 的退化）；
///    `r = 0.35`（湿面档）⟹ `+0.015` = 对 σ_n=0.05 的旧式近似 no-op（湿面那批读数不动）；
///    `r = 0.737`（干鹅卵石实测中位）⟹ `+0.295` ⟹ 旧式在此处 `w ≈ e^-42 ≈ 0`，新式
///    `nd = 0.65` 时 `w = exp(-0.65²/(2·0.345²)) = exp(-1.775) ≈ 0.17` —— 邻居不再是"下溢成 0"，
///    而是一条真权重（旧式那一侧按同一式是 `exp(-84.5) ≈ 0`；两个数在原注释里各错了一处算术，
///    2026-11-20 按 `docs/nrd_shape_math_review.md` §4.1 修正，结论不变）。
///    要不要更狠（`r²` 那档备选）是**实测之后**的裁决，见任务报告的"备选候选"；本刀不预设。
/// @param sigmaNormal 该消费者在光滑面端的 σ（共享核 = `kSigmaNormal`，upsample 用自己的
///                    `kSigmaNormal = 0.1`：它的空间支撑只有 2 个全像素，容差本就宽一档）
/// @param roughness   中心格 perceptual roughness（线性 G-buffer 值，非打包、非 γ）。
///                    ⚠ "传 0 就逐位回旧式"只对**值**成立（`σ + 0⁴ = σ`），对**产物**不成立：
///                      σ 一旦是运行时表达式，`/(2σ²)` 就不再折倒数。门关 / legacy 两档不吃这条路，
///                      它们选的是 OFF 态那枚编译产物（见上「编译期两态」）
float rtgiNormalEdgeSigma(float sigmaNormal, float roughness)
{
    const float r2 = roughness * roughness;
    return sigmaNormal + r2 * r2;
}

/// 一项邻居的**深度 + 法向**边缘停止权重（乘性组合，未含亮度项）。
///
/// @param depthC    中心格深度（相对深度，`worldFromDepth` 那一套口径）
/// @param depthQ    邻居格深度
/// @param normalC   中心格**世界**法向（调用方用 `scene.slang::octDecode` 解好再传 —— 本层不认识
///                  G-buffer 布局，这是它能当叶子模块用、且两个消费者的解码口径仍各自单一来源的前提）
/// @param normalQ   邻居格世界法向
/// @param roughness **中心格**的 perceptual roughness（邻居各自的粗糙度**不**参与：判据问的是
///                  "这块中心敢不敢混邻居"，与 ② 的亮度项吃中心方差同一条口径）。
///                  🔴 这一支**没有**"传 0 就当门关档"的用法：门关 / legacy 两档吃的是上面
///                    `#ifdef RGL_NORMAL_ROUGH_OFF` 那一支（编译期分叉）。传 `0.0` 只让 σ 变成
///                    **运行时值**（编译器不再折倒数），既不是逐位档，也不该拿来当档 ——
///                    2026-11-19 第一版就是这么做的，两枚锚各差 38 / 43 个像素（1 LSB）。
///                    实验与根因全文 → `/tmp/opencode/noisefix/impl/README.md` §4.2；
///                    两态的分界与判点 → 本文件那条「编译期两态」。
/// @return ∈ (0,1] 的权重；中心格自己（dd=nd=0）时两个 `exp(0)` 逐位 = 1
float rtgiAtrousEdgeWeight(float depthC, float depthQ, float3 normalC, float3 normalQ,
                           float roughness)
{
    // 深度边缘停止（相对深度域，已知不足见上面 σ_d 那条 🔴）。
    // ⚠ 这一行与 OFF 态那一支**逐字相同**（两份编译单元的对照面），但它不是"第二份真相"式的
    //   重复：OFF 态整段就是基线原文，改 σ_d 必须**同时**改两支，判点 = `tests/test_restir_gi.cppm`
    //   的「两支深度项逐字相同」那条（不一致 = 逐位档与交付档在深度上换了核）。
    const float dd = depthQ - depthC;
    float w = exp(-(dd * dd) / (2.0 * kSigmaDepth * kSigmaDepth));
    // 法向边缘停止（octDecode 单一来源在调用方）。
    // 🔴 两个 `exp` 的**相乘顺序**承重（文件头「逐位不变的前提」）。
    const float nd = 1.0 - max(dot(normalQ, normalC), 0.0);
    // σ_eff **只在本支存在**：它是运行时值（吃纹理），所以这一支的产物里 `/(2σ²)` 是真除法。
    // 这是本批改动的**代价**，不是缺陷 —— 代价由"交付臂独自承担"这件事保证：逐位两档走 OFF 支。
    const float sigmaN = rtgiNormalEdgeSigma(kSigmaNormal, roughness);
    w *= exp(-(nd * nd) / (2.0 * sigmaN * sigmaN));
    return w;
}

// ═══════════════════════════════════════════════════════════════════════════
// **F10（2026-11-20，用户动态目检通过）**：交付态 à-trous 深度项接 upsample 的
// **世界距离相对差**口径。
//
// 上面那条 `exp(-Δd² / 2σ_d²)` 吃的是 `g_depth` 的 **raw 非线性深度绝对差**，同一个 σ_d
// 近处严远处松：10 cm 台阶降到 w=0.5 只在 ~20.8 m 内成立、1 m 台阶要到 ~65 m，更远处的
// 几何边"漏光"（闭式读数 → `docs/nrd_shape_math_review.md` §2 F10 与
// `review/nrd_math/e4_spatial_kernel.py` E7c）。同一条链的 upsample 早已用与投影压缩无关的
// 口径：`viewDistanceProxy(d) = 1/max(1−d,1e-4)`、`rel = |proxy(dQ) − proxy(dC)| / proxy(dC)`、
// `exp(-rel² / 2σ_rel²)`，σ_rel = 0.02 —— 由 `1 − d ≈ near/视距`（near 同帧常量）⟹ 相对差
// 就是**世界距离的相对差**，且不需要把相机 near/far push 进 shader。
// 本刀只把 à-trous 这一侧接到那条现役口径上；upsample 一个字不动、不新开 σ、不加阈值。
// ═══════════════════════════════════════════════════════════════════════════

// 世界距离相对差的 σ（= 2% 世界距离），取值 = upsample 的 `kSigmaRelDepth` **同一个数**。
// 🔴 名字必须带 `Atrous` 后缀：upsample 有一枚同名 `static const float kSigmaRelDepth = 0.02`
//   而**它 import 本层** ⟹ 这里再建一枚同名的是 slang 的 ambiguous reference（编不过，响亮）。
//   同一条坑的先例与措辞 = 那边那枚 `kSigmaNormal` / `kSigmaNormalUpsample`。
// ⚠ 已知债（债-207）：`1/max(1−d,1e-4)` 这个代理与 σ_rel=0.02 此刻各有**两份声明**
//   （本层 / upsample）= 第二份真相。本层是叶子模块（文件头「生命周期」：不 import 任何其它
//   shader 模块），拿不到那边那份；正确收口 = 把 `viewDistanceProxy` + σ_rel 一起**搬进本层**、
//   让 upsample 反过来吃本层（它已经 import 本层取 `rtgiNormalEdgeSigma`，方向现成）。
//   本刀不做：那会动 upsample 的 OFF/legacy 逐位产物，需单独一次锚裁决。
static const float kSigmaRelDepthAtrous = 0.02;

/// 一项邻居的**深度**边缘停止权重（世界距离相对差口径；F10 落地）。
///
/// 与 `rtgi_upsample.comp.slang` 的 `viewDistanceProxy` + `exp(-rel² / 2σ_rel²)` **同一个式子**：
/// 除法与 `exp` 的写法照那边，**不手写近似**、不"顺手优化"（本层救浮点折叠救不回来的两次实测
/// → 上面那段「编译期两态」①b）。
/// @param dC 中心格 raw 窗口深度（与 4/5 参版同一份输入；本函数不做任何域换算）
/// @param dQ 邻居格 raw 窗口深度
/// @return ∈ (0,1]；中心格自己（dQ == dC ⟹ rel = 0）时 `exp(0)` 逐位 = 1
float rtgiDepthWeightRel(float dC, float dQ)
{
    const float pC = 1.0 / max(1.0 - dC, 1e-4);
    const float pQ = 1.0 / max(1.0 - dQ, 1e-4);
    const float rel = abs(pQ - pC) / max(pC, 1e-6);
    return exp(-(rel * rel) / (2.0 * kSigmaRelDepthAtrous * kSigmaRelDepthAtrous));
}

/// 5 参交付态版的**同一条**边缘停止，只有**深度项**按 `relDepth` 选口径（F10 落地重载）。
///
/// 法向那一项（`nd` 的算法、`rtgiNormalEdgeSigma`、以及两个 `exp` 的**相乘顺序**）自 5 参版
/// **逐字复制**，一个字符没改 ⟹ 本刀在产物面上的唯一差别 = 深度项那一次乘法的来源。
/// @param relDepth `true` = 吃 `rtgiDepthWeightRel`（世界距离相对差）；`false` = 逐字同 5 参版
///                 那条 `exp(-Δd² / 2σ_d²)`。**唯一调用点传字面 `true`**
///                 （`rtgi_atrous.comp.slang` 的交付态分支）；`false` 那一支在本仓不可达，留着
///                 只为让这条重载的语义闭合（"不选相对口径 = 原式"），**不是**第二档可调参数。
///                 OFF / legacy 两档根本不走本重载（它们调 4 参版，产物逐字节不变）。
float rtgiAtrousEdgeWeight(float depthC, float depthQ, float3 normalC, float3 normalQ,
                           float roughness, bool relDepth)
{
    float w = 1.0;
    if (relDepth)
    {
        w = rtgiDepthWeightRel(depthC, depthQ);
    }
    else
    {
        // 与 5 参版的深度行**逐字相同**（同一份表达式文本，不是第三份"另一种写法"）
        const float dd = depthQ - depthC;
        w = exp(-(dd * dd) / (2.0 * kSigmaDepth * kSigmaDepth));
    }
    // ↓↓ 以下三行 = 5 参交付态版逐字复制（法向项；本刀不动它，也不动调用方的亮度项）
    const float nd = 1.0 - max(dot(normalQ, normalC), 0.0);
    const float sigmaN = rtgiNormalEdgeSigma(kSigmaNormal, roughness);
    w *= exp(-(nd * nd) / (2.0 * sigmaN * sigmaN));
    return w;
}

#endif  // RGL_NORMAL_ROUGH_OFF

