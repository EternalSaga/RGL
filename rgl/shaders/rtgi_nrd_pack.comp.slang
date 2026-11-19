// rtgi_nrd_pack.comp.slang —— RELAX-like 去噪尾的**入口 pack pass**（第二刀：guides 从占位换成真 G-buffer）。
//
// ## 这一刀改了什么 / 没改什么
//
// 第一刀本 pass 只做一件事：把 `rtgi_fixed` 抄成一张**形状**正确的图（`.w` 是占位）。从这一刀起
// 它变成**四张半分辨率输出的唯一生产者**：radiance / guides0 / guides1 / motion，输入除了半分辨率
// 入射 L，还加上全分辨率 G-buffer（depth / normal / metalrough / velocity）。
//
// **没改**的是那条主判据的口径：`.rgb` 仍逐字节等于 `rtgi_fixed.rgb`（`nrdPackRadianceHitDist` 只做
// `max(·, 0)`，非负的入射 L 上是恒等），所以「不接滤波时逐位不变」那条锚在 radiance 这一张上仍然成立。
// 另三张输出今天**没有消费者**（temporal 那侧下一刀接），它们本刀的正确性判据只有两条：
// ① 每个 texel 必写（不留上一帧的残值）；② 通道语义与本文件头一致（`rtgi_nrd_temporal` 按这张表读）。
//
// ## 🔴 真数据 / 假数据的逐通道边界（下一刀的判据只能建在「真」那几格上）
//
//   · **真** —— guides0.x = viewZ（`worldFromDepth` + `readSceneEyePos` 的欧氏距离，与
//     `restir_init.comp.slang::primary.viewDepth` 同一个式子）；guides1.xyz = 世界法向
//     （`scene.slang::octDecode` 单一来源）；guides0.y = 线性 roughness（G-buffer `.g`）。
//   · **真** —— motion.xy = UV 位移（`velocity.frag` 的 `.xy`，prev−cur 像素 ÷ 全分辨率）。
//     速度场门 `velocityField` 自本刀起有第二个派生源：`rtgi.nrd_shape` 也打开它
//     （`runtime_config.cppm::deriveVelocityField`），所以 `aa=off` / `aa=taa` 下也有这张图。
//     它只补偿相机运动 + 场景整体自旋，**没有逐物体运动**（per-entity 动画是债-35 的另一半）。
//     🔴 图侧把 `velocity` 声明成本 pass 的输入边、且 velocity pass 排在 pack **之前**
//     （`decorateVelocityPass` 的插入点 + `rtgiNrdPackPassDesc` 的末尾那条边）：漏掉任一，
//     pack 读到的是上一帧的速度场，NRD 按旧位移重投影（静态机位看不出来，一动就拖）。
//   · **真** —— radiance.w = hitDist（P1，2026-11-17）。来源 = 输入 9 `rtgi_hitdist`：
//     `restir_resolve` 交的**原始世界米制**命中距离（被选中的那条 reservoir 样本到接收面的
//     `length(hit.point − P)`），本 pass 只做归一化（下面「hitDist 的归一化」那节给推导与值域）。
//     🔴 历史做法是写**假常数 0.5**，而当时的理由（"本 pass 不追射线就拿不到"）今天仍然成立 ——
//     拿不到的是**本 pass 自己**算不出来，不是链上没有人算。所以这一刀的形态是"接一根输入边"，
//     而不是"在这里补一段算术"。
//     🔴 仍然**不许**拿 viewZ 冒充（那是「相机到表面」，不是「表面到命中点」，同一个像素上差的
//     是整个视线段，症状是边缘处历史被错判成可信）。判据 = `tests/test_restir_gi.cppm` 的
//     「真 hitDist 源树契约」：占位常数不许回来、`.w` 必须是 `nrdNormHitDist(...)` 的返回值。
//   · **真（分通道档）/ 常数 1.0（门关 + 外部臂）** —— guides0.z = 历史置信度（P3，2026-11-18）。
//     分通道档吃 `rtgi_nrd_shape.slang::nrdHistoryConfidence`（式子与阈值的**唯一来源**在那层），
//     入参是三件几何量：上一帧那一格的线性视深、上一帧相机看**本帧这个点**的线性视深预测、
//     法向点积。🔴 它**不读**任何辐射量（本帧 L / 历史颜色 / 空间梯度 / 方差 / M 全都不读）——
//     「拿单帧噪声当历史可信度」这条在 2026-11-12（空间梯度版）与 2026-11-14（时域梯度版 A2）
//     被读数否决**两次**，负读数 → `docs/nrd_shape_plan.md` §6.1.0.5，**不许重做**。
//     门关档与外部臂写**常数 1.0**（逐字同 P3 之前：外部尾的 confidence 走它自己的
//     `IN_*_CONFIDENCE` 通路，与这一格无关；门关档的 confidence 今天**没有消费者**）。
//   · **真** —— motion.z = mvZ（`viewZprev − viewZcur`，P3 起三档都写**真值**）。算式在
//     `rtgi_nrd_shape.slang::nrdMotionVectorZ`，缺的那个入参"上一帧的线性视深"由
//     `readTaaPrevViewProj()`（binding 30，TAA 区）给：对**本帧**重建出的世界点 `P` 乘一遍
//     上一帧的 proj·view，拿到的就是"上一帧相机看同一个 P 的线性视深"。
//     🔴 这条来源**不是** `h.a − viewZ`（那是 temporal 的输出图，pack 读不到，而且那是**循环定义**：
//     用历史去判历史）。mvZ 于是成为独立于历史的**预测量**，temporal 的深度判据才第一次有了
//     一个非历史的一侧（见 `rtgi_nrd_temporal` 文件头「P3」那节）。
//     ⚠ 三档都写：门关档与外部臂今天都不读 `.z`（自研尾门关的深度判据是旧的欧氏式，外部 NRD 的
//     REBLUR 也不用 MV.z）——写它不是为了有人读，是为了**别让这一格继续当假 0**（假 0 与真 0
//     在图上不可分辨，下一刀接 2.5D 判据时没法归因）。
//
// 上面这张表到 P3 为止**全部是真值**（分通道档），只剩门关/外部两档的 guides0.z 是常数 1.0。
// 别据"形状对了三档"给「已支持 NRD ABI」下结论（那是文件末尾「这不是 NRD 的 ABI」那一节）。
//
// ## hitDist 的归一化（P1：为什么是这个式子、值域、miss 取什么）
//
// NRD 的合同是「`IN_*_RADIANCE_HITDIST.w` 必须是**归一化**到 [0,1] 的命中距离，不是原始米数」，
// 而 REBLUR 的默认参数把这把尺定成**随视深与粗糙度变**的长度（抄的是契约、不是代码：本仓那份
// 式子在 `rtgi_nrd_shape.slang::nrdNormHitDist`，它是单一来源，本 pass 只是调用点）：
//
//     f(viewZ, rough) = (3·s + |viewZ|·0.1) · lerp(20, 1, specMagic(rough))   // 引擎单位，s=米刻度
//     h = saturate(t / max(f, 1e-6))                                            // ∈ [0,1]
//
// 为什么**必须**带 f 这个分母（而不是更显然的 `t/(t+viewZ)` 或 `min(t/tMax,1)`）：
//  · 归一化的作用是"多远算远"要**跟着这一格的置信尺度走**。同一个 30 cm 的命中，在近处粗糙面上
//    几乎是"打在表面上"（该给历史大权重），在远处光滑面上是"打在隔壁那个物体上"（该给小权重）。
//    `t/(t+viewZ)` 把这两件事混成一件（它对 f 的依赖只剩一个尺度比），而 `min(t/tMax,1)` 在
//    出厂 tMax=1000 m 下几乎恒 0（**整个信号被压扁**，比现在那个假 0.5 更坏）。
//  · 🔴 与 `rtgi_nrd_adapter`（外部尾）用**同一个** `nrdNormHitDist` 才有 P2 对撞的意义：两条尾
//    各用一把尺，"自研尾 vs 真 NRD"的差里就掺进了归一化之差，那正是本刀要避免的第二真相源。
// 值域与端点：`h = 0` ⟺ 命中就在接收面上；`h = 1` ⟺ 命中超过 f 米（已被 saturate 夹住）。
// **线性视深**吃的是 `sceneViewDepth(P)`（= dot(P−eye, 视线前向)），🔴 **不是**上面给 guides0.x 的
// 那个欧氏 `viewZ = length(P − eye)`：两者差一个 cosθ，斜面上能差 2 倍以上，而 f 里的 0.1 是**按
// 视深**标定的系数（NRD 的 IN_VIEWZ 同口径）。这是本文件里两个"viewZ"并存的全部理由，别合并。
// miss / 天空 / 空 reservoir：resolve 写 `push.tMax`（出厂 1000 m）当哨兵，经上式后**在近处**
// （|viewZ| ≲ 1e4）恒为 1、在**极远**面上会略小于 1（`tMax < f` 时），读数见 op26 的 ⑧⑨。
// 天空 texel 不走这条路：`valid == false` 时本 pass 直接写 **0**（与 guides 的 `.w = 0` 同一个
// "这一格没有信息"的表示），不拿哨兵冒充"射线打到了很远"。
//
// ## 这不是 NRD 的 ABI
//
// NRD v4.18 的 `IN_NORMAL_ROUGHNESS` 是 R10G10B10A2/OCT 单张图、`IN_*_RADIANCE_HITDIST` 在 REBLUR
// 下要 YCoCg + 归一化 hitDist、RELAX 才允许 hitDist 退化成一个常数权重。本文件把 normal 与 roughness
// **拆成两张图**（guides0 / guides1）也不是它的形态：拆开是为了让 temporal 能只读 guides0 做深度判据、
// 只在真要看法向时才读 guides1。语义/通道/公式的单一来源 = `rtgi_nrd_shape.slang`（那份文件头列了
// 与真 NRD 的全部差异），本文件只是它的绑定面。
//
// ## 🔴 π 契约（本文件永远不许出现 π）
//
// 输入 `rtgi_fixed` 是入射 L（= E/π，`rtgi_units.slang` 是 π 的唯一出处），输出 radiance 还是 L；
// guides 三张是几何/材质量，与 π 无关。将来做 demodulation（入射 L → 出射 radiance）时换算住在
// `rtgi_nrd_shape.slang::nrdToOutgoing`，改动落点是本文件那一行调用，不散进 à-trous 或消费者。
//
// ## 半分辨率对齐口径（逐字照 trace / skynee / à-trous，别改）
//
// `gpix = rtgiSignalFullPix(tid)` 取块左上纹素、uv 取**那个纹素自己的中心** `(gpix + 0.5) / full`。
// 四张输出与
// `rtgi_fixed` 逐格同尺寸（半分辨率 = 渲染网格 / kRtgiSignalScale），越界守卫吃的是 à-trous 那三个
// pass 用的同一对 `halfW/halfH`——两端不同口径的话，尾部一列/一行会静默留在上一帧的值里
// （storage image 不逐帧清）。
//
// 🔴 这条口径**同时是消费者的口径**：「半 texel `i` 的样本 = 全像素 `2i` 的中心」的反函数收在
//   `rtgi_nrd_shape.slang::nrdHalfSampleUv` / `nrdHalfTexelAt`（temporal 的重投影吃它）。
//   2026-11-14 之前消费者按**块中心**理解（`(i + 0.5)/half`），与本行差 0.5 个全像素。
//   🔴 修法只能在消费者那侧：把这里的**取块左上**改成取块中心（偏移 +D/2、或对 D×D 取平均）会把
//   radiance 与它的 guides/velocity 拆成两个世界点（四张输出不再说同一个点），是同一处错位的
//   镜像。判据 = `tests/test_restir_gi.cppm` 的「nrd 自研尾半像素对齐源树契约」③④。
//
// ## 绑定面（0..9 自由；`import scene` 带出的头区在 22，不撞）
//
//   0 = `rtgi_fixed`（半分辨率入射 L，RGBA16F，SAMPLED）
//   1 = depth（全分辨率 eD32Sfloat，`Load` 直取不占 sampler）
//   2 = gbuffer_normal（全分辨率 RG16_SNORM oct）
//   3 = gbuffer_metalrough（全分辨率 RGBA8_UNORM，`.g` = 线性 roughness）
//   4 = velocity（全分辨率 RGBA16F；`.xy` = prev−cur 像素、`.z` = 有效位；口径见 `velocity.frag`）
//   5 = `RWTexture2D<float4>` 输出 radiance（半分辨率 RGBA16F，STORAGE）
//   6 = `RWTexture2D<float4>` 输出 guides0（半分辨率，STORAGE）
//   7 = `RWTexture2D<float4>` 输出 guides1（半分辨率，STORAGE）
//   8 = `RWTexture2D<float4>` 输出 motion（半分辨率，STORAGE）
//   9 = `rtgi_hitdist`（半分辨率 RGBA16F，SAMPLED）= resolve 交的**原始米制**命中距离，`.x` 存值、
//       `.gba` = 0；miss/天空那一格 resolve 写 `push.tMax`。只有 `.x` 有定义（本 pass 也只读 `.x`）。
//  10 = `rtgi_fixed2`（半分辨率 RGBA32F，SAMPLED）= P2a 第 2 步 specular 那一路的入口，
//       分通道档那一格里是 resolve 写的 `specularDemod`（已除 F0）。门关档**别名**到 binding 0 那张
//       `rtgi_fixed` 的采样槽并一次都不读（`push.splitTail = 0`）。
//  11 = `RWTexture2D<float4>` 输出 specular 那一路的 radiance（半分辨率 RGBA16F，STORAGE）。
//       门关档**别名**到 binding 5 的存储槽并一次都不写。唯一读者 = `rtgi_nrd_temporal_spec`。
//  12 = `RWTexture2D<float4>` 输出**线性视深**（P3，半分辨率 RGBA16F，STORAGE）= 自研尾分通道档里
//       附件 `rtgi_nrd_viewz` 的唯一写者（读者 = `rtgi_nrd_temporal` 的两条实例，两路共享同一张）。
//       ⚠ 外部臂那张同名附件的写者是 `rtgi_nrd_adapter`（NRD 的 `IN_VIEWZ`），**两档互斥**
//       （`nrd_external` 与 `nrd_split_tail` 同时开 = 拒启动），所以这张图恒只有一个写者。
//       门关/外部档**别名**到 binding 5 的存储槽并一次都不写。
//  13 = `rtgi_nrd_hist`（半分辨率 RGBA16F，SAMPLED）= **上一帧**的慢历史，P3 只读它的 `.a`
//       （= 上一帧那一格的线性视深）当 confidence 的 `prevZ`。
//       🔴 这是本 pass **唯一**一处跨帧读（P3 起）。门关/外部档**别名**到 binding 0 那张 `rtgi_fixed`
//       的采样槽（同规格：半分辨率 RGBA16F）并一次都不读 —— 外部臂的图里**没有** `rtgi_nrd_hist`
//       这张附件，真去领槽会当场失败，所以别名不是可选的写法。
//  22 = `scene.slang` 的 `sceneHeader`（`import scene` 带出，`worldFromDepth` 吃它的 skyInvVP）
//  30 = `scene.slang` 的 `sceneTaa`（P3：`readTaaPrevViewProj()` 的 prevViewProj = mvZ 那个
//       **独立于历史**的来源）。三档都映射（mvZ 三档都写，见文件头那张真/假表）。
//
// ⚠ `import scene` 会把 scene 的**全部** 8 段（22 / 27 / 28 / 29 / 30 / 31 / 32 / 35）一起写进
// compute binding 接口表（`compute_bindings_generated.cppm`），而本 pass 今天真吃 22 与 30 两段
// （P3 之前只有 22）——与 `rtgi_atrous` / `rtgi_upsample` 完全同形，不是本文件多带了东西。
// 节点体按**名字**映射，声明了但没映射的段不报错（`resolveComputeBindings` 只咬
// "映射了表里没有的名字"）⟹ 反向的洞只能由源树锚点堵：`readTaaPrevViewProj` 在场而 mapping 里
// 没有 `sceneTaa` = 读到别的图的内容，VVL 不响、画面照动（判据 = `tests/test_restir_gi.cppm`
// 的「P3 真 mvZ 与历史置信度源树契约」③）。
//
// ## 确定性（P3 起本节的原话**只对门关/外部两档成立**，写清楚）
//
// 输入只有 push（两对尺寸）与纹理内容：不读时钟、不用随机设备、不引入 sampler。
// **门关/外部档**：不做跨帧读取（binding 13 那枚描述符是别名、一次都不读），输出的每个 texel
// 都是**同帧**输入的确定性函数 ⟹ 本 pass 本身不给门关逐位锚引入新数值路径
// （跨帧状态从 `rtgi_nrd_temporal` 才开始出现）。
// **分通道档**（P3）：多一条跨帧读（binding 13 的 `.a`），所以这一档的 pack 与 temporal 一样
// 「同输入跑两遍不保证逐位同」——它的验收判据因此也不是逐位锚，而是 temporal 那侧的统计读数。
// ⚠ 这条跨帧读**只在 `push.splitTail != 0` 那一支发生**，而门关档连描述符都是别名 ⟹ 门关
// 逐位锚（`93be0118` 一族）的"pack 无跨帧路径"这条前提在本刀之后仍然逐字成立。

import scene;          // worldFromDepth（binding 22 头区）/ octDecode（法向解码单一来源）
                       // + readSceneEyePos / sceneViewDepth（P1：hitDist 归一化吃**线性**视深）
                       // + P3：readTaaPrevViewProj / mulM（binding 30 的 TAA 区 = mvZ 的来源）
import rtgi_nrd_shape; // nrdPackRadianceHitDist / nrdMotionVectorUV / nrdPackConfidence / nrdPackMotion
                       // + nrdNormHitDist（P1 真 hitDist 的归一化**单一来源**，与外部尾同一个函数）
                       // + P3：nrdMotionVectorZ / nrdHistoryConfidence / nrdHalfSampleUv / nrdHalfTexelAt
import rtgi_signal_grid;  // 信号网格 ↔ 渲染网格的换算本体（倍数不在本文件写死）

/// push constant（compute-push 反射管线提取，C++ 侧 = compute_push_types_generated 同名 struct）。
/// 布局 = 7 个 4B 槽、零 padding、28B（P1.5 加米刻度 → 5 格；P2a 加 `splitTail` → 6 格；
/// P4a 加 `wetSpecFilter` → 7 格。全部**追加在末尾**，前面的偏移一格都不动）；
/// 尺寸契约单一落点 = `rgl_reflect_compute_push` 生成物
/// （理由逐字同 `rtgi_trace.comp.slang` 那段，不在 shader 里手写 assert）。
/// 🔴 后两格从第一刀的 `pad0/pad1` **换名成 fullW/fullH**：本 pass 现在要读全分辨率 G-buffer，
/// 「按哪张图的 extent dispatch」与「G-buffer 有多大」是两件事，只给一对尺寸的话，尾部一列会
/// 按错的口径 clamp（而那种错在 radiance 上是恒等的、看不出来）。
struct RtgiNrdPackPush
{
    uint  halfW;  // 输出图宽 = dispatch 覆盖的像素宽（越界守卫）
    uint  halfH;  // 输出图高
    uint  fullW;  // 渲染网格宽（半→全纹素换算、uv 归一化、motion 的分辨率归一）
    uint  fullH;  // 渲染网格高
    // P1.5（2026-11-17）：命中距离归一化的**米刻度** s（引擎单位 / 真实米）。
    // 🔴 与 `restir_resolve` 的 `hitDistMeterScale` **同一个活值**（`rtgi.denoise
    //   .hitdist_meter_scale` → `RtgiDenoiseLive`），两条消费路各填一份就必须同源；
    //   两档不一致的现场 = 自研尾与外部 NRD 臂对"多远算远"给出两个答案，P2 对撞失去可比性。
    //   值 1.0 逐字回到 NRD 标准档（`3·1 + 0.1|z|`，IEEE 下 3.0*1.0 逐位是 3.0）。
    float hitDistMeterScale;
    /// P2a 第 2 步（门 `rtgi.nrd_split_tail`）：1 = 本 pass 还写**第五张**输出（specular 那一路的
    /// radiance，binding 11），来源是 binding 10 那张 `rtgi_fixed2`（= resolve 分通道档写的
    /// `specularDemod`）；0 = 一次都不读 binding 10、一次都不写 binding 11。
    /// 🔴 唯一决定点 = 装配层折好的那条合取（图侧 `rtgiNrdPackPassDesc` 的 `splitTail` 决定挂不挂
    ///   那两条边、节点体决定领哪两枚槽、本格决定读不读它们）：三处各判一次就是本仓那条"图边指 A
    ///   而描述符指 B"。门关档那两枚描述符**别名**到 `g_fixed` / `g_outRadiance`（同规格），
    ///   靠本格为 0 保证零读零写 —— 与 `restir_resolve` 的 binding 15/16 同一手法。
    /// ⚠ 本格**不改变**前四张输出的一个字节（radiance 那条式子与本刀之前逐字同），所以门关/出厂/
    ///   外部三档的逐位锚不受它影响。
    /// 🔴 P3（2026-11-18）起本格**还多管两件事**（同一道门，不新增位）：读 binding 13 那张历史算
    ///   confidence（写进 guides0 `.z`）、写 binding 12 那张线性视深附件。判点仍只有这一个 bool，
    ///   两侧（图侧挂边 / 节点体领槽 / shader 读不读）同源。
    /// P4a（2026-11-19）另加一枚 `wetSpecFilter`（下面那格）——**不要**把它并进本格：
    /// `splitTail` 是"图形态"（两路链在不在），`wetSpecFilter` 是"能力组"（湿面后置滤波挂不挂），
    /// 两枚各自与自己的合取同源。并成一枚的现场 = 关掉能力组会连带把整条 spec 链关掉。
    uint  splitTail;
    /// P4a（门 `rtgi.denoise.wet_spec_filter` 与 `rtgi.nrd_split_tail` 的**合取**，装配层折好）：
    /// 1 = 本 pass 还写**第六张**输出 `rtgi_wet_weight`（binding 14，`.x` = 湿面权重、其余三格 0），
    /// 值 = `nrdWetSpecWeight(g_metalrough.g)`（阈值与标定来历在那条纯函数处，**Bistro 标定**）；
    /// 0 = 一次都不写 binding 14。
    /// 🔴 与图侧"挂不挂那条输出边"、节点体"领不领那枚存储槽"同源于**同一个** bool。门关/其它档
    ///   该描述符**别名**到 `g_outRadiance` 的存储槽（SPV 无条件声明 binding 14，mapping 必须覆盖），
    ///   靠本格为 0 保证一次都不写 —— 漏判 = 把 radiance 盖成权重（画面当场全黑/全白，响亮）。
    /// ⚠ 本格**不改变**前五张输出的一个字节 ⟹ 三枚门关/出厂逐位锚不受它影响。
    uint  wetSpecFilter;
    /// P4c（2026-11-19，**热载**）：湿面距离权重的远处平台高度 ∈ [0,1]（配置
    /// `rtgi.denoise.wet_far_weight`，出厂 **0.0**）。唯一消费点 = 下面 `g_outWetWeight` 那条写式
    /// 里的 `nrdWetSpecWeight(…, push.wetFarWeight, push.wetFarEnd)`（式子住
    /// `rtgi_nrd_shape.slang::nrdWetDistanceWeight`，那里写了为什么用 `max` 而不是相加；
    /// P4d 起**衰减终点也不再是本文件的常数**，它 = 下面那枚 `wetFarEnd`）。
    /// 🔴 **逐帧现取活值**（与 `hitDistMeterScale` 同一条纪律）：抄进成员 = 热载改不到，而这枚键的
    ///   存在理由就是"用户在现场边看边调"。
    /// 🔴 0 = **出厂档** ⟹ 前五张一格不动、第六张的 `.x` 也逐位同（`.y` 与本格无关）⟹ 出厂/门关/
    ///   P4b 的 F1 三枚逐位锚都不受它影响。值域 [0,1] 的判点在解析期（`readRtgiDenoiseTuning`），
    ///   本层不再夹一次（两处判 = 两处可以判得不一样）。
    float wetFarWeight;
    /// P4d（2026-11-19，**热载**）：上面那条 `farFloor` 的**衰减终点**（米，出厂 **30.0**）。
    /// 唯一消费点 = 下面 `g_outWetWeight` 那条写式里的 `nrdWetSpecWeight(…, push.wetFarEnd)`
    /// （式子住 `rtgi_nrd_shape.slang::nrdWetDistanceWeight`；**shader 里没有 30 的副本**，
    /// 默认只在 `RtgiDenoiseTuning::wetFarEnd` + `configs/runtime.lua`）。
    /// 🔴 它与 `wetFarWeight` 是**正交**的两件事：本枚管**覆盖到哪一米**，那枚管**平台多高**。
    ///   出厂 30 = 与 P4c 逐位同的那一档 ⟹ P4c 的 A25 归档就是本枚 30 档的对照物。
    /// 🔴 合法域 `> 12`（`smoothstep(12,12,·)` 是退化式）；判点在解析期，本层不夹不判。
    /// 🔴 与 `hitDistMeterScale` / `wetFarWeight` 同一条纪律：**逐帧现取活值**，抄进成员 = 热载改不到。
    float wetFarEnd;
};

[[vk::binding(0, 0)]] Texture2D<float4> g_fixed;
[[vk::binding(1, 0)]] Texture2D<float> g_depth;
[[vk::binding(2, 0)]] Texture2D<float2> g_normal;
[[vk::binding(3, 0)]] Texture2D<float4> g_metalrough;
[[vk::binding(4, 0)]] Texture2D<float4> g_velocity;
[[vk::binding(5, 0)]] RWTexture2D<float4> g_outRadiance;
[[vk::binding(6, 0)]] RWTexture2D<float4> g_outGuides0;
[[vk::binding(7, 0)]] RWTexture2D<float4> g_outGuides1;
[[vk::binding(8, 0)]] RWTexture2D<float4> g_outMotion;
// P1（真 hitDist）：resolve 本帧刚写的原始世界命中距离（米，`.x`）。
// 🔴 排在四张输出**之后**是登记顺序，不是契约：节点体按**变量名**烘 mapping（见文件头那条
// `resolveComputeBindings`），位序不指错图。承重的是"这条输入边 + 这条 mapping"同生同死
// （图侧 = `rtgiNrdPackPassDesc` 的末尾那条读边；同源判点 = `rtgiHitDistName`）。
[[vk::binding(9, 0)]] Texture2D<float4> g_hitdist;
// ── P2a 第 2 步（门 `rtgi.nrd_split_tail`）的两条：specular 那一路进滤波器的入口 ──
// 🔴 **无条件声明**（SPV 里恒有这两条 binding，节点体的 mapping 必须覆盖它们），读不读 / 写不写由
//   `push.splitTail` 决定 —— 与 `restir_resolve` 的 binding 15/16、à-trous 的 `g_len` 同一手法。
//   门关档那两枚描述符由节点体**别名**到 `g_fixed` 的采样槽 / `g_outRadiance` 的存储槽（同规格：
//   都是半分辨率 RGBA16F），靠门位 0 保证零读零写。
// ⚠ `g_specular` 读的是 `rtgi_fixed2`，而这一格在**三种档**里是三个不同的量（门关自研尾 = 二阶矩、
//   外部臂 = specular + 归一化 hitDist、分通道档 = specularDemod）。别名只在门关发生，而门关档
//   本条一次都不读 ⟹ 没有"读到二阶矩当 specular 用"这条路；真读它的那一档，写者就是同一个
//   resolve 的 `splitTail` 分支（同源，不给它第二种可能）。
[[vk::binding(10, 0)]] Texture2D<float4> g_specular;
[[vk::binding(11, 0)]] RWTexture2D<float4> g_outRadianceSpec;
// ── P3（2026-11-18）的两条：真 mvZ / confidence 的落点与来源 ──
// 🔴 与上面两条同一手法：**无条件声明**（SPV 恒有这两条 binding，mapping 必须覆盖），读不读 /
//   写不写由 `push.splitTail` 决定；门关/外部档由节点体**别名**到已有的同规格槽
//   （`g_outViewZ` → `g_outRadiance` 的存储槽；`g_history` → `g_fixed` 的采样槽）。
// ⚠ `g_history` 这一枚**必须**是别名而不是"门关档不映射"：外部臂的图里没有 `rtgi_nrd_hist`
//   这张附件（它属于自研尾那 14 张），真去领槽会当场失败；而 SPV 声明了它，mapping 少一条
//   = 启动期抛（响亮，但那是无关的缺件）。
// 🔴 本 pass 从 P3 起**有**一处跨帧读（就是这一枚的 `.a`），见文件头「确定性」那节。
[[vk::binding(12, 0)]] RWTexture2D<float4> g_outViewZ;
[[vk::binding(13, 0)]] Texture2D<float4> g_history;
// ── P4a（2026-11-19，门 `rtgi.denoise.wet_spec_filter`）的一条：湿面权重的落点 ──
// 🔴 与上面四条同一手法：**无条件声明**（SPV 恒有这条 binding，mapping 必须覆盖），写不写由
//   `push.wetSpecFilter` 决定；关档由节点体**别名**到 `g_outRadiance` 的存储槽（同规格：半分辨率
//   RGBA16F storage），门位 0 保证一次都不写。
// ⚠ 为什么单独一张图而不是"挤进 guides0 的某格"：guides0 的四格有契约载荷（viewZ/rough/conf/valid，
//   见 `rtgi_nrd_temporal` 的读法），借一格 = 下一刀想改 guides 时两个消费者互相解释。
[[vk::binding(14, 0)]] RWTexture2D<float4> g_outWetWeight;

[[vk::push_constant]] RtgiNrdPackPush push;

// 天空判据：**逐字同** trace / rtgi_temporal / skynee / à-trous 的 kFarDepth（几方必须同一个数，
// 理由在 rtgi_temporal 那条：阈值不一致会在中间那条深度带上出现「这边当表面、那边当天空」。
// ⚠ `rtgi_nrd_temporal` **不吃**这个数：它读的是本 pass 写进 guides0.w 的有效位，同一判据只留一处）。
static const float kFarDepth = 0.9999;

// 门关/外部档的 confidence 占位值（分通道档 P3 起换成 `nrdHistoryConfidence` 的真值）。
// ⚠ 这里原来还有另两枚占位：`kPlaceholderHitDist = 0.5`（P1 换真 hitDist 后无读者）与
//   `kPlaceholderMvZ = 0.0`（**P3 换真 mvZ 之后无读者**，故删 —— 占位常数留在文件里比删掉更坏，
//   下一个人会以为 `.z` 还是它）。
static const float kPlaceholderConfidence = 1.0; // guides0 .z 在门关/外部档的取值（无消费者）

[shader("compute")]
[numthreads(8, 8, 1)]  // 与图侧装饰器申报的 RgComputeDesc::workgroup 逐字一致（同链上其余 pass）
void main(uint3 tid : SV_DispatchThreadID)
{
    // 边界：dispatch 组数按 ceil(half/8)，非整除时尾部线程越界。**必须**早退（越界写 storage
    // image 是内存破坏，VVL 未必抓到）。同 rtgi_atrous / rtgi_upsample 那条。
    if (tid.x >= push.halfW || tid.y >= push.halfH)
        return;

    const int2 px = int2(tid.xy);
    // 半分辨率 → 全分辨率左上纹素（口径见文件头）。`min` 是**防御性 clamp**：当前半分辨率口径是
    // floor(full/2)（resolvedRtExtent → scaleRtExtent），2·(halfW−1) ≤ fullW−2 本来就不越界；
    // 但 resolvedRtExtent 的第一分支允许附件声明**独立 extent**（那时 half ≠ floor(full/2)），
    // 尾部线程就会读到 fullW 之外。越界 Load 在 Vulkan 下返回 (0,0,0,1) ⟹ 深度 0 会被当成
    // 「贴脸表面」，比 clamp 到边缘更坏，所以不赌它。
    const int2 gpix = min(rtgiSignalFullPix(px), int2(int(push.fullW) - 1, int(push.fullH) - 1));

    const float d = g_depth.Load(int3(gpix, 0));
    const bool valid = d < kFarDepth;

    // viewZ = 眼到表面点的**欧氏距离**（不是 −z）。uv 取**所读 depth 纹素自己的中心**，
    // 逐字同 trace / skynee：两套坐标不一致时，「这个 texel 的 L」与「我重建的这个表面点」
    // 不是同一个点，那种错不报错，症状是 guides 贴错表面。
    const float2 uv = (float2(gpix) + 0.5) / float2(float(push.fullW), float(push.fullH));
    // 🔴 天空/无效像素**不**做远平面反投影：d=1 时 clip.w→0，worldFromDepth 可能产出 inf/NaN，
    // 而 guides 的契约（NRD 与自研 temporal 都一样）是「guide 里不许有 inf」。.w=0 已经足以
    // 让 temporal 早退，但相邻格仍会读到 .x 做拒绝比较；写 0 让那条比较也保持在有限域。
    const float3 P = valid ? worldFromDepth(uv, d) : float3(0.0, 0.0, 0.0);
    const float viewZ = valid ? length(P - readSceneEyePos()) : 0.0;
    // 🔴 与上面那枚**并存、不许合并**（本文件里两个"viewZ"的全部理由）：这一枚是**线性视深**
    // （= `clip.w`，`sceneViewDepth` 的口径），P1 拿来喂 `nrdNormHitDist` 的分母、P3 拿来算 mvZ
    // 与写 `rtgi_nrd_viewz`；上面那枚欧氏距离是 guides0 `.x` 的载荷（门关档那条冻结的深度判据
    // 吃的就是它）。两者差一个 cosθ，斜面上能差 2 倍以上。
    const float viewZLinear = valid ? sceneViewDepth(P) : 0.0;
    // P3：上一帧相机看**同一个世界点**的线性视深（🔴 独立于历史的预测量，矩阵给的）。
    // `mulM` + `readTaaPrevViewProj` 逐字同 `rtgi_temporal` / `velocity.frag` 那一族消费点，
    // 口径 = **抖动后**的 prev proj·view（列组合惯例）。天空格不反投影 ⟹ P 是原点，直接写 0。
    const float prevViewZExpected = valid
        ? mulM(readTaaPrevViewProj(), float4(P, 1.0)).w
        : 0.0;

    // 法向走 `scene.slang::octDecode` **单一来源**（light / ssr_trace / rtgi_trace / à-trous 同一份）。
    const float3 n = octDecode(g_normal.Load(int3(gpix, 0)).xy);
    // roughness 取 G-buffer `.g`（`.r` = metallic，本链的 guides 今天不带它——RELAX 要的是
    // roughness + albedo 的 demodulate 因子，那是接真 NRD 那一刀的活，不在这里顺手加）。
    const float rough = g_metalrough.Load(int3(gpix, 0)).g;

    // 运动矢量：`velocity.frag` 的 `.xy` 已是 prev−cur **像素**（基空间，抖动已扣掉），`.z` 是有效位。
    // 除以**全分辨率**（不是半分辨率）：那张图按全分辨率像素单位写，除错档会慢/快 2 倍——
    // 症状是历史沿运动方向错开半个像素，画面"能动"、只是边缘发糊。
    // 🔴 `.z = 0`（上一帧相机背后 / 非有限兜底）时 `.xy` 也是 0，两个条件都要进 `mvValid`：
    //    只信 `.z` 而位置无效的像素会把历史从画面左上角搬过来。
    const float4 vel = g_velocity.Load(int3(gpix, 0));
    const float2 mvUV = nrdMotionVectorUV(vel.xy, float2(float(push.fullW), float(push.fullH)));
    const bool mvValid = valid && vel.z > 0.5;

    // ── 四张输出：每个 texel **必写**（含天空/无效分支），未初始化 texel 会被 temporal 当成
    //    「上一帧的某个值」读进来。逐字同 trace 那条理由。
    //
    // radiance：与第一刀逐位同。天空也照这条式子写（`rtgi_fixed` 在天空 texel 上本来就是 0，
    // trace 的天空分支写全零）——不另立「天空写 0」的第二形态，否则同一张图出现两种天空表示，
    // 下游每处判据都要各写一条。
    // radiance.w（P1 真 hitDist）：`.x` 是米，归一化走单一来源 `nrdNormHitDist`，
    // 线性视深走 `sceneViewDepth(P)`（🔴 不是 guides0.x 那个欧氏 viewZ，推导与值域见文件头那节）。
    // `max(..., 0)`：负距离不是本链会产出的值（resolve 写的是 `length(...)`），夹一下是为了
    // 让"saturate 只夹上界"那类错不会经由这张图混进 NRD（判据 = op26 的 ⑤(d)）。
    // 天空/无效格**不读**那条输入：写 0，与 guides 的 `.w = 0` 同一个"这一格没有信息"的表示
    // （哨兵 tMax 是"射线打到了远界"的意思，天空那一格连射线都没有）。
    const float hitMeters = valid ? max(g_hitdist.Load(int3(px, 0)).x, 0.0) : 0.0;
    const float normHitDist = valid
        ? nrdNormHitDist(hitMeters, viewZLinear, rough, push.hitDistMeterScale)
        : 0.0;
    g_outRadiance[px] = nrdPackRadianceHitDist(g_fixed.Load(int3(px, 0)).rgb, normHitDist);

    // ── P3：历史置信度（**只在分通道档**算，门关/外部档连 binding 13 都不读）──
    // 落点 = 上一帧历史那一格（`prevPx`），口径与 temporal 的重投影**逐字同一套**：
    //   样本点 UV（`nrdHalfSampleUv`，不是块中心）+ 已经按全分辨率归一的 UV 位移 → `floor` 量化
    //   （`nrdHalfTexelAt`）。两处各写一份的话，两档的 `prevPx` 会差一格，而那一格同时决定
    //   conf 与"混不混历史"—— 差一格的形态是"conf 说信、判据说拒"，画面上没有读数能归因。
    // 🔴 读的每一样都是**几何量**：历史的 `.a`（线性视深）、矩阵给的预测、本帧 gbuffer 的法向。
    //   **没有**辐射量（见文件头那张真/假表那条 🔴）。
    float confidence = kPlaceholderConfidence;
    if (push.splitTail != 0u)
    {
        const float2 halfSize = float2(float(push.halfW), float(push.halfH));
        const int2 prevPx = nrdHalfTexelAt(nrdHalfSampleUv(px, halfSize) + mvUV, halfSize);
        // 越界 / 速度无效 / 天空格 → conf = 0（`nrdHistoryConfidence` 内部还各自挡 prevZ≤0、
        // 预测≤0、非有限三态，这里只挡"根本不该去 Load"的那两种：越界读会拿到 (0,0,0,1)）。
        const bool prevInside = all(prevPx >= int2(0, 0))
            && prevPx.x < int(push.halfW) && prevPx.y < int(push.halfH);
        if (mvValid && prevInside)
        {
            const float prevZ = g_history.Load(int3(prevPx, 0)).a;
            // `nPrev` = **本帧** gbuffer 在 `prevPx` 上的法向（不是上一帧法向 —— 缺那张历史法向图，
            // 与 `rtgi_nrd_temporal` 那条已知边界同一条；别在注释里把它说成上一帧的）。
            const int2 gpixPrev = min(rtgiSignalFullPix(prevPx),
                int2(int(push.fullW) - 1, int(push.fullH) - 1));
            const float3 nPrev = octDecode(g_normal.Load(int3(gpixPrev, 0)).xy);
            confidence = nrdHistoryConfidence(prevZ, prevViewZExpected, dot(n, nPrev));
        }
        else
        {
            confidence = 0.0;
        }
    }

    // guides0：viewZ（欧氏）/ roughness / confidence / valid。
    // 🔴 天空 texel 上 viewZ 是**远平面反投影**的产物（clip.w → 0，可能非有限），它唯一的契约是
    // `.w = 0`：读 `.x` 之前必须先查 `.w`。`rtgi_nrd_temporal` 正是这么用的——无效像素直接早退，
    // 而邻居格只拿 `.x` 做**拒绝**比较（NaN 参与 `<=` 恒 false = 保守拒混，不会把天空的值混进陆地）。
    // `.z`（P3）：分通道档 = `nrdHistoryConfidence` 的真值，门关/外部档 = 上面那枚常数 1.0。
    // ⚠ 门关档这一格今天**没有消费者**（那一条 temporal 走旧式、帽子不含 conf），写 1.0 是
    //   保持与 P3 之前逐字同，不是为了给谁乘。
    g_outGuides0[px] = float4(viewZ, rough, nrdPackConfidence(confidence),
        valid ? 1.0 : 0.0);

    // guides1：世界法向，`.w` 写 0 而**不是** roughness（roughness 在 guides0.y，见文件头「不是 ABI」）。
    // 无效像素写**全零向量**：零向量的 `dot` 恒 0 ⟹ 任何法向判据都拒它，失败形态是"少一次混历史"，
    // 而不是"把天空那格的垃圾法向当成一个朝上的面混进来"。
    g_outGuides1[px] = valid ? float4(n, 0.0) : float4(0.0, 0.0, 0.0, 0.0);

    // motion：`.xy` = UV 位移、`.z` = **真** mvZ（P3：`prevViewZExpected − viewZLinear`，两者都是
    // **线性**视深）、`.w` = 有效位（1 = 有表面**且**有有效速度）。
    // ⚠ 本刀**不**在这里把无效位移清成 0：`velocity.frag` 在「上一帧相机背后」与「非有限兜底」两条
    // 分支都写 float4(0,0,0,0)，即 `.z = 0` 时 `.xy` 本来就是 0 ⟹ 两种写法逐位相同，而带 `.w` 的
    // 形态让下游想改成"拒绝混合"时不必先猜位移是不是垃圾。
    // 🔴 mvZ 与 mvValid **不同门**：三档都写（门关/外部档今天没人读它，见文件头那张真/假表）。
    // 天空格 `prevViewZExpected` 与 `viewZLinear` 都是 0 ⟹ mvZ 逐位 0，与旧那条假 0 同值，
    // 所以"天空那一格"不会因为本刀多带一个非有限数。
    g_outMotion[px] = nrdPackMotion(mvUV, nrdMotionVectorZ(prevViewZExpected, viewZLinear),
        mvValid ? 1.0 : 0.0);

    // ── P3：线性视深那张图（`rtgi_nrd_viewz`，分通道档专用；两路 temporal 共读同一张）──
    // 存在的理由：`rtgi_nrd_temporal` **不 import scene**（不重建世界点，绑定面因此少 8 段，
    // 这条性质由 `tests/test_compute_bindings.cppm` 钉着），所以"上一帧该在哪条视深上"这件事
    // 只能由 pack 换算好交过来。写的是**线性**视深（与 NRD 的 `IN_VIEWZ`、与上面 mvZ 的两侧
    // 同一个测度）；🔴 不是 guides0 `.x` 那个欧氏距离。
    // 天空/无效格写 0：与 guides0 `.w`、radiance `.w` 同一个"这一格没有信息"的表示，而
    // temporal 那侧 `prevViewZExpected > 0` 那条守卫正好把它拒掉。
    // ⚠ 门关/外部档这一枚描述符别名到 radiance 的存储槽，漏判 = 把 radiance 盖成视深（响亮）。
    if (push.splitTail != 0u)
        g_outViewZ[px] = float4(viewZLinear, 0.0, 0.0, 0.0);

    // ── P2a 第 2 步：specular 那一路的本路 radiance（门 `rtgi.nrd_split_tail`）──
    // 🔴 **与上面那条 radiance 同一个算子、同一个 `normHitDist`**：两路共用一份 guides / motion /
    //   hitDist（`docs/denoiser_replay_plan.md` §4「两路共享 guides 与同一份 variance」），
    //   差别只在 radiance 那一格来自哪张图。给 specular 另算一份 hitDist 归一化 = 同一个表面
    //   两个置信尺度，两路的时域复用会判得不一样，而对撞时那份差**不是**"两路信号不同"。
    // 天空/无效格与 diffuse 路同形：`rtgi_fixed2` 在那些 texel 上本来就是 resolve 写的全零，
    //   所以这里不另立第二条天空分支（同一张图两种天空表示 = 下游每处判据都要各写一条，
    //   逐字同上面 radiance 那节的理由）。
    // ⚠ 门判错的现场不是"少一张图"：门关档 `g_outRadianceSpec` 别名到 `g_outRadiance`，
    //   漏判 = 把 diffuse 那一路的本帧 radiance 盖成 specular（画面当场差一大截，响亮）。
    if (push.splitTail != 0u)
        g_outRadianceSpec[px] = nrdPackRadianceHitDist(
            g_specular.Load(int3(px, 0)).rgb, normHitDist);

    // ── P4a：湿面权重（门 `rtgi.denoise.wet_spec_filter`；读者 = `rtgi_wet_spec_filter`）──
    // 只在能力组合取为真时写（关档那枚描述符是 radiance 存储槽的别名，多写一次 = 盖掉 radiance）。
    // 阈值/式子 = `rtgi_nrd_shape.slang` 的 `nrdWetSpecWeight` / `nrdWetRoughnessWeight` 唯一落点
    // （那里写了"Bistro 标定、换资产要重测"与为什么用 smoothstep）。天空/无效格写 **0**：与 guides
    // `.w = 0`、radiance.w、viewz 同一套"这一格没有信息"的表示，而读者那侧 `!(wet > 0)` 的早退正好
    // 把它并进"原样透传"那一支 ⟹ 本 pass 不需要第二条天空判据。
    //
    // 通道语义（P4b 起两格有人读，其余两格恒 0）：
    //   · `.x` = roughness 因子 × 距离因子 → 近/中景**空间滤波**的 lerp 系数（P4a 原样）；
    //   · `.y` = **只** roughness 因子（不乘距离门）→ 全距离**火点抑制**的强度（门
    //     `rtgi.denoise.wet_spec_firefly`）。这里**不**按 firefly 分支：pack 多写一格零成本，
    //     而"门开不开"只改读者；因此 `firefly=false` 时 `.y` 与 P4a 归档的**交付画面**无关
    //     （没人读它，而它也不参与 `.x` 的算法）。⚠ 它确实改变了 `rtgi_wet_weight` 这张图的
    //     内容——该图不在 debug 读回白名单里，没有任何锚钉它的字节。
    if (push.wetSpecFilter != 0u)
    {
        const float roughWeight = valid ? nrdWetRoughnessWeight(rough) : 0.0;
        // P4c：第三枚实参 = 平台高度；P4d：第四枚 = 衰减终点（两枚都热载）。
        // ⚠ `.y` **不乘**任何距离因子（火点抑制仍全距离）⟹ 这两枚都不会动火点那条路。
        const float nearWeight = valid
            ? nrdWetSpecWeight(rough, viewZ, push.wetFarWeight, push.wetFarEnd) : 0.0;
        g_outWetWeight[px] = float4(nearWeight, roughWeight, 0.0, 0.0);
    }
}
