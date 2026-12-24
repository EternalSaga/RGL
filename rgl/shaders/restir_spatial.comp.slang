// restir_spatial.comp.slang —— ReSTIR GI 第 3 段：**同帧空间重采样**（spatial resampling）。
//
// ## 这一段要解决的具体问题
//
// 第 2.5 段 + 窗长扫描把三件事量清了：
//
//  ① temporal 的**偏置**不是问题（`J·pr` 中位 0.9998，闭式偏置 ±0.5% 内）；
//  ② temporal 的**运动瞬态**随窗长单调上升（M=0 → 2.947，M=20 → 17.079，EMA 4.163），
//     而窗长压到 0 又会让静止块噪声回到 0.00537（EMA 是 0.00032）—— 两条轴方向相反，
//     在 temporal 这一维上**不存在同时打过 EMA 的点**；
//  ③ M=0（= k4n，历史权重归零）在**运动**上反而**打过** EMA（2.947 < 4.163）。
//
// ⟹ 本段固定 M=0 跑，把"降单样本方差"这件事交给**同帧邻居**：spatial 不引入任何跨帧状态，
//    所以它在原理上**不可能**产生运动瞬态（瞬态的定义就要求"历史还没重建好"），
//    而它拿到的候选与 temporal 完全同源（同一帧 init 的 K 个候选），只是**换了像素**。
//    这是本段全部论证的地基，也是"为什么不动 temporal"的理由。
//
// ## 与规格（§3.3）的差异
//
// ⚠ 编号 ③ 在方案 B′ 之后**不再是差异**（那条字段口径已对齐规格）。编号不重排，
//   是为了让 ①②④ 在 docs / 任务报告里的既有引用继续指得对。
//
//  ① **邻居参数与偏移表 = 已对齐规格**：`neighborCount = 2` / `neighborRadius = 32` /
//     8192 项低差异圆盘偏移表（`g_neighborOffsets`）。两枚参数走 push（配置
//     `rtgi.restir_spatial_samples` / `rtgi.restir_spatial_radius`，默认 2 / 32 =
//     规格 §5.2 的 GI spatial 默认档），表住 CPU 侧生成的 buffer（生成算法 = Halton(2,3)
//     → 同心映射、float2 无量化、半径上界 1.0，见规格 §2.7 与
//     `rtgi_restir_offsets.cppm`）。
//     🔴 2026-11-13 起本段只吃这张表的**半径**，不吃它的极角（「邻居怎么挑」整段换了，
//       见下面「邻居怎么挑」那一节）；表的生成口径与元素契约一字未动。
//     历史：本段曾跑固定 3×3 / 半径 1 / 8 样本（`restir_history` 那一批读数的口径）。
//     ⚠ **旧口径不能用 `samples=8 / radius=1` 配回来**：新表是**单位圆盘**坐标
//       （最大半径 0.99990，见 `rtgi_restir_offsets.cppm`），乘 1 再向零截断 ⟹ 8192 项
//       **全部**截成 (0,0) ⟹ 八个"邻居"全是本像素自己（同一条 reservoir 被 `Combine` 八次）。
//       旧那张表是**整数** 3×3 直接乘半径，所以半径 1 在它身上有意义、在这张表上没有。
//       ⟹ 想跑旧口径只能把整数表接回来（另一刀），不是调这两个键。
//  ② **越界邻居 = 反射夹回（规格 §3.3 的 `ReflectClamp`），不再跳过。**
//     旧写法"越界跳过"在半径 1 下是有必要的（`(-1,0)` 在 x=0 处会夹回本像素自己 ⟹
//     同一条 reservoir 被 `Combine` 两次 ⟹ `M` 双计、有偏）；半径 32 下那条不再成立
//     （偏移最小格是 31 像素外，不会落回本像素），而"跳过"会让边框一圈的邻居接受率
//     系统性低于画面中部 —— 规格 §3.3 用反射夹回就是为了消掉这个边界各向异性。
//     ⚠ 单次反射在 `半径 < 画面宽` 时才充分（半径 32、半分辨率宽 ≥ 320 ⟹ 余量一个量级）。
//       真不够（极小窗口 + 手配大半径）时反射一次仍可能出界，而**出界的 nb 由
//       `surfaceAt` 的边界判据兜住**（返回 invalid ⟹ 该邻居被跳过，不会越界读图）。
//  ⑤ **随机源 = 整数哈希，不是浮点随机采样器。** 规格 §11 第 1 条只要求"给定 (像素, 帧,
//     通道) 是确定性的均匀序列"，不规定发生器；本仓用 `hashU(salt) & kNeighborOffsetMask`
//     （与 init / temporal 同一条确定性哈希纪律，同 salt 逐位可重跑）。🔴 这是**刻意不同**，
//     不是漏掉：本仓的逐位确定性判据（同命令多进程同帧逐位相同）吃的就是"随机源是帧号与
//     像素号的纯函数"这一条，换成浮点采样器读数不可比。两者都是"在 mask 内均匀取起点"，
//     分布性质相同，只有具体序列不同（§9 第 21 行）。
//  ③ **邻居的 target 在**当前**接收面现算（含当前材质），不换算 radiance。** 规格 §3.3 的
//     `reservoir.radiance` 存**裸 L**，target 每次现算（`target(r, 当前面 + 当前材质)`）；
//     本仓 B′ 起**同形**（`restirGiTargetPdf`），所以邻居样本拿到当前面上**不需要**
//     `f_new = f_old·q_new/q_old` 那一步，也不需要读邻居元数据的 `.y`（旧写法 A 存 `f = L·q̂`，两处都要）。
//     ⚠ 这一条把 A 与 B′ 之间"唯一一处字段差异"抹平了：本段现在与规格**同构**，
//     而第 2.5 段 temporal 的换算也同步删除，两条 pass 的接受率因此仍可比。
//     🔴 2026-11-11 起 target 里多了一项**材质**，本条的"当前接收面"就同时管着两件事：
//     几何（P/N）**与材质**。邻居的 `ns.material` 只喂材质相似判据，一次都不进 target。
//  ④ **历史提交 spatial 的输出**（`kRestirCommitsSpatial`）：下一帧 temporal 读的是上一帧
//     **最终的** spatial reservoir，与规格 §6.1 的提交源规定同构
//     （提交源必须是本帧最终的那一份：temporal input = 上一帧 spatial output；
//     spatial input = 本帧 temporal output）。
//     这是跨帧累积；本段不新增 commit blit，只切换既有四条 blit 的源。
//     代价照旧说清：spatial 的邻域偏差会随历史逐帧自我强化（跨帧累积自带的形态，不是本段的
//     额外缺陷），所以
//     表面匹配/Jacobian/可见性三条判据必须一条不少。
//
// ## 邻居怎么挑（2026-11-13 第四阶段 W7；规格 §2.7 取半径 + §3.3 定方向）
//
// **旧口径**：起点在整张 8192 项表里随机取一个下标，然后**连续**取 `neighborCount` 项，
// 表项的二维值直接当偏移用。也就是"这一批长什么样"完全由那条序列的局部结构决定。
// **新口径**：半径侧**一字未动**（第 i 个邻居的半径仍是表第 `(startIdx + i) & 8191` 项的长度，
// 起点仍每帧每像素随机），只把**方向**换成分层：整圈按 `neighborCount` 等分成扇区，
// 第 i 个邻居只在第 i 个扇区里抖，且抖动只占扇区**中间一半**（`kNeighborSectorJitter = 1/2`），
// 整张扇形再被每像素每帧的 `phase` 转一个随机角度。
//
// 为什么这条比"连续取 N 项"说得通（三条可核对的读数；表 = `makeRestirNeighborOffsets` 的
// 标准库 Python 镜像，起点穷举 8192 × 帧号 3 个；脚本与全部数 → §10.11）：
//  ① **它给的是硬下界，不是"期望上好一点"。** 一批内最小方向差（`neighborCount` = 8 那一档）：
//     旧口径（表里连续 8 项）min 0.0°、p05 0.6°、**p50 只有 7.7°**；新口径同档
//     **min 22.6°**、p50 31.3°，而 min 正是闭式下界 360°/8·(1−1/2) = 22.5°。
//     用「一批里最小方向差 <10° 的批占比」说同一件事：旧口径 **60.718%**、新口径 **0.000%**。
//     默认档（2 个邻居）旧口径看着还行（p50 135.9°、<10° 占 0%），但那是 Halton 的 base-2
//     分量逐位翻转把相邻两项甩到**近对径**的副产品 —— 一条**没有任何东西保证**它成立的数，
//     而它随 `neighborCount` 变一下就崩（② 那条对照列就是这件事）。
//  ② **收益来自"分层"，不是来自"换了个随机源"。** 对照口径 = 半径照旧吃表、方向换成
//     独立哈希（只有随机、没有分层）：N=8 时一批内最小方向差 min 0.0°、p50 4.3°、
//     <10° 占 **82.670%** —— **比旧口径还差**。⟹ 必须拿这条对照当基准，
//     否则"改了选取"会被读成"重新掷了一次骰子"。
//  ③ **每个邻居自己的分布一字未改。** 半径 p05/p50/p95 = 0.2236 / 0.7073 / 0.9747
//     （= 表半径的分位数，新旧逐位同值；面积均匀的闭式 p50 = √0.5 = 0.7071），方位角 12 桶
//     占比 8.18..8.45%（理想 8.33%）⟹ 改的只有**这一批彼此之间怎么排**，
//     没有改任何一个邻居的提议分布。所以 Jacobian 的测度口径、两道表面判据、
//     `PushNormalized` 的合并语义都不需要重新论证。
//
// 🔴 **为什么不排成"由近及远"**（temporal 那边正是那个次序，别照搬）：两边的**约束不同**。
//    temporal 一次只能并一条历史（算式里历史侧只有一次 `Combine`）⟹ 必须"首条命中即停"，
//    而一旦只能拿第一条，次序就是选择本身，所以要把重投影误差最小的排在最前。
//    spatial 没有提前停（见下面那条），N 条全要合并 ⟹ 次序**不决定任何东西**，
//    有意义的只有这批的**几何铺开**。而"由近及远"恰恰是反铺开：半径 32 下最近的那项只有
//    0.37 个像素远（表的最小半径 0.0114），与中心像素同一块表面 ⟹ `J ≈ 1`、
//    `t_new ≈ t̂`、邻居的 `weightSum` 又已归一化到同一个 t̂ ⟹ 合并退化成恒等。
//    这条不是推演：`docs/restir_standard_adoption.md`「半径 1 的邻居为什么炸」那一段量的就是
//    它（半径 1 的两个相邻面 `d²` 与样本侧 cos 几乎相同 ⟹ J ≈ 1，`p_nb → 0` 时那一项发散）。
// 🔴 **也不做"提前停"**（`§10.4` 的 W7 行原本写着"扫描结构与提前停"，这里按代数否掉后半句）：
//    RIS 的 `M` 记账与 bias correction 的 `piSum` 都以"这一批扫完"为前提 —— 扫到一半停 ⟹
//    `M` 少加、分母少一项，那是**归一化偏小**（同一类失效见下面「记账」那条），
//    而本段没有任何东西要求它停（不像 temporal 只能拿一条）。
//
// ## 代数（逐条对到规格 §3.3）
//
//   第一步  `stream.PushNormalized(本像素, t̂, random=0.5)`             ← 规格 §3.3 第一行
//   第二步  `neighborCount` 个邻居（下标 = `neighborPixel(px, batch, i)`）：落回本像素 →
//           表面匹配 → 有效性 → Jacobian → `PushNormalized`
//           （`risWeight = t_new · (weightSum·J) · M`，与规格 `Combine(..., t_new·J)`
//            实数域同值，只是 J 乘在 weightSum 上还是乘在 target 上）← 规格 §3.3 的邻居循环
//   第三步  basic bias correction：`pi = t̂`、`piSum = t̂·M_self`，再对**第一步缓存下来的**
//           邻居逐个 `ps = t(被选样本, 邻居面)`、`piSum += ps·M_nb`、`pi = (选中那条 ? ps : pi)`
//           最后 `est.weight ·= pi/(piSum·t̂)`（`stream.Close`）             ← 规格 §3.3 归一化段
//
// ## 🔴 记账：第二轮重访的是**同一批**邻居，不靠"再算一遍正好一样"
//
// 规格 §3.3 的原文是「第一轮跳过的这里必须继续跳过（这是规定，不是优化）」。这条判据在
// 本轮换了选取规则之后**更**承重，因为邻居下标不再只由一个 `startIdx` 决定 —— 它现在吃
// 三个量（表起点 + 扇区相位 + 逐邻居抖动）。所以"同一批"由两件事一起给，两件都是结构：
//   · `makeSpatialBatch(salt)` 在**两轮之前**算**一次**，两轮都调同一个
//     `neighborPixel(px, batch, i)`：邻居下标是 (batch, i) 的纯函数，而 batch 之后一个字
//     不改 ⟹ 两轮**不可能**读到另一批。锚点 = 调用点形态 + 「第二步之后没有任何新哈希」。
//   · `cached` 位掩码记的是**第一轮判据的结论**（第二轮不许重算判据）。两轮各自重算 ⟹
//     表面匹配/有效性在第二轮可能给出不同答案（它没有缓存），`piSum` 就会把没合并进来的
//     邻居的 M 也加进分母 —— 那是**归一化偏小、画面整体偏亮**，且不报错。
// 两者各挡一半：只有位掩码而邻居下标可变，两轮就在一批**不同的**像素上求值；只有不变批次
// 而没有位掩码，第二轮就把第一轮拒掉的邻居算了进来。
//
// ## 绑定面（避让 `scene.slang` 的 22 起整段号）
//
//   0  = depth（全分辨率）      1 = normal（全分辨率，oct）
//   2..5  = **temporal 本帧刚写的** reservoir 0/1/2 + 元数据（本像素与邻居同一组输入）
//   6..9  = RW 输出 reservoir 0/1/2 + 元数据
//   10 = TLAS（Basic 不用，ray-traced bias correction 预留）
//   11 = albedo（规格 target 的漫反射输入 + 材质构造输入；材质相似判据走完整 `RestirGiMaterial`）
//   12 = metalrough（规格 target 的 GGX 项：`.r = metallic`、`.g = roughness`）
//   13 = **邻居偏移表**（8192 项 `float2`，节点体构造期生成的 host-visible buffer）
//     ⚠ 12 号此前**空着**（邻居表的号是上一刀指定的 13，描述符按**变量名**烘，号不连续不报错）；
//       2026-11-11 这一刀把 metalrough 放进那个空号，**没有**改邻居表的 13。
//       改号要连 `tests/test_compute_bindings.cppm` 的 `want` 表一起改。
//  22 / 35 = sceneHeader / rtgiParams（`sceneToRtSpace` 的 rtgiGridShift，债-210；Basic 不追射线，
//            但 Jacobian / target 仍要把渲染空间接收面搬到样本所在的 RT 空间）。
//
// ⚠ 输入是 temporal 的输出而**不是** init 的：本段合并的是"已经过时域复用"的那一份候选，
//   与规格 §6.1 的 pass 顺序（temporal → spatial）一致。本臂 M=0 时两者逐位相同
//  （temporal 透传），所以"k4n 无 spatial vs k4n+spatial"的差**只**归因到 spatial 一件事。
// 节点体只映射 SPV 真声明的那些（先例 = `restir_resolve` / `restir_temporal` 那两段注释）。

import rtgi_hemi;   // hashU / u01（确定性随机数，与 init/temporal 同哈希不同偏移，不撞流）
import restir_gi;   // reservoir 代数 + Jacobian + 表面匹配 + 元数据契约
import restir_gi_offsets;  // RestirNeighborOffset（binding 13 那张表的元素契约，布局两侧同源）
import scene;       // worldFromDepth(22) / octDecode / readSceneEyePos + sceneToRtSpace(35)
import rtgi_signal_grid;  // 信号网格 ↔ 渲染网格的换算本体（倍数不在本文件写死）
import material_transport;  // A3c：SurfaceMaterial / MaterialCompatibility 传输契约
import material_surface; // A3c：G-buffer 事实 + ObjectMaterialExt → 统一派生 SurfaceMaterial

/// push constant（compute-push 反射管线提取，C++ 侧 = compute_push_types_generated 同名 struct）。
/// 布局 = 8 个 4B 槽、零 padding（scalar block layout）；尺寸契约单一落点 = 反射生成物。
/// ⚠ 比 temporal 少一枚 `historyValid`：本段**没有任何跨帧状态**（这正是它存在的理由）。
/// ⚠ 末两格是**新增在末尾**的（`tMax` 之后）：前五格与加长之前逐字同偏移，而
///   `neighborCount`(uint) 与 `neighborRadius`(float) **相邻且不同类型** —— 串一位 =
///   把 2 当 2.8e-45 用（半径恒 0 ⟹ 每个邻居都落回本像素自己、同一条 reservoir 被
///   `Combine` 两次），或把 32.0f 的位模式当样本数用（天文数字次循环）。
///   守卫 = 生成物自带的逐字段 `offsetof` assert + `tests/test_compute_push_layout.cppm`。
struct RestirSpatialPush
{
    uint  frameIndex;      // 帧号（只进 `salt` 那一条哈希流 —— 起点/扇区相位/抖动/选中随机数
                           //   全从它派生，见 `makeSpatialBatch`；它不参与任何算式）
    uint  halfW;           // 输出图宽（= dispatch 覆盖的像素数，越界守卫）
    uint  halfH;
    uint  fullW;           // 渲染网格宽（半→全纹素换算与 uv 归一化）
    uint  fullH;
    float tMax;            // Basic 不用；ray-traced bias correction 预留（🔴 与 init 同一个值）
    uint  neighborCount;   // 邻居数（配置 `rtgi.restir_spatial_samples`，规格 §5.2 默认 2）
    float neighborRadius;  // 邻居半径，**半分辨率像素**（配置 `rtgi.restir_spatial_radius`，规格 §5.2 默认 32）
};

[[vk::binding(0, 0)]] Texture2D<float> g_depth;
[[vk::binding(1, 0)]] Texture2D<float2> g_normal;
[[vk::binding(2, 0)]] Texture2D<float4> g_src0;
[[vk::binding(3, 0)]] Texture2D<float4> g_src1;
[[vk::binding(4, 0)]] Texture2D<float4> g_src2;
[[vk::binding(5, 0)]] Texture2D<float4> g_srcMeta;
[[vk::binding(6, 0)]] RWTexture2D<float4> g_out0;
[[vk::binding(7, 0)]] RWTexture2D<float4> g_out1;
[[vk::binding(8, 0)]] RWTexture2D<float4> g_out2;
[[vk::binding(9, 0)]] RWTexture2D<float4> g_outMeta;
// 🔴 Basic 模式**不追样本可见性**（规格 §3.3 / §5.2 的 Basic 档）：最终
//    可见性由 `restir_resolve` 对**被选中**的那一条追一根。本绑定保留给 ray-traced bias
//    correction（规格 §5.2 的第三种档，未开；§9 第 6 行）。
[[vk::binding(10, 0)]] RaytracingAccelerationStructure g_tlas;
// G-buffer albedo：**只**是规格 target 的漫反射输入 + 统一派生 `surfaceMaterialFromExt`
// 的 G-buffer 事实输入（binding 54 `ObjectMaterialExt` 同源）。材质相似判据比的是
// **`MaterialCompatibility`**（`restirGiSameMaterial`：surfaceModel/behaviorFlags 一致 +
// roughness/反射率亮度/漫反射亮度三条阈值），不再是旧 albedo 逐通道近似。
// 白墙 0.18 与门板 0.45 在法向/深度上可能都"像同一个面"，只有材质能把跨材质复用拦住。
[[vk::binding(11, 0)]] Texture2D<float4> g_albedo;
// G-buffer metalrough（`.r = metallic`、`.g = roughness`，见 `deferred_geometry.frag.slang`
// 的 SV_Target3 契约）：规格 target 的 GGX 项要用。
// 🔴 它同时是**当前接收面**的 target 入参（不是邻居的，见 `main` 里那条同型注释）。
[[vk::binding(12, 0)]] Texture2D<float4> g_metalrough;
// 邻居偏移表（8192 项，每项 = 单位圆盘内的一点）。元素类型是**契约类型**而不是 `float2`：
// R4 闸门逐处要求 `StructuredBuffer<T>` 的 T 在反射契约集合内（`float2` 没有 C++ 侧 sizeof
// 可对账 ⟹ 查不到 stride），而 R7 禁新 ByteAddressBuffer ⟹ 进 schema 是唯一合法形态。
// 🔴 布局原文 = `restir_gi_offsets.slang`；图案（Halton(2,3) → 同心映射、float2 无量化、
//    半径上界 1.0）的单一论述处 = `rtgi_restir_offsets.cppm::makeRestirNeighborOffsets`，
//    本文件只消费它。半径与样本数**不在表里**（表是单位圆盘图案，半径是 push 的运行期值）。
//    ⚠ 2026-11-13 起本段只读每项的**长度**（= 面积均匀的低差异半径序列），不读它的方向
//      （方向由 `neighborPixel` 的扇区给）；同一张表的**二维**用法只剩 DI 那条 pass
//      （`rtgi_di_spatial.comp.slang`），两条链的口径分别写在规格 §3.3 / §4.3。
[[vk::binding(13, 0)]] StructuredBuffer<RestirNeighborOffset> g_neighborOffsets;
// A3c：当前像素 objectIndex 来源（gbuffer_position.w），配合 binding 54 材质扩展表求 MaterialLobes。
[[vk::binding(14, 0)]] Texture2D<float4> g_position;

[[vk::push_constant]] RestirSpatialPush push;

// 天空判据：逐字同 temporal / init（两边必须同一个数，理由在 rtgi_temporal 那条）。
static const float kFarDepth = 0.9999;

// ── 表面匹配阈值：规格 spatial 默认 = 0.6 / 0.1（与 temporal 同值）──────────────────────
// 出处 = 规格 §5.2 的 spatial 组。此前本段跑的是旧实验档
// 0.9 / 0.02（邻居几乎同面时的保守口径）；接规格图案后邻居最远到 31 像素，那套旧档会把
// 大量合法邻居拒掉。深度项口径 = **线性视深**（view-space z，§2.3），不是径向距离。
// 🔴 规格两段同值，但仍各留一份常量：spatial/temporal 的接受率要分开报，改一处时必须显式
//    确认另一处是否也要改（不要用共享常量把两个判据绑死）。
static const float kNormalThreshold = 0.6;
static const float kDepthThreshold = 0.1;

// ── 邻居图案（见文件头「邻居怎么挑」那一整段）────────────────────────────────────────
// 表项数 = 规格 §2.7 的 8192（2 的幂），掩码 = 项数 − 1 = 8191。本段只吃这张表的**半径**
// （第 i 个邻居的半径 = 表第 `(startIdx + i) & mask` 项的长度），表自己的极角不再参与。
// 🔴 **样本数与半径不在这里**：两枚都是运行期值（配置 → push），shader 里写死一份默认数
//   = 第二份真相（逐字同 temporal 那个已删的 `kMaxHistoryLength`）。合法域判点在
//   `RtgiRestirSpatial` 构造函数（样本数 1..8、半径 > 0）。
//   样本数上界 8 的来历 = 旧实现那个 `cached` 位掩码只有 8 位可用（`1u << i`，i 从 0 起）；
//   超过 8 要先把掩码换成 64 位或逐位数组，那是另一刀。
static const uint kNeighborOffsetMask = 8191u;

/// 扇区内抖动占**一个扇区**的宽度比例（0 = 全钉在扇区中心线，1 = 铺满整个扇区）。
/// 取 1/2 给的是这条硬下界：**同一批里任意两个邻居的方向差 ≥ (1 − 本值) × 360°/neighborCount**
/// = 180°/neighborCount（默认档 2 个邻居 ⟹ ≥ 90°；上界档 8 个 ⟹ ≥ 22.5°）。
/// 两头各让出 1/4 个扇区就是这条下界的**全部**代价；取 1 下界就归零（退化成"随机方向"，
/// 实测比旧口径还差 → 文件头那条对照列），取 0 则每个像素的邻居严格等分整圈
/// = 一张只有"旋转"一个自由度的辐条，单像素看不出来、整幅图的方向不再连续。
/// ⚠ 它是新图案**自己的形状参数**（不定就没有下界可算），不是 §10.2 冻结的那组既有数值
///   （半径 32 / 阈值 0.6·0.1 / 窗长）—— 那一组本轮一字未动。
static const float kNeighborSectorJitter = 0.5;

/// 一个"接收面"的最小描述：世界位置 + 法向 + 材质 + 线性视深。`valid = false` = 天空或越界。
/// 与 temporal 的同名 struct 同形 —— 两段的表面判据必须同一条（见文件头阈值那条）。
/// 🔴 `material` 有两个**互相独立**的用途，别当成一回事：
///  · 整条 `material` 参与**材质相似判据**（`restirGiSameMaterial`，邻居 vs 当前）——
///    那是"能不能复用"（`MaterialCompatibility`：模型/行为位 + roughness/反射率/漫反射）；
///  · 整条 `material` 参与**当前面的 target**—— 那是"这个样本对我多重要"。
///    邻居的 material **只**喂给判据，一次都不进 target（target 永远吃 `cur.material`，
///    与 temporal 同一条裁决：规格 §3.3 的 `target(r, 当前面 + 当前材质)`）。
/// ⚠ albedo 不单独留在 struct 里：它只是 `material` 的构造输入（`surfaceAt` 的局部量），
///   存第二份 = 两条材质判据（表面键比较与逐通道近似）共存的机会。
struct SpatialSurface
{
    float3 pos;
    float3 nrm;
    RestirGiMaterial material;  ///< 完整材质（target 与材质相似判据共用；天空/越界为全零）
    float  viewDepth;  ///< view-space z（= `clip.w`，与 `prevViewProj * P` 的 `.w` 同测度）
    bool   valid;
};

SpatialSurface emptySurface()
{
    SpatialSurface s;
    s.pos = float3(0.0, 0.0, 0.0);
    s.nrm = float3(0.0, 0.0, 0.0);
    s.material = restirGiEmptyMaterial();
    s.viewDepth = 0.0;
    s.valid = false;
    return s;
}

/// 半分辨率像素 → **当前帧**表面（取块左上那个全分辨率纹素，口径逐字同 init/trace/temporal）。
/// 🔴 本段**只读当前帧**：邻居是同一帧的另一个像素，不涉及历史，所以不需要第 2.5 段那两张
///   G-buffer 历史图，也不需要重投影。这是"spatial 结构上不可能产生运动瞬态"的根据。
SpatialSurface surfaceAt(int2 hp)
{
    if (hp.x < 0 || hp.y < 0 || uint(hp.x) >= push.halfW || uint(hp.y) >= push.halfH)
        return emptySurface();
    const int2 gpix = rtgiSignalFullPix(hp);  // 信号格 → 渲染格：取块左上渲染纹素（倍数的唯一来源 = rtgi_signal_grid.slang）
    const float d = g_depth.Load(int3(gpix, 0));
    if (d >= kFarDepth)
        return emptySurface();  // 天空：没有"接收面"这个量
    const float2 uv = (float2(gpix) + 0.5) / float2(float(push.fullW), float(push.fullH));
    SpatialSurface s;
    s.pos = worldFromDepth(uv, d);
    s.nrm = octDecode(g_normal.Load(int3(gpix, 0)).xy);
    // 材质与 P/N/albedo 取**同一个纹素**（口径逐字同 init 的 13/14）：G-buffer 事实 +
    // ObjectMaterialExt（binding 54）经统一派生，不再自己按旧 PBR 解释。
    const float3 albedo = g_albedo.Load(int3(gpix, 0)).rgb;
    const float4 metalrough = g_metalrough.Load(int3(gpix, 0));
    const uint objectIndex = uint(g_position.Load(int3(gpix, 0)).w + 0.5);
    s.material = restirGiMakeMaterial(surfaceMaterialFromExt(albedo, metalrough,
        readSurfaceMaterialExt(objectIndex)));
    s.viewDepth = sceneViewDepth(s.pos);
    s.valid = true;
    return s;
}

/// 半分辨率像素 → 该像素的**输入** reservoir（temporal 本帧刚写的那一份）。
RestirGiReservoir reservoirAt(int2 hp)
{
    return restirGiUnpack(g_src0.Load(int3(hp, 0)), g_src1.Load(int3(hp, 0)),
        g_src2.Load(int3(hp, 0)));
}

/// 本像素本帧的**邻居批次** = 两轮循环全部共用的循环不变量（它的存在理由 → 文件头
/// 「记账」那一整段：邻居下标从此是 `(batch, i)` 的纯函数，第二轮拿不到另一批）。
/// 🔴 三个字段全部只由 (像素, 帧) 决定，建好之后一个字不改 —— 这也是"起点每帧每像素随机"
///   这件事在新口径下的**落点**（旧口径只有 `startIdx` 一处，现在它管半径、`phase` 管方向）。
struct SpatialBatch
{
    uint  startIdx;   ///< 半径侧起点（整张表里的下标）
    float phase;      ///< 扇形整体的旋转 ∈ [0,1) 圈：不让整幅图的扇区边界落在同一条射线上
    uint  jitterBase; ///< 逐邻居抖动的哈希基数（= salt + 97，见 `makeSpatialBatch`）
};

/// 建批次。三条新哈希流与既有的两条**两两不撞**（撞流 = 两个"随机"量相关，症状是某类像素
/// 的邻居接受率异常高，极难归因；同文件头差异 ⑤ 那条纪律）：
///  · 半径起点 = `hashU(salt)`（本体，未加偏移）
///  · 扇区相位 = `hashU(salt + 53)`
///  · 逐邻居抖动 = `hashU(salt + 97 + i·9)`，i ≤ 7 ⟹ 占用 salt+97 .. salt+160
///  · 选中样本   = `hashU(salt + i + 29)`，i ≤ 7 ⟹ 占用 salt+29 .. salt+36
/// 乘数取 9（与 5 互质）且四段偏移区间互不相交。
SpatialBatch makeSpatialBatch(uint salt)
{
    SpatialBatch batch;
    batch.startIdx = hashU(salt) & kNeighborOffsetMask;
    batch.phase = u01(hashU(salt + 53u));
    batch.jitterBase = salt + 97u;
    return batch;
}

/// 越界坐标折回 `[0, extent)`：先绕 0 折（负半轴翻正），翻完还在上界之外就绕上界那条边
/// 再折一次（规格 §3.3 的 `ReflectClamp`，两条链各持一份、逐字同形；同形这条由
/// `tests/test_restir_gi.cppm` 的源树对账钉住 —— 两条链各写一份是**结构**，不许各写一套算术）。
///
/// 🔴 为什么是"折"而不是 `clamp`：`clamp` 会把整条出界带压到边界那一列上，于是一个像素周围
/// **一圈**出界的邻居全都读**同一条** reservoir —— 同一条样本被 `MergeUpstream` 反复计入，
/// `M` 和归一化的分母同时虚高，而且虚高多少**取决于半径**（半径越大、边上那列被复用的次数
/// 越多）。折回把这条带摊到画面里的不同纹素上：每个邻居仍旧只读自己那一条。
/// 代价说清：折回来的下标指的**不是**那个偏移本来想指的邻居，而是它的镜像位置 ⟹ 边框一圈的
/// 邻居几何上错位一次反射。这里只保证**下标**落在图内，"那块面是不是同一块面"从来不由
/// 夹回负责，而由 `surfaceAt` + 表面/材质匹配判据负责 —— 那两条才是"这条邻居能不能用"的判点。
/// ⚠ 单次反射只在 `半径 < 边长` 时充分（半径 32、半分辨率宽 ≥ 320 ⟹ 余量一个量级）；真不够
///   （极小窗口 + 手配大半径）时折完仍可能出界，那种下标一律被 `surfaceAt` 的边界判据拒掉。
/// 逐值等价于"两个负向 `if` + 两个上界 `if`"那一串算术（`abs` = 绕 0 折，`v >= extent` 那支
/// = 绕 `extent - 1` 折；折完仍为负的情形两边也给出同一个数），所以这条重写只动形状、不动数。
int mirrorIntoExtent(int v, int extent)
{
    v = abs(v);
    return (v < extent) ? v : (2 * extent - 1 - v);
}

/// 邻居下标 → 本 pass 那张图的范围内（extent 从 push 取：GI = 半分辨率边长，
/// 同链的 DI 版 = 全分辨率边长，两条只有这两个字段名不同）。
int2 clampNeighborToView(int2 nb)
{
    return int2(mirrorIntoExtent(nb.x, int(push.halfW)),
        mirrorIntoExtent(nb.y, int(push.halfH)));
}

/// 第 i 个邻居的半分辨率像素下标（**永不越界**，见文件头「与规格的差异 ②」）。
///
/// 两个部件各有单一出处（规格 §2.7 给半径、§3.3 给方向）：
///  · **半径** = 表第 `(startIdx + i) & mask` 项的**长度** ⟹ 面积均匀的低差异半径分布
///    一字未动（改的只有方向，见文件头 ③）；
///  · **方向** = 第 i 个扇区（整圈按 `neighborCount` 等分）里、扇区中间 `kNeighborSectorJitter`
///    宽度内的一点，再整体转 `phase`。
/// 🔴 表项自己的极角**一次都不吃**：它正是"连续取 N 项"那条旧规则唯一的方向来源，留着它
///    就等于把分层抵消掉（两个随机方向相加 = 只有一个随机方向）。
/// 最后仍按规格 `int2()` **向零截断**（不是四舍五入；§2.7 明令不许顺手"修正"它，
/// 半径 32 下两者差 1 个像素，会让两版读数逐位不同）。
int2 neighborPixel(int2 px, const SpatialBatch batch, uint i)
{
    const RestirNeighborOffset item = g_neighborOffsets[(batch.startIdx + i) & kNeighborOffsetMask];
    const float unitRadius = length(float2(item.offsetX, item.offsetY));
    const float jitter = u01(hashU(batch.jitterBase + i * 9u));
    const float turn = frac(batch.phase + (float(i)
        + (1.0 - kNeighborSectorJitter) * 0.5 + kNeighborSectorJitter * jitter)
        / float(push.neighborCount));
    const float2 dir = float2(cos(turn * kTwoPi), sin(turn * kTwoPi));
    const int2 nb = px + int2(dir * (unitRadius * push.neighborRadius));
    // 反射夹回（= 规格 §3.3 的 `ReflectClamp`，§7「邻居/历史像素越界」那一行的处置）：
    // 为什么折回而不是 clamp、代价是什么，全在 `clampNeighborToView` / `mirrorIntoExtent` 那
    // 两条的注释里（两条链同一份理由，只写一处）。
    return clampNeighborToView(nb);
}

[shader("compute")]
[numthreads(8, 8, 1)]  // 与图侧装饰器申报的 workgroup 逐字一致（同链 8×8）
void main(uint3 tid : SV_DispatchThreadID)
{
    // 边界：dispatch 组数按 ceil(half/8)，非整除时尾部线程越界。**必须**早退
    //（越界写 storage image 是内存破坏，VVL 未必抓到）。同链其余 pass。
    if (tid.x >= push.halfW || tid.y >= push.halfH)
        return;

    const int2 px = int2(tid.xy);
    const uint pixelIndex = tid.y * push.halfW + tid.x;
    const float4 selfMeta = g_srcMeta.Load(int3(px, 0));
    const RestirGiReservoir self = reservoirAt(px);

    // 天空 / 空 reservoir / 拿不到当前表面：**原样透传**四条输出。
    // 🔴 必须写（`restir_resolve` 无条件读这四张图），也必须**透传而不是写空**：
    //   上游 temporal 已按同一判据写过空 reservoir，这里再裁决一次就是第二个真相源。
    //   与 temporal 的同一段逐字同意 —— 少这一条的症状是"某些像素随机亮一块、重启换位置"。
    const SpatialSurface cur = surfaceAt(px);
    if (!restirGiIsValid(self) || !cur.valid)
    {
        g_out0[px] = restirGiPackPoint(self);
        g_out1[px] = restirGiPackFacing(self);
        g_out2[px] = restirGiPackIncidence(self);
        g_outMeta[px] = selfMeta;
        return;
    }

    // 当前接收面的视线方向（GGX 的 `H = normalize(V + L)` 吃它）。`readSceneEyePos()` 与
    // `worldFromDepth` 同一个空间，口径逐字同 init/temporal。
    const float3 viewDir = normalize(readSceneEyePos() - cur.pos);

    // ── 第一步：把本像素自己放进输出（random = 0.5，规格 §3.3）──────────────────────────
    // 被选样本的两个属性必须**同行更新**（target / sky），理由见 temporal 里那条同型注释。
    // 🔴 B′ 起这里**不再有第三个"q̂"**：q 不跨帧存，target 每次在接收面上现算。
    RestirGiStream stream = {};
    bool selectedSky = restirGiUnpackSkyFlag(selfMeta);
    float selectedTargetPdf = restirGiTargetPdf(self.hit.point, self.est.incidence,
        self.hit.facing, selectedSky, sceneToRtSpace(cur.pos), cur.nrm, viewDir, cur.material);
    stream.PushNormalized(self, selectedTargetPdf, 0.5);
    const uint selfM = self.est.pooled;

    // ── 第二步：`neighborCount` 个邻居 RIS ───────────────────────────────────────────────────
    // 起点与方向全部从这一枚 salt 派生（整数哈希 ⟹ 逐位确定）。乘 5 加 13 是为了不撞 init 的
    // `pixelIndex*K + k`（方向）/ `+k+2`（选中）与 temporal 的 `pixelIndex*3 + 7`（邻域）
    // 那三路（撞流 = 本段的邻居起点与别段的随机数相关，症状是"某些像素的邻居接受率异常高"，
    // 极难归因）。temporal 用乘数 3，这里用 5，两个都是奇数且互质。
    // 🔴 起点在**整张 8192 项表**里取（`& kNeighborOffsetMask`），不是旧版的 `& 7u`：
    //   规格 §2.7 也只在 mask 内均匀取起点（同一件事），随机源不同（见文件头差异 ⑤）。
    //   旧版那张 3×3 只有 8 个起点，半径 32 下相邻帧的邻居方向相关性会高一个量级。
    // 🔴 批次只在这里建**一次**：它连同下面的 `cached` 位掩码就是"两轮同一批"的全部记账
    //   （→ 文件头「记账」）。帧号在整个第二/三步里只出现在这一行。
    const uint salt = pixelIndex * 5u + 13u + push.frameIndex * 17u;
    const SpatialBatch batch = makeSpatialBatch(salt);

    uint cached = 0u;   // 🔴 第二轮的"照旧跳过"位掩码（判据，不是优化，见文件头）
    int selected = -1;  // 被 RIS 选中的那条是第几个邻居（-1 = 还是本像素自己）

    for (uint i = 0u; i < push.neighborCount; ++i)
    {
        const int2 nb = neighborPixel(px, batch, i);
        // 🔴 截断之后落回本像素 = 这条"邻居"就是本像素自己 ⟹ 同一条 reservoir 会被
        //    `Combine` **两次**（`M` 双计、有偏，正是文件头差异 ② 花整条篇幅避免的形态）。
        //    两条路都会到这一步：表里有 13/8192 项的半径 < 1/32（向零截断成 (0,0)），
        //    以及画面边上那一列经反射夹回后可能正好指回自己。默认档实测这类批占
        //    **0.317%**（neighborCount=2）/ 1.270%（=8）——挡掉之后合并进来的邻居**两两不同
        //    纹素、且不含本像素**（同口径实测两条都是 0.000%，见 §10.11 的对照列）。
        // ⚠ 只在这里判、不在第二轮重算：位掩码把结论记下来，两轮因此仍走同一批（见文件头）。
        if (all(nb == px))
            continue;
        const SpatialSurface ns = surfaceAt(nb);
        if (!ns.valid)
            continue;  // 天空 / 越界（反射一次仍出界的兜底，见文件头差异 ②末尾那条 ⚠）
        // 材质相似（规格 §2.8 的三条阈值）：roughness（相对差 0.5）+
        // specularF0 亮度差（0.25）+ albedo 亮度差（0.25）。法向/深度相同但材质差得多
        // = 白墙/门板这类跨材质边界，必须拒，否则会把邻居的亮/暗样本搬过来。
        // 🔴 判据吃**完整材质折出的表面键**，不是 albedo 逐通道近似（旧 `kAlbedoThreshold = 0.1`）。
        const MaterialCompatibility curKey = restirGiMaterialCompatibilityOf(cur.material);
        const MaterialCompatibility nbKey = restirGiMaterialCompatibilityOf(ns.material);
        if (!restirGiSameMaterial(curKey, nbKey))
            continue;
        // 表面匹配（同帧、当前 G-buffer，不涉及历史）：规格 §3.3 的线性视深相对差 + 法向阈值。
        // 两侧都是当前帧的 `sceneViewDepth`，与规格的"线性视深"同口径（§2.3）。
        if (!restirGiSameReceiverSurface(cur.nrm, ns.nrm, cur.viewDepth, ns.viewDepth,
               kNormalThreshold, kDepthThreshold))
            continue;
        RestirGiReservoir r = reservoirAt(nb);
        if (!restirGiIsValid(r))
            continue;
        const float4 nmeta = g_srcMeta.Load(int3(nb, 0));
        const bool sky = restirGiUnpackSkyFlag(nmeta);
        // 🔴 B′ 起这里**不再**读邻居元数据 `.y` 当 `q_old`、也不再拿它做掠射拒绝：
        //   radiance 是裸 L，换接收面只换"在哪个面上算 target"（见文件头差异 ③）。
        //   密度比值 `p_new/p_old` 的分母已经烘在邻居 reservoir 的 `weightSum` 里
        //   （它被 `t̂_nb = lum(L̂)·p̂_nb` 归一化过，p 是真密度 cos/π）。
        //   ⚠ **行为差异**：旧版拒掉"邻居那个面恰好切向（q_old < 1e-3）"的邻居，现在不拒。
        //   逐字同 temporal 的 `gatherHistory` 那一条，两条 pass 的接受率因此仍可比。

        // Jacobian：把"按邻居接收面的方向密度采样"换成"按当前接收面"所需的**立体角测度比**。
        // 🔴 旧接收面 = **邻居的 primary**（同帧），不是上一帧 —— 这是 spatial 与 temporal
        //   在同一个式子上唯一的差别。
        // 🔴 J 与 `p = cos/π` 是同一个测度口径的两半（`restir_gi.slang` 文件头那条）：
        //   退化（两侧至少一侧背对样本 / 恰切向 / 非有限）时三个字段都返回 **0**，被下面的
        //   `restirGiKeepJacobian`（两条带 `[1/9, 9]` 都不含 0）丢弃，
        //   而不是返回 1 把"测度比算不出来"当成"测度比是 1"。
        // 样本 r.hit.point 住 RT 空间，两个接收面（本像素 / 邻居）住渲染空间 ⟹ 都搬一次
        // （债-210，空间契约 → restir_gi.slang 文件头）；距离/朝向是平移不变量，两侧同搬等价。
        RestirGiJacobian j = restirGiJacobian(sceneToRtSpace(cur.pos), sceneToRtSpace(ns.pos),
            r.hit.point, r.hit.facing);
        if (!restirGiKeepJacobian(j))
            continue;

        // 🔴 Basic 模式不追样本可见性（同 temporal）：可见性由 resolve 对**被选中**的那一条追。
        //    这里再追 = 规格 Basic 档之外的 visibility reuse，会在表面边界处引入 Basic 档没有的偏置。
        // 邻居样本在**当前**接收面上的 target（现算，🔴 不改写 `est.incidence`）。
        // 🔴 材质与 V 都吃**当前**那份（`cur.material` / `viewDir`），**不是**邻居的：
        //   target 问的是"这个样本对我多重要"，规格 §3.3 的 `target(r 样本, 当前面 + 当前
        //   材质)` 用的就是当前那个面。传邻居的材质 = 把邻居的重要性当自己的用，
        //   那是第二个偏置，而画面照动、不报错、VVL 照静默。
        //   （邻居的 `ns.material` 只喂给上面那条**材质相似判据**，两个用途别混。）
        const float targetNew = restirGiTargetPdf(r.hit.point, r.est.incidence, r.hit.facing, sky,
            sceneToRtSpace(cur.pos), cur.nrm, viewDir, cur.material);
        r.est.weight *= j.value;
        cached |= 1u << i;
        if (stream.PushNormalized(r, targetNew, u01(hashU(salt + i + 29u))))
        {
            selected = int(i);
            selectedTargetPdf = targetNew;
            selectedSky = sky;
        }
    }

    // ── 第三步：归一化（basic bias correction，规格 §3.3 的归一化段）──────────────────────
    // `pi = t̂`、`piSum = t̂·M_self`；对每个**第一轮通过**的邻居
    //   `ps = t(被选样本, 邻居面)`  ← **直接在那个面上求值**，不是比值
    //   `pi = (选中的那条 ? ps : pi)`、`piSum += ps·M_nb`
    // 最后 `weightSum ·= pi / (piSum·t̂)`。
    // 🔴 旧版这里有一道 `selectedPdf > kMinBiasPdf` 的分支：被选样本在当前面上恰切向时
    //   退回**basic 档**（`pi=1`、`分母 = t̂·M`），因为 `ps` 要除 `q̂_cur`。B′ 的 `ps`
    //   是一次求值、分母里没有 q ⟹ 那道分支连同它的副作用一起删掉。
    //   ⚠ 而 `t̂ = 0`（被选样本全黑 / 全切向）这件事仍然照旧安全：`piSum·t̂ = 0` ⟹
    //   `Close` 把 `est.weight` 归 0（= 该像素无贡献），与"这个样本没有
    //   入射贡献"逐位一致。写成显式分支反而会把这条**已经成立**的等式藏起来。
    float pi = selectedTargetPdf;
    float piSum = selectedTargetPdf * float(selfM);
    for (uint i = 0u; i < push.neighborCount; ++i)
    {
        if ((cached & (1u << i)) == 0u)
            continue;  // 🔴 第一轮跳过的这里必须继续跳过（判据，见文件头）
        // 🔴 与第一步同一条 `neighborPixel(px, batch, i)`、同一个 `batch` ⟹ 这一轮重访的
        //    **就是**第一轮那批邻居（本段第二步之后没有第二次哈希，源树锚点钉着这件事）。
        const int2 nb = neighborPixel(px, batch, i);
        const SpatialSurface ns = surfaceAt(nb);
        const RestirGiReservoir r = reservoirAt(nb);
        // ⚠ 规格 §3.3 这里应当在**邻居**接收面上求值（`ps = t(被选样本, 邻居面)`，那个面提供
        //   normal **与材质**）。本仓的邻居材质是**有的**（`ns.material`），但这里传的是
        //   `cur.material` —— 与 temporal 的 `temporalP` 同一条裁决：**target 的材质只准来自
        //   当前接收面这一处**，两条 pass 一个口径。理由不是"邻居材质拿不到"（temporal 那边
        //   是真拿不到：历史图只有几何），而是"两处各写一份材质来源 = 两条 pass 的接受率
        //   不可比"，而可比性是这一整段论证的地基。台账 → docs/restir_standard_adoption.md §2。
        const float ps = restirGiTargetPdf(stream.acc.hit.point, stream.acc.est.incidence,
            stream.acc.hit.facing, selectedSky, sceneToRtSpace(ns.pos), ns.nrm, viewDir,
            cur.material);
        if (selected == int(i))
            pi = ps;
        piSum += ps * float(r.est.pooled);
    }
    stream.Close(pi, piSum * selectedTargetPdf);

    g_out0[px] = restirGiPackPoint(stream.acc);
    g_out1[px] = restirGiPackFacing(stream.acc);
    g_out2[px] = restirGiPackIncidence(stream.acc);
    // 元数据：`.x` 方差**原样透传**（本段不重算散布，与 temporal 对 `.x` 的处理同一条理由；
    // 换成"邻居合并后的真实散布"要 MIS，不在本段）。`.z` = 被选样本的天空 flag（字段契约 →
    // `restir_gi.slang`；`.y` 在 B′ 之后恒 0）。
    // 本臂历史从 **spatial** 提交（见文件头差异 ④），所以 `.z` 真的有跨帧读者：
    // 下一帧 temporal 拿它还原天空样本的方向，写错 = 方向与可见性一起错。
    g_outMeta[px] = restirGiRetainMeta(selfMeta, selectedSky ? 1.0 : 0.0);
}
