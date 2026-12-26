// restir_resolve.comp.slang —— ReSTIR GI：**final shading**（reservoir → 出射 radiance）。
//
// 🔴 **第 2 段起本 pass 读的是 `restir_temporal` 的四张输出，不是 `restir_init` 的**：
// 那次换输入**一个算术都没改**（final shading 与二阶矩那两条算式对「reservoir 从哪来」
// 完全无感），换的只是四张输入图接的是哪一组附件（节点体 `RtgiRestirResolve` + 图侧
// `insertRestirPasses` 两处同步，唯一机器判据在 `tests/test_render_graph.cppm`）。
//
// ## 这一段只回答一个问题
//
// **reservoir（第 2 段起 = temporal 合并之后的那一份），按规格 §3.4 的 final shading 展开
// 之后，写进 `rtgi_fixed` 的那个数是不是**出射 radiance**。**
// 本 pass 是 ReSTIR 侧与既有去噪链的**唯一接缝**：写的是既有附件、既有格式、既有
// 「m1 是 radiance、m2 是它的二阶矩」口径（à-trous 里 `var = max(0, m2 − m1²)` 那一条），
// 所以 à-trous 三轮与 upsample 零改动。
//
// 🔴 **口径（2026-11-11 这一刀改的）：本 pass 的产物从「入射辐亮度 L」换成「出射 radiance」。**
// 旧的那一版是 `L = restirGiShade(r) · p̂`（p̂ = 当前像素的真密度 cos/π），消费者
// `rtgi.slang::rtgiDiffuse` 再乘 π/albedo 摊成 Lambert 出射。现在消费者直接消费本图，
// 门位 = scene data `RtgiParamsBlock::finalParams.x`（读取面 `rtgi.slang::readRtgiFinalBrdf`）。
// **两代口径不能双乘**：门开着而消费者又乘一次 albedo = 暗一个 albedo 倍且没人会红，
// 所以那道门是**图事实**（`rtgiTraceDecorated && rtgi.restir`），不是配置意图。
//
// ## 本体：一行 shade + 一次 visibility + 一次 BRDF
//
//   O = BRDF · ( reservoir.radiance · reservoir.weightSum ) · visibility
//
// 前两项 = 规格 §3.4 的 `shade(r) = r.radiance · r.weightSum`（这里不含 BRDF / MIS）；
// **final visibility 已加**（规格 §3.4 / §5.2 的 `enableFinalVisibility`：对选中的那一条追一根）；
// **BRDF 那一乘走 `restirGiFinalReflectedRadiance`**，与 target 侧共用同一条
// `restirGiBrdfTimesNoL` ⟹ "选择用的 BRDF"与"着色用的 BRDF"结构上不可能分叉。
// **final MIS 已接**（`enableFinalMIS`，规格 §3.4 默认开）：初始样本来自 `restir_init` 本帧
// 写的四张（binding 11..14，见下面那段）。规格的初始样本是单条 DI 样本、本仓是 K 候选 RIS
// 结果 —— 这处语义差别记在规格 §9 第 4 行，台账 → `docs/restir_standard_adoption.md` §2。
//
// ⚠ **visibility 乘在 radiance 上**（规格 §3.4 同：`radiance *= visibility` 在 BRDF 之前）。
//   BRDF 对 radiance 线性，先乘后乘逐式等价，照规格写免得将来对账时多一处差异。
// ⚠ **顺序红线**：BRDF 那一乘只乘 `restirGiShade` 那一项。天空亮格 A 的 NEE 项（下面那段）
//   给的是**入射** radiance，它**也要过同一条 BRDF**（旧版是把它加到入射 L 上、由消费者统一
//   乘 BRDF，现在消费者不乘了，所以必须在这里过）—— 写成"先加进 O 再一起不管"会让那一格
//   少乘一个 BRDF，而画面照动、不报错。
// 为什么这一乘就是规格口径的出射 radiance，推导逐字写在 `restir_gi.slang` 文件头
// —— 本文件不重述，重述就是第二个真相源。
//
// ## 二阶矩：本段写 `O·O + var·weightSum²`
//
// 方差由 `restir_init` 从 K 个候选算出（逐通道样本方差的亮度，1/(K−1)，**不除 K**），
// 经元数据图传进来（init 的 `restir_variance` → temporal 的 `restir_temporal_meta`）。
// 🔴 temporal 对 `.x` 是**原样透传**（用 `restirGiRetainMeta`，不是会再折一次亮度的
// `restirGiPackMeta`）⟹ 本 pass 拿到的仍是**本帧 K 个候选**的散布，不是"合并后的散布"。
// 这是保守方向（时域复用之后真实散布更小 ⟹ σ_l 偏大 ⟹ à-trous 敢多混）；换成真时域方差
// 要 MIS，属第 3 段。口径 → `restir_gi.slang` 的「候选集的样本方差」段，本文件不重述。
//
// **域与刻度**：init 累的是**出射域**的样本 `BRDF·L`（接收面上按候选方向的出射辐亮度），
// 而 `O = BRDF·L·weightSum·vis` 比它多一个 `weightSum`。方差是二次量 ⟹ 这里乘
// `varScale = weightSum²` 把 init 的方差搬到 `O` 的刻度。
//
// 🔴 **这条刻度是实测取舍，不是白送的**（2026-11-12 隔离读数，同机位 64 帧）：
//   · nospatial：不乘 = p99 **7.65** / W8 **1.61** / mean **125.35**；
//     乘 = p99 **6.40** / W8 **1.78** / mean **125.22** ⟹ p99 好 1.25，W8 差 0.17、暗 0.13。
//   · spatial：不乘 = p99 **49.22** / W8 **3.64** / mean **122.11**；
//     乘 = p99 **26.46** / W8 **3.22** / mean **121.63** ⟹ 两档都明显更好，均值再暗 0.48。
//   ⟹ 乘 `weightSum²` 是**为了 spatial 臂**（它是噪声主战场），代价是 nospatial 的低频
//     W8 略差、两臂都更暗一点。不把它藏起来：这三个 nospatial 数字就是代价。
//
// 🔴 **visibility 刻意不进 `varScale`**：`visibility = 0` 时 `O = 0`，但保留 `var > 0` 是对的
// —— 不可见像素应当保留"这里不确定"，而不是把 σ_l 压到 eps、让 à-trous 完全不混。把
// `visibility²` 乘进来等于把"看不见"改写成"确定为零"，那是把一个不确定性事实变成确定性事实。
// 同理**不许**为了压火点在这里 clamp var 或调 eps（理由见下面「为什么这一条是必需的」末尾）。
//
// ### 为什么这一条是**必需**的，不是画质优化
//
// 第一版这里写的是 `L·L`（方差**恰为 0**），当时的判断是"à-trous 会退化成更敢混邻居"。
// **那个判断是反的**，被 float 回读的实测读数推翻：门开臂 `rtgi_fixed` 的逐像素标准差
// 3.63 vs 门关臂 0.264（13.7 倍），且 0.13% 的像素贴在 L≈100.8 的一堆**离散值**上
// （17 个不同值，色度相同）—— 那是 reservoir 按闭式 (★) 把一个暗色候选放大 100 倍
// （`L = L̂·mean_i lum(L_i)/lum(L̂)`，选中一个 lum 很小的候选时放大率就大），
// 而 à-trous 本该把它混掉。
//
// 把亮度权重摊开看（`rtgi_atrous.comp.slang:178`）：
//
//   `sigmaL = kSigmaLumaK·sqrt(var) + kSigmaLumaEps = 0 + 1e-3`
//   `w *= exp( −(dl·dl) / (2·sigmaL²) )`   ⟹ |dl| ≳ 3e-3 的邻居权重直接归 0
//
// 也就是 var=0 **不是**"更敢混"，而是**几乎不混**：只有几乎等亮的邻居参与平均。
// ⚠ `rtgi_atrous.comp.slang` 里那句 eps 注释「不会把该混的挡掉」成立的前提是**输入已收敛**
//   （dl 本来就小），本臂不满足那个前提 —— 这也是为什么它没拦住这个坑。
//
// 写进真方差之后 σ_l 由数据开：火点像素 var 大 → 敢混 → 被邻居平均掉；
// 收敛像素 var 小 → 保持锐利。**第 1.5 段的目标就是让滤波器先工作起来**，不追求画质。
//
// 🔴 不许为了压火点在这里 clamp var 或调 eps —— 那会把"滤波器有没有在工作"这个待验命题
// 变成常数选择。判据 = `rtgi_fixed` 的逐像素标准差与 >10 的像素占比（见任务报告）。
//
// ## 天空 / 无效 reservoir：两图写全零
//
// 两条独立判据都要写零，缺一不可：
//  ① `d >= kFarDepth`（没有接收面，与 trace/temporal/à-trous 同一个 `kFarDepth`）；
//  ② `M == 0`（init 写了空 reservoir；或理论上不可达的"整像素无候选"）。
// 写零 = 消费者按 a=0/rgb=0 判无贡献，与 trace 的天空分支逐字同值。
// 🔴 ② 不能省：`restirGiUnpack` 把 `M` 从 img1.w 的 float 读回来，未初始化 texel 会解出
// 一个 `M != 0` 的"有效"reservoir，而它的 radiance/weightSum 也是垃圾 —— 那正是
// 「画面某些像素随机亮一块、重启就换位置」的形态。本 pass 的守卫让 init 的"天空写零"
// 即使漏了也只是白跑，而不是产出垃圾。
//
// ## 天空亮格的确定性 NEE 项（第 5 刀；生产段自带，无独立门）
//
// 现象：本臂的太阳格是**随机候选**（init 沿半球追射线，命中天空就查表），那一格占全天空通量
// 约 46% 却只占 0.09% 的立体角 ⟹ 它只在"这一帧恰好有射线朝天"时进来，逐帧来去 = 交付面上
// 一片暖黄色的小点火点（实测读数 → `build/rgl/restir_gi/stage4/stage4.md`）。
// 治法与对照臂的 `rtgi_skynee` 同一条：**把那一格从随机采样里拿掉，改成每像素一根确定性的
// 阴影射线**。确定性的意思是它的逐帧方差恒为 0（连帧号都不吃）。
//
// ### 为什么加在本 pass 而不是新插一条 pass（任务书让二选一，这里记选边理由）
//
//  ① 本 pass 写的 `rtgi_fixed` / `rtgi_fixed2` 就是**与对照臂共享的那条接缝**（à-trous 三轮
//     与 upsample 零改动的全部依据）。项加在这里 ⟹ **图零改动**：不新增附件、不新增 pass、
//     不改 à-trous 的输入。对照臂把 NEE 放在 trace 与 temporal 之间，也仍在 fixed 之前
//     ⟹ 两条臂都把 NEE 落在"进 à-trous 之前"这同一条边界上（任务书的要求）。
//  ② 反过来，"resolve 之后再插一条 pass 写新的 fixed"必须让 à-trous 的输入按门切换
//     ⟹ 去噪尾有两种图形态，而"两条臂共享去噪尾"正是 A/B 读数可归因的前提。
//  ③ 二阶矩顺手就对：A 是**零方差**的确定项 ⟹ `m2 = (L_B + L_A)² + var_B`，à-trous 从
//     `m2 − m1²` 解出来的仍是 B 那一份散布，`.x` 那格不用跟着改（它本来就是 B 候选集的方差）。
//
// ### 划分契约（与 旧天空 NEE pass（已退役） 是同一条契约的两半，不许单独改一半）
//
// A = 启动期挑出的通量最大格，B = 其余。`restir_init` 换绑 **B-only 表**（A 格 meanRGB 已零）
// ⟹ reservoir 只覆盖 B；本 pass 对 A 做单格求积 `E_A = L_A·cosθ·Ω_A` 再 `toRadiance` 加回来。
// 🔴 两边必须吃**同一次判定**：唯一读点 = `registerRestirProduction` 里那一处
// `slots.skyNee.enabled`（烘焙启动期结果，门关与"无集中亮源"都是 false）。任何一半单独改
// 都会双计或漏计，症状是整体偏亮/偏暗一个与内容成比例的常数。
// 🔴 方向/辐亮度/立体角**不在本文件算**，全走 push（C++ 侧唯一填充点 = `skyNeeSunPayload`）。
//
// ### π 契约
//
// `E_A` 是**辐照度**，进链必须过 `rtgi_units::toRadiance`（π 的唯一出处）。本文件**不许**
// 出现 π 字面量，也不许把 `E_A` 直接写进 `g_out`（那是亮 π 倍）。
//
// ### 天空像素不补
//
// 两条写零的守卫（`d >= kFarDepth` / 空 reservoir）都在 NEE 之前 return —— 屏幕上朝天的那一
// 片是背景本身，亮度由 light.frag 的 skybox 分支负责，与 GI 是两条路（在这里加 = 双计）。
// 这一条与 `rtgi_skynee` 的天空分支逐字同意。
//
// ## 🔴 hitDist：本 pass 是写者，而任务单原本指着 `rtgi_trace`（P1，2026-11-17）
//
// 去噪尾（`rtgi_denoise_pack`）的 `.w` 要真命中距离，而它自己不追射线 ⟹ 得有人把米制距离交到图上。
// 任务单写的是"`rtgi_trace` 的 RayQuery 已经知道命中 t" —— 这句话在**对照臂**成立，但尾与对照臂
// **互斥**：`rtgi.denoise_shape` 蕴含 `rtgi.restir`（`computeFeatureActivation` 判、`compileFeatures` 拒启动），而 restir 臂
// **替换掉整条生产段**（trace / skynee / temporal / history_fix 四条 pass 根本不在图里，见
// `:decorate_rtgi` 头注释那两条臂）。所以尾存在时 `rtgi_trace` 不可能当写者。
//
// 换成 `restir_resolve` 之后**一个字节都不用多追**：final 那一步为了 final visibility 已经拿着
// 被选中样本的世界位置，`length(reservoir.hit.point − P_rt)` 就是同一个距离（P_rt = P 搬进
// 样本所在的 RT 空间，债-210；本刀之前它只在
// `splitSpecular` 那一支里算过一次，见文件末尾）。语义差异也说清：trace 的 t 是"这条射线打到哪"，
// 本 pass 交的是"**RIS 选中的那条**候选打到哪"—— 对下游（去噪器把 `.w` 读成"这一格 L 来自多远"）
// 后者才是对的口径，前者是逐候选的、还要再平均一次才能用。
//
// 值域 = [0, tMax]，哨兵 = **`push.tMax`**（天空 / 空 reservoir 两处早退与"射线未命中"同一枚值；
// `tMax` 是装配层那枚 1000 m 占位远界，与 trace **同一个数**，否则"trace 打不到而 NEE 打到了"
// 会静默改能量，见 push 那条注释）。唯一读者 = `rtgi_denoise_pack`：它做归一化（`denoiseNormHitDist`
// 单一来源）后写进 `rtgi_denoise_radiance.w`，而天空格由 pack 自己判 valid 写 0（本 pass 的哨兵
// 只在**有接收面**的格上有意义）。
//
// ## 绑定面（避让 `scene.slang` 的 22 起整段号）
//
//   0 = depth（全分辨率）        1 = img0   2 = img1   3 = img2
//   4 = RW `rtgi_fixed`          5 = RW `rtgi_fixed2`
//   6 = `restir_temporal_meta`（temporal 透传的候选集样本方差，字段契约 → restir_gi.slang）
//   7 = g_normal（全分辨率 oct 法线；final visibility 与 NEE 共用）
//   8 = TLAS（final visibility + NEE 的阴影射线，与 trace/烘焙/init/temporal 同一枚，不另建）
//   9 = gbuffer_albedo          10 = gbuffer_metalrough（final 的 BRDF；2026-11-11 加）
//  11 = imgInit0  12 = imgInit1  13 = imgInit2  14 = imgInitMeta（规格 final MIS 的 initial
//      sample reservoir = 本帧 `restir_init` 刚写的四张，与 1..3 同规格）
//  15 = RW `rtgi_hitdist`（**原始世界米制**命中距离，`.x` 存值、`.gba` = 0；P1 2026-11-17 加）
//  18 = `RtgiProbeGridInstance` 实例几何表（MASK 判定取 UV 用；同 init 的槽，不另建）
//  19 = `RtgiProbeGridMask` 逐实例 MASK 判定输入（isMask / textureId / alphaCutoff）
//  20 = `Texture2D<float4> g_textures[]` 纹理段连续数组（`Load` 无 sampler，同 init/烘焙）
//      🔴 只在去噪尾存在时才有这条图：`push.outHitDist == 0` 时本文件**一次都不写**它，而节点体把
//         描述符**别名**到 `rtgi_fixed` 的 storage 槽（SPV 无条件声明 binding 15，mapping 必须覆盖
//         它，手法逐字同 `rtgi_atrous` 的 `g_len` 门关档）。
//      为什么这张图**存米制而不是归一化值** → 上面那节「hitDist：本 pass 是写者」。
//  16 = RW `rtgi_fixed_variance`（**diffuse 路**的方差落点；P2a 加、P2b 改载荷，门 `rtgi.denoise_split_tail`）
//      🔴 与 15 同形：SPV 无条件声明，`push.splitTail == 0` 时**一次都不写**，节点体把描述符
//         **别名**到 `rtgi_fixed2` 的 storage 槽。存在理由（为什么不能让 `g_out2` 继续装矩）
//         → `kRtgiFixedVarianceName` 声明处与 `docs/denoiser_replay_plan.md` §4。
//  22 / 35 = sceneHeader / rtgiParams（`sceneToRtSpace`：visibility 阴影射线起点 + final 方向
//            的接收面搬到样本所在的 RT 空间，债-210；V/N 是方向量，不搬）。

import restir_gi;   // RestirGiReservoir / restirGiUnpack / restirGiShade / restirGiFinalReflectedRadiance / restirGiIsValid
import rtgi_denoise_shape;  // denoiseNormHitDist（REBLUR 的命中距离归一化，单一来源）
import scene;       // worldFromDepth（binding 22 头区）+ octDecode + readSceneEyePos（GGX 的 V）
                    // + sceneToRtSpace（binding 35；与 RT 样本混算时才搬接收面）
import rtgi_units;  // toRadiance（E→L 的唯一换算点）
import rtgi_signal_grid;  // 信号网格 ↔ 渲染网格的换算本体（倍数不在本文件写死）
import material_transport;  // A3c：SurfaceMaterial / MaterialCompatibility 传输契约
import material_surface; // A3c：G-buffer 事实 + ObjectMaterialExt → 统一派生 SurfaceMaterial
import rtgi_probe_grid; // RtgiProbeGridMask/Instance + 共享 MASK 常量/判定/UV 取纹素
import rtgi_hit;        // rtgiHitUv（命中 UV，与 init / 烘焙同一份实现）

/// push constant（compute-push 反射管线提取，C++ 侧 = compute_push_types_generated 同名 struct）。
/// 布局 = 18 个 4B 槽、零 padding、72B；尺寸契约单一落点 = 反射生成物。
/// 🔴 后 8 格与 `RtgiSkyNeePush` 的 sun 段**逐字同形同序**（同一个划分的两个消费者），
/// 而 C++ 侧的填充只有 `skyNeeSunPayload` 一个函数（两处各写一份映射 = 迟早漂）。
/// 方向与辐亮度**拆成标量**而不是 `float3`：`float3` 的尺寸/对齐是编译器口径而不是契约声明
/// （逐字同 旧天空 NEE pass（已退役） 那条）。
struct RestirResolvePush
{
    uint  halfW;           // 输出图宽（= dispatch 覆盖的像素数，越界守卫）
    uint  halfH;           // 输出图高
    uint  fullW;           // 渲染网格宽（半→全纹素换算）
    uint  fullH;           // 渲染网格高
    float tMax;            // 阴影射线远界。🔴 与 trace / rtgi_skynee / restir_init 的 tMax
                           //   **同一个值**，否则"trace 打不到而 NEE 打到了"会静默改能量。
    float sunDirX;         // A 格重心方向（单位向量），启动期由天空表算好，逐帧常量。
    float sunDirY;
    float sunDirZ;
    float sunR;            // A 格 meanRGB（辐亮度 L，线性域）——**不是**辐照度，别在这里乘 Ω
    float sunG;
    float sunB;
    float sunSolidAngle;   // A 格立体角（sr）。E_A = L·cosθ·Ω 里的那个 Ω
    uint  sunEnabled;      // 0 = 门关或无集中亮源 ⟹ 整段不进，输出与本刀之前**逐位相同**
    // 0 = `g_out2` 写「O² + var·weightSum²」（自研 à-trous 的二阶矩）；1 = `g_out2` 写**原始 specular
    // 出射 radiance**。两种形态由节点体单点选择（位 1 原先只由已删除的厂商去噪尾驱动，
    // 自研装配恒传 0）；同一张 `rtgi_fixed2` 附件因此是**尾相关语义**，见
    // `render_graph_contracts.cppm` 的 `kRtgiFixed2Name` 注释。
    uint  splitSpecular;
    /// 1 = 写 `g_outHitDist`（本帧被选中样本到接收面的**原始世界距离**，单位米）；
    /// 0 = **一次都不写**（那条臂的图里没有 `rtgi_hitdist` 附件，节点体把本枚描述符**别名**到
    ///   `rtgi_fixed` 的 storage 槽——SPV 无条件声明 binding 15，mapping 就得覆盖它，
    ///   手法逐字同 `rtgi_atrous` 的 `g_len` 在门关档的别名）。
    /// 🔴 唯一决定点 = `render_graph_model.cppm::rtgiHitDistName(denoiseTail)`（装饰器按它申报附件与输出边、
    ///   装配层按它给本位）。它非空 ⟺ 本位 1 ⟺ 附件在图里，三处同一个函数；写成各判一次就是
    ///   本仓反复撞到的"图边指 A 而描述符指 B"。
    /// 值 0 时那一支**必须**根本不进写入（三处写点都在 `if` 里）：别名目标就是本 pass 自己的主输出，
    /// 门一错等于把距离盖进 `rtgi_fixed`（画面当场炸 = 响亮，不是静默）。
    uint  outHitDist;
    // P1.5（2026-11-17）：命中距离归一化的**米刻度** s（引擎单位 / 真实米），只在
    // `splitSpecular != 0`（外部厂商臂把 norm hitDist 写进 `rtgi_fixed2.a`）那一支被用到。
    // 🔴 与 `rtgi_denoise_pack` 的同名格**同一个活值**（`rtgi.denoise.hitdist_meter_scale`），
    //   两条消费路不一致 = 自研尾与外部臂对"多远算远"给出两个答案，P2 对撞失去可比性。
    //   放在结构体**末尾**：前面 15 格一格不许动（逐位判据，见 `test_compute_push_layout`）。
    float hitDistMeterScale;
    /// 1 = **自研尾的分通道档**（门 `rtgi.denoise_split_tail`，P2a 建、P2b 改载荷）：`g_out` 写
    /// `diffuseDemod`、`g_out2` 写 `specularDemod`（`.a` = 0）、`g_out3` 写 **diffuse 路**的方差（不是二阶矩；换算式在 `main` 末尾）。
    /// 0 = 本位**一次都不写** `g_out3`（那两档的图里没有 `rtgi_fixed_variance` 附件，
    /// 节点体把那枚描述符**别名**到 `g_out2` 的 storage 槽 ——
    /// 手法逐字同上面 `outHitDist` 与 `rtgi_atrous` 的 `g_len` 门关档）。
    /// 🔴 与 `splitSpecular` **互斥**：后者 = 外部厂商臂（`g_out2.a` 装归一化 hitDist、下游没有
    ///   二阶矩消费者）。本格刻意**不复用** `splitSpecular`：那一枚的语义已经是"外部臂"，把它
    ///   同时当两条臂的旗标 = 两条臂从此共用一个开关，而它们要写的东西不同。两枚同时配 true
    ///   = 装配前置**拒启动**（判点 `main_gi.cppm`，钳制 = 静默换档）。
    /// 🔴 P2b 刻意**不加新的 push 位**（例如 `splitVariance`）：本枚旗标为 1 的充要条件就是
    ///   "两张方差图都在图里"（唯一决定点见下条），多一枚旗标 = 多一个"一枚开一枚关"的
    ///   不可达状态要给它写静默语义。
    /// 🔴 唯一决定点 = `render_graph_model.cppm::rtgiFixedVarianceName(splitTail)`（装饰器按它申报附件与
    ///   输出边、装配层按它给本位），三处同一个函数，理由逐字同 `outHitDist` 那条。
    uint  splitTail;
    /// 实例数（= 颜色表长度 = 实例几何表长度，`rtgiHitUv` / MASK 表的越界护栏）。
    /// 追加在**末尾**（前 17 格偏移逐位不变，见 `test_compute_push_layout`）。
    uint  instanceCount;
};

[[vk::binding(0, 0)]] Texture2D<float> g_depth;
[[vk::binding(1, 0)]] Texture2D<float4> g_reservoir0;
[[vk::binding(2, 0)]] Texture2D<float4> g_reservoir1;
[[vk::binding(3, 0)]] Texture2D<float4> g_reservoir2;
[[vk::binding(4, 0)]] RWTexture2D<float4> g_out;
[[vk::binding(5, 0)]] RWTexture2D<float4> g_out2;
// 候选集的样本方差（temporal 透传 init 的那一份，`.x` = 方差的亮度）。
// 口径与"为什么不进 reservoir"→ restir_gi.slang。
[[vk::binding(6, 0)]] Texture2D<float4> g_variance;
// ── 第 5 刀：NEE 那一项要的两条（门关时也**恒绑**，见下面"为什么不做条件绑定"）──
[[vk::binding(7, 0)]] Texture2D<float2> g_normal;
[[vk::binding(8, 0)]] RaytracingAccelerationStructure g_tlas;
// ── 规格 final 的 BRDF 输入（2026-11-11 这一刀加的，口径逐字同 init 的 13/14）──
[[vk::binding(9, 0)]] Texture2D<float4> g_albedo;
[[vk::binding(10, 0)]] Texture2D<float4> g_metalrough;
// ── 规格 final MIS 的 initial sample reservoir（2026-11-11）──
// 规格从 DI 对次级面的着色读初始样本（§3.4 / §9 第 1、4 行）；本仓没有 DI/secondary G-buffer，
// 最近的可用来源 = `restir_init` 本帧刚写的初始 reservoir（K 个余弦候选 RIS 后的那一份）。
// 这是**已知偏离**（§9 第 4 行）：规格的 initial sample 是单条 DI 样本，我们是 K 候选 RIS 结果；
// 语义见 docs/restir_standard_adoption.md §2。四张图与 resolve 的 temporal/spatial 输入
// 同规格，节点体与图侧都用 `kRestirInitImageNames`。
[[vk::binding(11, 0)]] Texture2D<float4> g_initial0;
[[vk::binding(12, 0)]] Texture2D<float4> g_initial1;
[[vk::binding(13, 0)]] Texture2D<float4> g_initial2;
[[vk::binding(14, 0)]] Texture2D<float4> g_initialMeta;
// ── P1（2026-11-17 真 hitDist）：交给去噪尾的**原始世界米制**命中距离 ──
// 存米而**不**存归一化值（推导、值域、哨兵、唯一读者 → 文件头那节「hitDist：本 pass 是写者」）。
// 🔴 无条件声明（SPV 里恒有这条 binding），写不写由 `push.outHitDist` 决定 —— 与 `g_len` 同形。
[[vk::binding(15, 0)]] RWTexture2D<float4> g_outHitDist;
// ── P2a（2026-11-18 自研尾分通道档）：搬出 `g_out2` 的那张**方差**图（P2b 起 = **diffuse 路**）──
// 存在理由（`g_out`/`g_out2` 被两路 demod radiance 占用 ⟹ 不确定度没有落点，而 à-trous 的
// `var = max(0, m2 − m1²)` 三条输入边**同进同退**，少一路就是那条白墙）→
// `docs/denoiser_replay_plan.md` §4 与 `kRtgiFixedVarianceName` 声明处。载荷不是二阶矩而是
// **本路交付域的方差**（比门关档的 `g_out2` 少一个 `O·O`，P2b 起还要再乘 `(diffuseO/O)²`），
// 少了什么、为什么少 → 下面 binding 17 的声明处与 `main` 末尾那对写点。
// 🔴 无条件声明（SPV 里恒有这条 binding），写不写由 `push.splitTail` 决定 —— 与 15 同形。
[[vk::binding(16, 0)]] RWTexture2D<float4> g_out3;
// A3c：当前像素 objectIndex（gbuffer_position.w）；材质扩展表经 material_surface binding 54。
[[vk::binding(17, 0)]] Texture2D<float4> g_position;
// A3c：final visibility / NEE 射线的 MASK alpha-test 重打（与 restir_init 绑定同一批槽，
// 不另建第二份表；实例几何表取命中 UV，掩码表判 alpha-test，纹理段连续数组取 texel）。
[[vk::binding(18, 0)]] StructuredBuffer<RtgiProbeGridInstance> g_instances;
[[vk::binding(19, 0)]] StructuredBuffer<RtgiProbeGridMask> g_masks;
[[vk::binding(20, 0)]] Texture2D<float4> g_textures[];
// 第 21 条：hit 实例静态材质表（透射面穿透判据；与 init / 烘焙同一份记录）。
[[vk::binding(21, 0)]] StructuredBuffer<RtgiProbeGridColor> g_colors;

[[vk::push_constant]] RestirResolvePush push;

// NEE 阴影射线的自交地板与位选择：**逐字同** 旧天空 NEE pass（已退役） 的 kNeeTMin /
// kNeeRayFlagsNone（1mm 与 RAY_FLAG_NONE + 判 `!= COMMITTED_TRIANGLE_HIT`）。
// 🔴 两条臂的"这一格被挡住了吗"必须是同一个判据，否则同一根射线下 legacy 收到 A 格的光而
//   restir 收不到（或反之），两条臂的能量读数就不可比 —— 而画面照动、VVL 照静默。
// 🔴 尺度裁决 = **米**（0.001 = 1 mm 本意；归一前实际 10 cm）。判定全文与「为什么不改成 sceneRadius 比例」
//    → `rtgi_probe.comp.slang::kProbeTMin`（本族 10 枚 tMin 的权威位）。
static const float kNeeTMin = 0.1;   // 本族 tMin = 0.1 m（权威位 rtgi_probe.comp.slang::kProbeTMin）
static const uint kNeeRayFlagsNone = 0u;

// final visibility 的自交地板：同 NEE / temporal / spatial 的 1mm。
// 🔴 尺度裁决 = **米**（0.001 = 1 mm 本意；归一前实际 10 cm）。判定全文与「为什么不改成 sceneRadius 比例」
//    → `rtgi_probe.comp.slang::kProbeTMin`（本族 10 枚 tMin 的权威位）。
static const float kFinalVisTMin = 0.1;   // 本族 tMin = 0.1 m（权威位 rtgi_probe.comp.slang::kProbeTMin）

// 天空判据：逐字同链上其余 pass 的 kFarDepth（两边必须同一个数，理由在 rtgi_temporal 那条注释里）。
static const float kFarDepth = 0.9999;

/// 命中实例的 MASK alpha-test 判定（与 rtgi_probe_grid / restir_init 同口径：
/// UV→texel 走共享 `rtgiMaskTexel`，判定走共享 `rtgiMaskAccept`）。
/// 未越界实例或无纹理按**接受**处理（与 `RtgiProbeGridMask` 的白纹理回落口径一致）。
/// @param idx  命中实例 @param prim 命中三角形 @param bary 硬件重心坐标
/// @return true = 命中被接受（遮挡 / 收集）；false = alpha-test 拒绝，调用方继续重打
bool restirResolveMaskAccept(uint idx, uint prim, float2 bary)
{
    if (idx >= push.instanceCount)
        return true;
    const RtgiProbeGridMask m = g_masks[idx];
    // 非 MASK / 无纹理按不透明算，且**不**做 UV 采样（遮挡/NEE 射线命中不透明几何是常态，
    // 没必要为一条 alpha-test 判不用的纹理付 Load 代价）；与 `rtgiMaskAccept` 的短路同语义。
    if (m.isMask == 0u || m.textureId == 0xFFFFFFFFu)
        return true;
    const float2 hitUv = rtgiHitUv(g_instances, push.instanceCount, idx, prim, bary);
    const uint texId = NonUniformResourceIndex(m.textureId);
    uint tw = 1u, th = 1u;
    g_textures[texId].GetDimensions(tw, th);
    const int2 pix = rtgiMaskTexel(hitUv, tw, th);
    const float4 baseTexel = g_textures[texId].Load(int3(pix, 0));
    return rtgiMaskAccept(m, baseTexel.a);
}

[shader("compute")]
[numthreads(8, 8, 1)]  // 与图侧装饰器申报的 workgroup 逐字一致（同链 8×8）
void main(uint3 tid : SV_DispatchThreadID)
{
    // 边界：越界写 storage image 是内存破坏。**必须**早退（同链上其余 pass）。
    if (tid.x >= push.halfW || tid.y >= push.halfH)
        return;

    const int2 px = int2(tid.xy);
    const int2 gpix = rtgiSignalFullPix(px);  // 信号格 → 渲染格：取块左上渲染纹素（倍数的唯一来源 = rtgi_signal_grid.slang）
    const float d = g_depth.Load(int3(gpix, 0));

    // 判据 ①：天空。两图写全零（没有接收面，GI 量没有定义）。
    if (d >= kFarDepth)
    {
        g_out[px] = float4(0.0, 0.0, 0.0, 0.0);
        g_out2[px] = float4(0.0, 0.0, 0.0, 0.0);
        // P1：hitdist 的三处写点之一（另两处 = 空 reservoir / 正常出口）。**每处都在门内**：
        // 门关档这张描述符别名到 `g_out` 自己，漏一处判据就是把距离盖进 `rtgi_fixed`。
        // 天空写**哨兵**（= tMax，"射线没有东西可打"与"打到了远界"在下游同一个读数）而不是写 0：
        // 0 在下游的读法是"命中就在接收面上"，那是把天空说成一个贴脸的面。
        // ⚠ pack 那侧对天空**另有**一道 valid 判据（它自己读 depth），会写 0 而不读这一格；也就是说
        //   天空哨兵今天实际无人读。写它仍然对：两处的天空判据不必同一条，而"谁读它"要说清。
        if (push.outHitDist != 0u)
            g_outHitDist[px] = float4(push.tMax, 0.0, 0.0, 0.0);
        // P2a：搬走后的矩在这里写**零**，与同两支早退里 `g_out2` 的零逐字同值（天空 / 空 reservoir
        // 没有不确定度可传）。判据同 hitdist：**每处都在门内**。
        // P2b：两路各写一张（同一个零值，但**两处都要写** —— 少一处 = 那张图在这些格上从未被
        // 写过，半分辨率附件首帧的残值直接进 à-trous，而画面"看着还行"）。
        if (push.splitTail != 0u)
        {
            g_out3[px] = float4(0.0, 0.0, 0.0, 0.0);
        }
        return;
    }

    // 判据 ②：空 reservoir。
    const RestirGiReservoir reservoir = restirGiUnpack(
        g_reservoir0.Load(int3(px, 0)),
        g_reservoir1.Load(int3(px, 0)),
        g_reservoir2.Load(int3(px, 0)));
    if (!restirGiIsValid(reservoir))
    {
        g_out[px] = float4(0.0, 0.0, 0.0, 0.0);
        g_out2[px] = float4(0.0, 0.0, 0.0, 0.0);
        // P1：同上空 reservoir 走**同一枚哨兵**（"没有选中任何候选"与"打不到"对下游是同一个读数）。
        if (push.outHitDist != 0u)
            g_outHitDist[px] = float4(push.tMax, 0.0, 0.0, 0.0);
        if (push.splitTail != 0u)   // P2a：同上，空格的**方差**也写零（无信号 = 无不确定度）
        {                           // P2b：两路各一张，同一个零值，两处都写（理由见上一处早退）
            g_out3[px] = float4(0.0, 0.0, 0.0, 0.0);
        }
        return;
    }

    // ── 本像素的 primary 接收面 + 材质 + 元数据（final / visibility / NEE 共用，只算一次）──
    // uv 取**所读 depth 纹素自己的中心**（不是半分辨率像素中心），逐字同 trace/skynee。
    const float2 uv = (float2(gpix) + 0.5) / float2(float(push.fullW), float(push.fullH));
    const float3 N = octDecode(g_normal.Load(int3(gpix, 0)).xy);
    const float3 P = worldFromDepth(uv, d);
    // 接收面 P 住渲染空间（V / sceneViewDepth 要它）；与 reservoir 的 RT 样本相减/作射线
    // 起点时一律用 P_rt（债-210，空间契约 → restir_gi.slang 文件头）。
    const float3 P_rt = sceneToRtSpace(P);
    // binding 6 = temporal 透传的元数据图：`.x` 方差、`.z` sky flag。
    const float4 meta = g_variance.Load(int3(px, 0));
    // 材质与 V（GGX 的两条新入参）。材质取**与 P/N 同一个纹素**（块左上），口径逐字同
    // init/temporal/spatial；V = 表面指向相机，逐字同 `light.frag` 的 `normalize(eyePos - P)`。
    const float4 metalrough = g_metalrough.Load(int3(gpix, 0));
    const uint objectIndex = uint(g_position.Load(int3(gpix, 0)).w + 0.5);
    const RestirGiMaterial material = restirGiMakeMaterial(surfaceMaterialFromExt(
        g_albedo.Load(int3(gpix, 0)).rgb, metalrough, readSurfaceMaterialExt(objectIndex)));
    const float3 V = normalize(readSceneEyePos() - P);

    // ── final shading（规格口径：出射 radiance）─────────────────────────────────────────
    // 🔴 `restirGiFinalReflectedRadiance` = `BRDF · (radiance·weightSum) · visibility`，
    //   与 target 侧共用同一条 `restirGiBrdfTimesNoL`（两侧分叉 = 方差收益全丢，见那份注释）。
    //   本函数**没有** p̂：2026-11-11 之前这里是 `restirGiShade(r) * pHat`（p̂ = cos/π），
    //   乘它是因为旧口径要输出**入射** L 而 target 里含一个 p。现在 target 不含 p、
    //   输出是**出射** radiance，那一乘整个从链上消失 —— 留着它就是双乘一个 cos/π。
    //   天空样本的方向逐字还原自存储法向（`sky` 来自元数据 `.z`），不是拿那个 tMax 假点做 normalize。
    // ⚠ `shade` 现在**不是 const**：final visibility 要把它清 0（A 格那一项是**另加**的，
    //   见下面那段），而 `g_out2` 的 `O·O` 用的是**最终 O** —— 这是对的，见文件头二阶矩那条。
    const bool sky = restirGiUnpackSkyFlag(meta);
    // ── final visibility（规格 §3.4 / §5.2 的 `enableFinalVisibility`）：对**被选中**的那一条追一根 ──
    // Basic 模式不在 temporal/spatial 里逐样本追（见两份文件头）；这里只追选中样本，避免
    // 历史/邻居样本在换机位后被当成可见（规格 §8 第 4 行承认的 visibility reuse 偏置的另一半）。
    // 天空样本走存储方向（`restirGiSampleRay` 内部），不是拿假点位置当终点。
    // 🔴 visibility 走**参数**进 final（乘在 radiance 上），照规格 §3.4 `radiance *= visibility`
    //   的位置。BRDF 对 radiance 线性，与"算完再乘"逐式等价，但规格是前者，照它写。
    float visibility = 1.0;
    RayDesc visRd;
    if (restirGiSampleRay(P_rt, reservoir.hit.point, reservoir.hit.facing, sky, kFinalVisTMin,
            push.tMax, visRd))
    {
        // MASK alpha-test 重打：被拒则从 t+ε 继续，命中已接受几何才判遮挡。
        // 🔴 不能用 RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH（在第一块被 MASK 拒绝的三角形
        // 处终止 = 看不到后面的不透明表面），必须 RAY_FLAG_NONE 按距离继续。
        float tStart = visRd.TMin;
        for (uint attempt = 0u; attempt < kRtgiMaskMaxAttempts + kRtgiTransmissionMaxHits; ++attempt)
        {
            if (tStart >= visRd.TMax)
                break;
            RayDesc visTry = visRd;
            visTry.TMin = tStart;
            RayQuery<RAY_FLAG_NONE> vq;
            vq.TraceRayInline(g_tlas, RAY_FLAG_NONE, 0xFFu, visTry);
            vq.Proceed();
            if (vq.CommittedStatus() != COMMITTED_TRIANGLE_HIT)
                break;
            const uint hitIdx = vq.CommittedInstanceIndex();
            if (hitIdx < push.instanceCount)
            {
                const RtgiProbeGridColor tc = g_colors[hitIdx];
                if (materialIsTransmissive(tc.behaviorFlags, tc.transmission))
                {
                    tStart = vq.CommittedRayT() + kRtgiMaskRayEpsilon;
                    continue;
                }
            }
            const bool accept = restirResolveMaskAccept(hitIdx,
                vq.CommittedPrimitiveIndex(), vq.CommittedTriangleBarycentrics());
            if (accept)
            {
                visibility = 0.0;
                break;
            }
            tStart = vq.CommittedRayT() + kRtgiMaskRayEpsilon;
        }
    }
    // ── 规格 final MIS（§3.4）：final reservoir 与 initial sample 按
    //    `restirGiMisWeight` 的三次方启发式混合。initial 来源 = `restir_init` 本帧的四张。
    const RestirGiReservoir initial = restirGiUnpack(
        g_initial0.Load(int3(px, 0)),
        g_initial1.Load(int3(px, 0)),
        g_initial2.Load(int3(px, 0)));
    const bool initialValid = restirGiIsValid(initial);
    const bool initialSky = restirGiUnpackSkyFlag(g_initialMeta.Load(int3(px, 0)));
    const float3 diffuseScale = material.diffuseBase;
    float3 O;
    float3 diffuseO = float3(0.0, 0.0, 0.0);
    float3 specularO = float3(0.0, 0.0, 0.0);
    if (initialValid)
    {
        const float3 finalDir = restirGiSampleDir(
            reservoir.hit.point, reservoir.hit.facing, sky, P_rt);
        const float3 initialDir = restirGiSampleDir(
            initial.hit.point, initial.hit.facing, initialSky, P_rt);
        const RestirGiBrdfSplit finalTrue = restirGiBrdfSplit(N, V, finalDir, material);
        const RestirGiBrdfSplit initialTrue = restirGiBrdfSplit(N, V, initialDir, material);
        RestirGiMaterial roughMaterial = material;
        roughMaterial.roughness = max(material.roughness, 0.3);  // 规格 §5.2 的 kMISRoughness
        const RestirGiBrdfSplit finalRough = restirGiBrdfSplit(N, V, finalDir, roughMaterial);
        const RestirGiBrdfSplit initialRough = restirGiBrdfSplit(N, V, initialDir, roughMaterial);
        const float finalWeight = 1.0 - restirGiMisWeight(
            finalRough, finalTrue, material.diffuseBase);
        const float initialWeight = restirGiMisWeight(
            initialRough, initialTrue, material.diffuseBase);
        const float3 finalRadiance = restirGiShade(reservoir) * visibility;
        const float3 initialRadiance = restirGiShade(initial);
        // 自研尾的 `O` 保持**逐位同**改前算式（它是 `rtgi_fixed` 的唯一写者，背后挂着
        // 逐位锚与 à-trous 的二阶矩）；拆分量只服务 `g_out2` 的 specular 模式。
        O = (finalTrue.diffuse * diffuseScale + finalTrue.specular)
                * finalRadiance * finalWeight
            + (initialTrue.diffuse * diffuseScale + initialTrue.specular)
                * initialRadiance * initialWeight;
        diffuseO = finalTrue.diffuse * finalRadiance * finalWeight
            + initialTrue.diffuse * initialRadiance * initialWeight;
        specularO = finalTrue.specular * finalRadiance * finalWeight
            + initialTrue.specular * initialRadiance * initialWeight;
    }
    else
    {
        // 🔴 P2a 第 2 步：本支的条件从 `splitSpecular != 0` 放宽成"任一拆档"。只放宽外部臂那条
        //   的话，分通道档在 initial 无效的像素上会拿到 `diffuseO = specularO = 0` ⟹ `g_out` 写零
        //   （症状 = 画面上一片与材质无关的黑斑，而 `O` 那一支仍然算完、无人读它）。
        //   `else` 支（自研出厂档）**一字未动** ⟹ 它的 `O` 与本步之前逐位相同。
        if (push.splitSpecular != 0u || push.splitTail != 0u)
        {
            const RestirGiBrdfSplit split = restirGiFinalReflectedSplit(
                reservoir, visibility, sky, P_rt, N, V, material);
            diffuseO = split.diffuse;
            specularO = split.specular;
            O = split.diffuse * diffuseScale + specularO;
        }
        else
        {
            O = restirGiFinalReflectedRadiance(reservoir, visibility, sky, P_rt, N, V, material);
            specularO = float3(0.0, 0.0, 0.0);
        }
    }

    // ── 天空亮格 A 的显式贡献（生产段自带；契约与判据见文件头）─────────────────────
    // 判据关掉时整段不进 ⟹ 本 pass 的算术与本刀之前**逐位相同**（不是"等价"：加零不改任何
    // 有限浮点值，而 restirGiShade 的三条分支只写有限值）。
    if (push.sunEnabled != 0u)
    {
        // 天空表（A 格 push 载荷）建表时已乘一次 envIntensity（与 B 格同一张表），这里直接用。
        const float3 sunDir = float3(push.sunDirX, push.sunDirY, push.sunDirZ);
        const float cosTheta = max(0.0, dot(N, sunDir));
        // 背向 A 格的表面收不到它。🔴 这条判据与 `rtgi_skynee` 同一条：B-only 表那边，余弦
        // 采样也永远不会朝那个方向打出去（pdf 含 cosθ）⟹ 两侧同判据 = 不漏不重。
        if (cosTheta > 0.0)
        {
            RayDesc rd;
            rd.Origin = P_rt;         // 渲染相对点 → 冻结 TLAS 的 RT 空间（债-210）；
                                      // 不自交地板靠 TMin，不靠沿法向抬原点（逐字同 skynee）
            rd.Direction = sunDir;    // 逐像素同一个方向 ⟹ 确定性是本项的定义而非要求
            rd.TMin = kNeeTMin;
            rd.TMax = push.tMax;

            // 与 final visibility 同一套 MASK alpha-test 重打（被拒则 t += ε 继续；
            // 超过 kRtgiMaskMaxAttempts 按未遮挡处理，与烘焙/init 同口径）。
            bool blocked = false;
            float tStart = rd.TMin;
            for (uint attempt = 0u; attempt < kRtgiMaskMaxAttempts + kRtgiTransmissionMaxHits; ++attempt)
            {
                if (tStart >= rd.TMax)
                    break;
                RayDesc rdTry = rd;
                rdTry.TMin = tStart;
                RayQuery<RAY_FLAG_NONE> q;
                q.TraceRayInline(g_tlas, kNeeRayFlagsNone, 0xFFu, rdTry);
                q.Proceed();
                if (q.CommittedStatus() != COMMITTED_TRIANGLE_HIT)
                    break;
                const uint hitIdx = q.CommittedInstanceIndex();
                if (hitIdx < push.instanceCount)
                {
                    const RtgiProbeGridColor tc = g_colors[hitIdx];
                    if (materialIsTransmissive(tc.behaviorFlags, tc.transmission))
                    {
                        tStart = q.CommittedRayT() + kRtgiMaskRayEpsilon;
                        continue;
                    }
                }
                const bool accept = restirResolveMaskAccept(hitIdx,
                    q.CommittedPrimitiveIndex(), q.CommittedTriangleBarycentrics());
                if (accept)
                {
                    blocked = true;
                    break;
                }
                tStart = q.CommittedRayT() + kRtgiMaskRayEpsilon;
            }
            // 命中已接受几何 = A 格被挡住，贡献 0（**不是**打折：单格求积没有半影概念）。
            if (!blocked)
            {
                // E_A = L_A · cosθ · Ω_A（辐照度）；/π 由 toRadiance 做，这一处是本项**唯一**
                // 的 π 相关运算，别在外面再乘/除一次。
                const float3 E = float3(push.sunR, push.sunG, push.sunB)
                    * (cosTheta * push.sunSolidAngle);
                // 🔴 2026-11-11 起这一项**也要过 BRDF**：`toRadiance(E)` 给的是 A 格沿 sunDir
                // 的**入射** radiance，而本 pass 的产物是**出射** radiance。旧版直接 `L +=` 是
                // 对的（那时 L 就是入射口径，BRDF 由消费者统一乘）；现在消费者不乘了，
                // 这里不过 BRDF = 那一格**少乘一个 BRDF**（暗一个与材质成比例的量），
                // 而画面照动、不报错。走 `restirGiBrdfTimesNoL` 本体而不是
                // `restirGiBrdfReflectedRadiance`：A 格的方向是 push 给的 sunDir，
                // 不是从样本位置反推的（拿假点做 normalize 会偏，见 `restirGiSkyDir`）。
                const float3 sunL = toRadiance(E);
                const RestirGiBrdfSplit sunBrdf = restirGiBrdfSplit(N, V, sunDir, material);
                O += sunL * (sunBrdf.diffuse * diffuseScale + sunBrdf.specular);
                diffuseO += sunL * sunBrdf.diffuse;
                specularO += sunL * sunBrdf.specular;
            }
        }
    }

    // a 通道：对照臂在这里存**历史长度**（`rtgi_history_fix` 拿它算置信度），而本臂没有历史
    // ⟹ 写 0 明确"这里没有第二个真相"。唯一读者 `rtgi_history_fix` 在本臂**不在图里**，
    // 所以这个 0 今天无人读；写 0 而不是写 M 是为了不让它被误读成"历史长度 = 4"。
    // ── 两档通道语义（两枚旗标 `splitSpecular` / `splitTail`，互斥由装配前置保证）──
    //   自研出厂：`g_out = (O, 0)`、`g_out2 = (O² + var·weightSum², 0)`、`g_out3` 不写。
    //   自研分通道：`g_out = (diffuseDemod, 0)`、`g_out2 = (specularDemod, 0)`、
    //              `g_out3 = (diffuse 路的方差, 0)`（**不是二阶矩**，理由见下面那处写点）。
    //   （厂商去噪那一档的 `g_out2.a = normHitDist` 随 vendor 尾一起删除，2026-11-20。）
    //   `diffuseDemod` 是**不含 albedo** 的 `Λ·L`，`specularDemod` 已除 `F0`；adapter 直接
    //   转 YCoCg，不再做除法（除法放这里 = 用同一个样本的 BRDF，不会在材质边缘错配）。
     //   ⚠ `splitTail` 这一档下面另有**两条**写点（`g_out2` 的 else-if 与 `g_out3`），
     //   别把上面几行当成"第三档只多一张图"读 —— 那是 P2a 的形态。
    const float3 F0 = material.specBase;
    const float3 specularDemod = specularO / max(F0, float3(0.01, 0.01, 0.01));
    // 🔴 三档而不是两档（P2a 第 2 步）：外部臂（`splitSpecular`）与自研分通道档（`splitTail`）
    //   都要 `g_out = diffuseDemod`，但 `g_out2` / `g_out3` 的语义不同（见下面那两段）。
    //   `splitSpecular` 的驱动门（vendor 去噪尾）已于 2026-11-20 删除，装配层恒传 false
    //   （`main_gi.cppm`），所以今天不会与 `splitTail` 同时为 1；push 位保留只为 layout。
    g_out[px] = (push.splitSpecular != 0u || push.splitTail != 0u)
        ? float4(diffuseO, 0.0) : float4(O, 0.0);
    // ── 二阶矩 = O² + var·weightSum² ──
    // à-trous 那侧算的是 `var = max(0, m2 − m1²)`（逐通道），所以这里**必须**把方差加进 m2
    // 而不是只写 `O·O`：只写 `O·O` 会让它解出 0（第一版那个病），只写 var 会让它解出负数
    // （clamp 到 0，同一个病）。
    // 加完之后逐通道都拿到同一个标量方差（init 存的是方差的**亮度**，因为 à-trous 的 σ_l
    // 吃的正是 `dot(var, lumaCoef)`，逐通道存储没有额外信息量），`dot(·, lumaCoef)` 权值和为 1
    // ⟹ 恢复出的 σ_l² 恰等于那个标量。
    // 域与刻度：`var` 是 init 在**出射域**（`BRDF·L`）算出的逐通道样本方差；本 pass 乘
    // `weightSum²` 搬到 `O` 的刻度（方差是二次量）。隔离读数与代价 → 文件头「二阶矩」那条。
    // `visibility` 刻意不进这个乘子：不可见像素 `O = 0` 但 `var > 0` 要保留"这里不确定"。
    // ⚠ 精度口径：`rtgi_fixed` 是 rgba16_sfloat 而 `rtgi_fixed2` 是 rgba32_sfloat，于是
    //   `m1·m1` 与这里的 `O·O` 差一个 fp16 舍入（O≈1 时约 1e-3，与 à-trous 的 eps 同量级）。
    //   **对照臂同样吃这个差**（它的 fixed 也是 fp16），所以两臂可比、本刀不引入新误差源；
    //   真要收它，改的是 fixed 的格式而不是这里。
    const float var = restirGiUnpackVariance(meta);
    const float varScale = reservoir.est.weight * reservoir.est.weight;
    // 厂商去噪器的 hitDist：用被选中样本（final reservoir）到接收面的世界距离，按其
    // `REBLUR_FrontEnd_GetNormHitDist` 归一化。自研尾不读 `.a`，仍写 0（保持 `.a` 语义不变）。
    float normHitDist = 0.0;
    // 🔴 这一行从 `if (push.splitSpecular != 0u)` 里**提到外面**（P1：两条臂都要用同一个距离）。
    // 提出来不是"顺手复用"，是把一份量收敛成一个落点：外部尾要归一化值、自研尾要米制值，两者
    // **必须**是同一个 `length(...)`，否则两条尾对撞时差里会掺进"两处算术不同"这一项。
    // 逐位性：`sky ? push.tMax : length(...)` 这个式子本身一字未动，只是求值点从门内移到门外。
    // 代价 = 门关档多算一次 `length`（每像素一次，无分支），换来的是两臂同一条距离。
    // 命中距离 = RT 样本 − RT 接收面（债-210；混用渲染空间 P 会偏一个 rtgiGridShift）。
    const float hitDist = sky ? push.tMax : length(reservoir.hit.point - P_rt);
    // P1 第三处写点：`.x` = 米制、`.gba` = 0（半分辨率 RGBA16F；写四格是为了与另外两张输出同形，
    // 而不是留两格未定义）。天空/未命中已经在两处早退里写同一枚哨兵。
    if (push.outHitDist != 0u)
        g_outHitDist[px] = float4(hitDist, 0.0, 0.0, 0.0);
    if (push.splitSpecular != 0u)
    {
        normHitDist = denoiseNormHitDist(hitDist, sceneViewDepth(P), material.roughness,
            push.hitDistMeterScale);
        g_out2[px] = float4(specularDemod, normHitDist);
    }
    else if (push.splitTail != 0u)
    {
        // 自研分通道档：`g_out2` 让给 specularDemod（与外部臂同一个量，但 `.a` **不**装
        // normHitDist —— 自研尾的 hitDist 走 `rtgi_hitdist` 原件 + pack，这张图的 `.a` 无人读，
        // 写 0 明确"这里没有第二个真相"。除法仍在本 pass 做（同一个样本的 F0，不在半分辨率
        // 材质上重算，理由逐字同外部臂那两条）。
        g_out2[px] = float4(specularDemod, 0.0);
    }
    else
    {
        g_out2[px] = float4(O * O + var * varScale, 0.0);
    }
    // ── P2a 分通道档：`g_out3` = **纯方差**（不是二阶矩）──
    // 🔴 为什么不沿用上面 else 支那一行 `O·O + var·varScale`（第 1 步就是这么写的，第 2 步接上
    //   读者时发现必须改）：à-trous 只认 `var = max(0, m2 − m1²)`，而本档的 `m1` 是 **demod**
    //   信号（`g_out` 已是 `diffuseDemod`）。二阶矩若仍按**调制后**的 `O` 算，减出来的是
    //   `(O² − demod²)` = 那个 albedo/F0 乘子自己的平方 —— 金属面与暗漫反射面上是个巨大正偏项，
    //   σ_l 当场失真，而既有判据一条都不会红。存"纯方差"之后，两条路各自在 temporal 里拼
    //   `m2 = m1² + var`（同一个 shader 的一个分支），两路拿到的就是**同一份**方差 ——
    //   §4 那句"共享 variance"只有这个形态才成立。载荷与名字的落点 → `kRtgiFixedVarianceName`。
    // ── 2026-11-18 起载荷 = `varO · (diffuseO/O)²`（diffuse 交付域；spec 路已随债-204 摘除）──
    // 刻度与域不变：`varO` 仍是 init 在**出射域**算出的逐通道样本方差乘 `weightSum²`（`visibility`
    //   刻意不进这个乘子，见上面「二阶矩」那节），随档位变的只有"再加 `O·O` 吗"与"除谁的平方"。
    // 为什么这里不写 `else if (splitSpecular == 0)`：两枚门同时为 1 的形态在装配前置就被拒启动，
    //   写成互斥分支 = 把"两枚同时开"当成可达状态给它一条静默语义（钳制的一种）。
    // 🔴 花括号承重：下面**全部写点**都在门内。无花括号时第一条 `const` 单独当 `if` 的体、
    //   其后的写点变成**无条件**写 —— 而门关档 `g_out3` 别名到 `rtgi_fixed2` 的
    //   storage 槽（`ensureResolveAuxSlot` 那条契约），于是门关档的逐位锚当场红（指纹：
    //   `rtgi_fixed2` 只剩标量方差，三通道 mean 相同；实测 2026-11-18）。
    //   Slang 对此**不报错**（声明的作用域按外层块算），所以这条只能靠花括号本身。
    if (push.splitTail != 0u)
    {
        // 组合出射域上的方差（三格同一个标量：`var` 是候选集的**亮度**方差，与门关档那行
        // `O·O + var·varScale` 里加进每个通道的正是同一个数）。à-trous 那边
        // `dot(var, lumaCoef)` 的权值和为 1，逐格填同一个标量才能还原出原值（少填一格 =
        // 那个通道的 σ_l 少一项，逐位判据抓不到）。
        const float3 varO = float3(var * varScale, var * varScale, var * varScale);
        // 🔴 换算式：`var_diffuse = varO · (diffuseO / O)²`。
        //   单个候选对 `O` 的贡献是 `d_i·diffuseScale + s_i`，而 `diffuseScale` 是**逐像素
        //   常量**（由材质折出，与候选无关）⟹ "把 `O` 的方差搬到交付域"就是乘
        //   `(diffuseO·diffuseScale/O)²`，再除回自己的 demod 乘子² ⟹ **`diffuseScale` 自己
        //   消掉**，只剩 `(diffuseO/O)²`。
        //   🔴 分子与信号同源是承重的（不是"写法省一行"）：`g_out` 写的正是这个分子，
        //      var 与 m1 因此**同域同步**放大 ⟹ temporal 里 `m2 = m1² + var` 两个加数同刻度
        //      ⟹ à-trous 的 `m2 − m1²` 才解得出非负数。少除一个乘子 = 解出一个巨大的正偏项，
        //      症状是"白墙"（σ_l 失真，而画面照动）。
        //   比值天然有界（`O` 是非负贡献之和 ⟹ `diffuseO·diffuseScale ≤ O`），
        //      **不加 clamp**：暗 albedo 上 demod 本来就该把噪声放大 1/albedo 倍，那是事实，
        //      不是异常值；真嫌它大，要改的是 σ_l 的用法而不是在这里钳方差。
        const float3 varShareDenom = max(O, float3(1e-6, 1e-6, 1e-6));
        const float3 shareDiffuse = diffuseO / varShareDenom;
        // 🔴 与 `eps` 是**两个不同**的洞，别并成一条：`max(O, eps)` 只保证不出 NaN（0/0 会一路
        //   活到 σ_l，而 NaN 在 range 判据里是"静默把这块屏判成无效"）；真正的爆值在
        //   **分子不为零**那一格 —— `restirGiBrdfSplit::diffuse` 是 `NdotL/π`（**不含 albedo**），
        //   所以 `diffuseScale == 0`（纯金属，或 albedo 为 0）时 `O` 可以是 0 而 `diffuseO`
        //   仍是正常量，除以 `eps` 就是 1e12 倍方差（fp16 存不下 ⟹ inf）。该通道的正确语义是
        //   "交付为 0 ⟹ 不确定度没有定义"，与天空 / 空 reservoir 两处早退写零**同一条判据**，
        //   所以逐通道写零，而不是给比值设上限。
        const bool3 deliveredIsZero = O <= float3(1e-6, 1e-6, 1e-6);
        const float3 zero3 = float3(0.0, 0.0, 0.0);
        const float3 varDiffuseDemod = varO * select(deliveredIsZero, zero3, shareDiffuse * shareDiffuse);
        // 一张全通道图：temporal 的 `g_moments` 输入边只有这一条（spec 那一路已摘）。
        g_out3[px] = float4(varDiffuseDemod, 0.0);
    }
}
