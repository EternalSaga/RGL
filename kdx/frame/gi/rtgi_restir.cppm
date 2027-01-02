module;
// 本模块无 GMF 头：Vulkan 类型全部经 `import kdxvk;` 来（AGENTS §代码规范「kdxstd / kdxvk 优先」）。
export module rtgi_restir;

/**
 * rtgi_restir —— ReSTIR GI 第 1 段的两条 **compute pass 节点体**（门 `rtgi.realtime`，kdxframe）。
 *
 * ## 这一段只回答一个问题
 *
 * **标准 ReSTIR GI 的 reservoir 数学接进本链之后，输出的 L 与现有 `rtgi_trace` 的 L 是不是
 * 同一个量、同一个单位、同一个能量。** 第 1 段没有时间复用、没有空间复用、没有 final
 * visibility —— 就是「初始 reservoir 直接最终着色」。波纹不在本段判据里（没有时域复用，
 * 噪声只会更高，那是预期的）；本段判的是**能量无偏**。
 * 单位契约与闭式解 `L = L̂ · mean_i(lum L_i) / lum(L̂)` 的推导 → `shaders/restir_gi.slang` 文件头。
 *
 * ## 为什么这是一条缝（拆的判据 = 职责边界，不是文件余量）
 *
 * 三条独立的边界叠在这里，任何一条单独都足以立模块：
 *  ① **图 vs 节点体**：与 `rtgi_realtime` 同一条（图管位置/附件/布局/校验，模块管 shader object
 *    /push/dispatch）。先例逐字在那个字模块文件头。
 *  ② **生产段 vs 共享尾**：ReSTIR 生产段（init/temporal/resolve）与共享 à-trous/上采样尾
 *    没有一行节点体共享；2026-12-09 legacy 对照臂退役后，本模块是实时 GI 唯一生产段。
 *    混进 `rtgi_realtime.cppm` 会让那个接口 unit 再长一截，也让「生产段的 reservoir 契约」与
 *    「共享尾的 L/二阶矩契约」共用一份文件头 —— 两份契约互相解释不清。
 *  ③ **reservoir 的存储面**：本模块是 C++ 侧唯一知道「一个 reservoir = 三张 RGBA32F 图、
 *    哪张装哪三个字段」的地方（`RtgiStorageTarget` 的三枚槽号在这里领、在这里烘进描述符）。
 *    通道号的真相源在 `restir_gi.slang`，**槽号**的真相源在这里，两处各一枚、互不复述。
 *
 * ## 与烘焙/共享尾共享的东西（就两样，都点名）
 *
 *  · `RtgiBake::traceSlots()` 借来的 TLAS / 颜色表 / 两张天空表 / 实例几何表（**同一批**，
 *    不另建 = AGENTS 哲学第 1 条）；
 *  · `kRtgiTraceTMaxPlaceholder` 射线远界（它从 `rtgi_realtime:impl` 的匿名 namespace 提出来
 *    成为导出常量，理由逐字写在那条常量的声明处：两个模块各写一份 `1000.0f`，将来一侧改
 *    场景包围半径，A/B 读数差里就混进「远界也换了」这一项）。
 *
 * ## 资源：借来的槽号为主，**一枚**自有 buffer（spatial 的邻居偏移表）
 *
 * 与 `rtgi_realtime` 同一条纪律：三张 reservoir 图与 fixed/fixed2 的槽号来自 `RenderTargetCache`
 * （按名持有，跨 resize 复用同号），depth / gbuffer_normal 采样槽由装配层给（与链上其余 pass
 * 复用同一份深度采样槽）。
 * ⚠ 2026-11-10 起**不再**是"零自有 GPU 资源"：`RtgiRestirSpatial` 自持一枚 host-visible 的
 * **邻居偏移表** buffer（8192 项 `float2` = 64 KiB，构造期写一次、之后只读）。为什么它不能是
 * 借来的槽号：那张表是本段**自己的图案定义**（规格 §2.7 的低差异圆盘序列），链上没有任何模块
 * 生产它；而把它塞进某个"还有余量"的表（烘焙的 traceSlots / RT 缓存）就是给一个不属于它们的
 * 职责开侧门 —— 那两处的生命周期与"跨 resize 复用同号"的契约都由图附件驱动，一张与附件无关的
 * 常量表进去只会让两边的换代判据多一条它不该管的分支。
 *
 * 🔴 **生命周期红线（本类独有）**：buffer 必须是**成员**且先于 shader object 构造 —— 描述符里
 * 存的是 `VkDeviceAddress`（不是描述符对象），buffer 一析构那个地址就悬空，而**没有任何一层会
 * 报错**（VVL 只在 descriptor 写入时校验非零，不校验存活）。先例同 `gpu_cull` 的候选表：
 * `createBufferWithAddress` + 常驻映射 + `memcpy`。堆槽由 `Resources::allocSlot` 发放、终身不回收。
 *
 * ## 生命周期红线（AGENTS §生命周期红线）
 *
 * `RtgiRestirInit` 把烘焙的槽号**按值**烘进 shader object（`vkCreateShadersEXT` 之后不可改）
 * ⟹ 与 `RtgiRealtime` 同一条「本对象必须先于 `RtgiBake` 析构」。保证方式也逐字相同：节点体由
 * `ComputeRegistry` 持有，注册表是 `RenderBackEnd` 的成员，而 `backEnd` 声明在 `rtgiBake` 之后
 * ⟹ 逆序析构先毁后端。⚠ 本类**不持** `RtgiBake&`（构造期就把要用的六枚槽号拷进局部量），
 * 所以这条红线只是「别在烘焙之前构造」，不是「别在烘焙之后摸」—— 与 `RtgiSkyNee` 存
 * `skyNee` 副本是同一个方向。`RtgiRestirResolve` 连烘焙都不认识。
 *
 * ## 门关 = 构造首行早退
 *
 * `enabled = false`（出厂默认）时两个构造函数**一个 Vulkan 调用都不发**：不 ensure RT、不领槽、
 * 不建 shader object、不打日志。出厂四枚截图锚逐位不变由这条构造性保证（不是"建了但旁路"）。
 */

import kdxstd;
import kdxvk;
import vk_device;            // DeviceContext（raii device）
import vk_resources;         // Resources（descriptor heap 尺寸 + compute 访问日志，构造函数形参）
import render_target_cache;  // RenderTargetCache（三张 reservoir 与 fixed/fixed2 的 ensure 入口）
import render_graph;         // kRestir* / kRtgiFixed* 契约常量 + resolvedRtExtent
import scene_data;           // SceneDataService::headerSlot（scene.slang 的 binding 22）
import history_events;       // B2：HistoryGenerationEpoch（历史 RT 世代的精确快照）
import rtgi_bake;            // RtgiTraceSlots（TLAS / 颜色表 / 两张天空表 / 实例几何表）
import compute_registry;     // ComputePassBody（本模块两个类实现的接口）
import runtime_config;       // RtgiDenoiseLive（P1.5：命中距离米刻度的活值载体，与 rtgi_denoise 同一条路）
import restir_window;        // 债-215：RestirHistoryLive（运动自适应窗活值载体 + 纯选窗函数）
// 邻居偏移表（图案 + 自有 buffer + 堆槽）——本模块**唯一**自有 GPU 资源的定义处。
// `export import` 而不是 `import`：`RtgiRestirSpatial` 的成员类型与它的构造参数都来自这里，
// 消费者（impl 分区与 tests/）一句 import 拿全。先例 = gpu_cull.cppm 的
// `export import cull_tables_types_generated;`（它再导出 restir_gi_offsets_types_generated，
// 所以元素契约也一并可见）。
export import rtgi_restir_offsets;

namespace Knodax {

/**
 * `restir_init` 的节点体：每半分辨率像素 K 条余弦候选（K = `rtgi.restir_candidates`，默认 4）
 * → Make/Combine/Finalize →
 * 写三张 reservoir 图（`restir_reservoir0/1/2`）。
 *
 * 失效形态与 `RtgiRealtime` 不同轴：trace 错 = 方向/命中着色错（画面内容错），本类错 =
 * **reservoir 记账**错（pdf 用哪个、`radiance` 有没有折进 pdf、Finalize 用的是不是**被选中**
 * 那个候选的 targetPdf）。后者的现场是「全图按一个随机比例偏亮/偏暗」而画面照样动、
 * VVL 照样静默 —— 这正是本段要先钉住它、再谈复用的原因。
 */
export class RtgiRestirInit final : public ComputePassBody {
public:
	/**
	 * @param device       设备层（raii device）
	 * @param resources    资源层（descriptor heap 尺寸 + compute 访问日志）
	 * @param rtCache      RT 缓存（三张 reservoir 图的 ensure 与 storage 槽查询）
	 * @param sceneData    scene data 服务（binding 22 头区，`worldFromDepth` 吃它的 skyInvVP）
	 * @param slots        烘焙的 trace 槽（🔴 **按值**收：本类只拷六枚槽号，不持 `RtgiBake&`，
	 *                     见文件头那条生命周期红线的说明）
	 * @param depthSlot    主深度图的 **SAMPLED_IMAGE** 堆槽（与 trace/temporal/à-trous 同一份）
	 * @param normalSlot   `gbuffer_normal` 的 SAMPLED_IMAGE 堆槽（与 trace 同一份）
	 * @param albedoSlot   `gbuffer_albedo` 的 SAMPLED_IMAGE 堆槽（binding 13）。🔴 2026-11-11
	 *                     起本 pass **要**它：标准 target = `lum(BRDF·L·cos)`，BRDF 要材质。
	 *                     槽由装配层领（`gBufferSlotsAndLightEntry` 的契约表序 `[0]`），本类
	 *                     **不**自己 ensure（第二份规格 = `checkSpec` 项数对账报漂移）。
	 * @param metalroughSlot `gbuffer_metalrough` 的 SAMPLED_IMAGE 堆槽（binding 14，契约表序
	 *                     `[3]`：`.r = metallic`、`.g = roughness`）。与 albedoSlot 同一条纪律。
	 * @param gridSamplerSlot `rtgiGridSampler`（binding 45）在 **sampler heap** 的槽号
	 *                     （= 装配层的 `SamplerLibrary::ensureShared()`；体场 9 张 3D 纹理共用）。
	 *                     与 9 枚 `rtgiGrid0..8`（构造期 `Resources::ensureRtgiGridSlots()` 幂等取号）
	 *                     一起烘进 shader object：命中面环境在 `rtgiVolumeFieldReady()` 时读体场 F_k，
	 *                     未就绪（`rtgiParams.grid.x <= 0.5`）回落旧 `rtgiHitRadiance` 路径。
	 * @param renderExtent **渲染**网格（半分辨率由 `resolvedRtExtent` 现算，不传半尺寸）
	 * @param enabled      门位（= 图事实 `rtgiTraceDecorated` **且** 配置 `rtgi.realtime`）。
	 *                     false = 首行早退，零分配
	 * @param candidates   每像素每帧的初始候选数 K（配置 `rtgi.restir_candidates`，默认 4）。
	 *                     🔴 **合法域 1..8 的权威判点就在这里**（本构造函数）：配置层只解析、
	 *                     不校验，因为 RPC / imgui 若接进来就是绕过配置层的路径，只在配置层
	 *                     拦 = 给人"已经防住"的错觉（第二个真相源）。K=0 会让候选循环一次不进
	 *                     ⟹ 整幅写空 reservoir（画面 GI 全黑但**不报错**），那正是必须拒启动
	 *                     而不能靠下游守卫的形态。
	 * @throw std::runtime_error 门开时：K 越界、RT ensure 失败、reservoir 图无 storage 槽、
	 *                           `ensureRtgiGridSlots` 失败、`makeMappedCompute` 的三类构造期抛
	 *                           （SPV 缺失 / binding 名解析失败 / 未申报的 compute hazard）
	 */
	RtgiRestirInit(DeviceContext& device, Resources& resources, RenderTargetCache& rtCache,
		SceneDataService& sceneData, const RtgiTraceSlots& slots, uint32_t depthSlot,
		uint32_t normalSlot, uint32_t albedoSlot, uint32_t metalroughSlot,
		uint32_t positionSlot, uint32_t gridSamplerSlot, vk::Extent2D renderExtent, bool enabled,
		uint32_t candidates);

	/**
	 * 录一次 dispatch（同链上其余类：不重绑 descriptor heap、尺寸逐帧取执行器给的）。
	 * @param cmd     本帧命令缓冲（录制期）
	 * @param pass    编译 pass 计划（本实现不读它）
	 * @param groups  逐轴组数（口径 = `computeDispatchGroups`，节点体**不**再算一遍）
	 * @param sizeExtent 本帧**自己输出**的 extent（半分辨率；sizeFrom = reservoir0）
	 * @param renderExtent 本帧渲染网格（全分辨率；push 里 fullW/fullH 与半→全纹素换算的基准）
	 */
	void record(vk::raii::CommandBuffer& cmd, const RgPassPlan& pass,
		const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
		vk::Extent2D renderExtent) override;

private:
	/** 半分辨率输出尺寸（= dispatch 覆盖的像素数，进 push 的越界守卫）。 */
	vk::Extent2D halfExtent{};
	/** 渲染网格（push 里 fullW/fullH：shader 侧算 uv 与半→全纹素换算）。 */
	vk::Extent2D fullExtent{};
	/**
	 * 样本序号（进 push 的 frameIndex）。
	 *
	 * 🔴 **本模块自持计数，不读 `Renderer` 的帧号**：逐字同 `RtgiRealtime::frameIndex` 那条
	 * （`record` 每帧恰调一次；用外部帧号会引入一条对 Renderer 的依赖边，而代价只是"重启后
	 * 序列从 0 重来"——那正是逐位确定性想要的）。本段的确定性判据（同命令两三个进程帧 128
	 * 逐位相同）**直接吃这一枚**：它是 reservoir 里那个"选中哪个候选"的唯一时间输入。
	 */
	uint32_t frameIndex = 0;
	/** 实例数（= 颜色表长度 = 实例几何表长度，进 push 给 `rtgiHitNormal` 的越界护栏）。 */
	uint32_t instanceCount = 0;
	/**
	 * 每像素每帧的初始候选数 K（构造期校验过合法域，逐帧原样进 push）。
	 * 存成员而不是逐帧问配置：配置可被热重载改，而**图与 dispatch 尺寸不随 K 变**（K 只改
	 * 每像素的射线数），热改 K 不会让图失配，但会让"同一张图的两个读数来自不同 K" ——
	 * 那是本参数存在的目的（可复现的对照）的反面。要支持热改，得先解决读数归因。
	 */
	uint32_t candidates = 0;
	/** restir_init.comp 的 compute shader object（raii 无默认构造 ⟹ optional；门关 = 空）。 */
	std::optional<vk::raii::ShaderEXT> shader;
};

/**
 * `restir_resolve` 的节点体（final shading）：读 init 本帧刚写的三张 reservoir，把
 * `radiance · weightSum` 写进**既有的** `rtgi_fixed` / `rtgi_fixed2`。
 *
 * ## 为什么单独一个类（而不是并进 init）
 *
 * 两条 pass 的失效形态不同轴：init 错 = reservoir 建错（pdf/权重/选择），本类错 =
 * **展开**错（该乘 weightSum 没乘、二阶矩写成 L 而不是 L²、天空分支没写零）。更要紧的是
 * 本类是 ReSTIR 侧与既有去噪链的**唯一接缝**：它写错一个通道，症状出现在 à-trous 的
 * 边缘停止上（`var = max(0, m2 − m1²)`），而 init 的症状出现在能量上 —— 混在一个对象里，
 * 「糊了」与「偏了」两类读数就再也没法分开归因。
 *
 * ## 纯逐帧 ⟹ 无帧号、无 generation、无历史判据
 *
 * 输入全是本帧 init 刚写的图（与 `RtgiAtrous` 同一条）。第 1 段**没有跨帧历史**是它的定义
 * （"初始 reservoir 直接最终着色"），不是遗漏 —— 帧末那两条 `rtgi_commit*` blit 因此也不在图里。
 * 不引用烘焙（无 TLAS、无表），无「先于烘焙析构」红线。门关 = 构造首行早退。
 */
export class RtgiRestirResolve final : public ComputePassBody {
public:
	/**
	 * @param device       设备层（raii device）
	 * @param resources    资源层（descriptor heap 尺寸 + compute 访问日志）
	 * @param rtCache      RT 缓存（三张 reservoir 的**采样**槽 + fixed/fixed2 的 storage 槽）
	 * @param depthSlot    主深度图的 **SAMPLED_IMAGE** 堆槽（与链上其余 pass 同一份）
	 * @param renderExtent **渲染**网格（半分辨率由 `resolvedRtExtent` 现算）
	 * @param enabled      门位（同 `RtgiRestirInit`）。false = 首行早退，零分配
	 * @throw std::runtime_error 门开时：RT ensure 失败、fixed/fixed2 无 storage 槽、
	 *                           `makeMappedCompute` 的三类构造期抛
	 */
	/**
	 * @param spatial 图事实 `rtgi.restir_spatial`。它只决定**一件事**：四张 reservoir 输入
	 *        取 `restirResolveImageNames(spatial)` 的哪一批（门开 = spatial 四张，门关 =
	 *        temporal 四张）。
	 *        🔴 图侧的输入边（`insertRestirPasses` 里 resolve 的 `.inputs`）吃**同一个函数**，
	 *        两处不同源就是本仓实测过的那条静默错：图边指 spatial 而描述符指 temporal ⟹
	 *        spatial 每帧白跑、VVL 零错、交付面与"根本没有 spatial"逐位相同。
	 *        它必须与图里**实际插了哪条 pass** 同源（同一个配置 bool，装配层一处取）。
	 */
	/**
	 * @param sceneData scene data 服务（binding 22 头区）。🔴 第 5 刀起本 pass **要**它：
	 *                  天空亮格的 NEE 项要重建世界点才能发那根阴影射线（`worldFromDepth`）。
	 *                  在此之前本 pass 连 `import scene` 都没有，SPV 里没有 sceneHeader。
	 * @param slots     烘焙的 trace 槽（**按值**收，只拷 TLAS 一枚槽号）：NEE 的阴影射线追的是
	 *                  烘焙持有的那枚 TLAS，与 trace / init / temporal / skynee 同一枚，不另建。
	 *                  它同时是 A 格判据的来源（`slots.skyNee`，见 @param spatial 上面那段契约）。
	 * @param normalSlot `gbuffer_normal` 的 SAMPLED_IMAGE 堆槽（NEE 项要 cosθ）。
	 * @param albedoSlot `gbuffer_albedo` 的 SAMPLED_IMAGE 堆槽（binding 9）。🔴 2026-11-11 起
	 *        本 pass **要**它：final 从「入射 L」换成「出射 radiance」= `BRDF·radiance·vis`，
	 *        而 BRDF 要材质。留给消费者乘 = 每个消费者各自决定乘什么（三份实现）。
	 * @param metalroughSlot `gbuffer_metalrough` 的 SAMPLED_IMAGE 堆槽（binding 10，
	 *        `.r = metallic`、`.g = roughness`）。GGX 的两条入参。
	 * @param spatial   门 `rtgi.restir_spatial`：四张 reservoir 输入取
	 *                  `restirResolveImageNames(spatial)` 的哪一批。与图侧输入边同一个函数。
	 * @param skyNee    天空亮格划分的**启动期判定结果**（`RtgiTraceSlots::skyNee` 的副本）。
	 *        ⚠ 它的启起点 = 动态 GI 门（本臂传的是 `slots.skyNee`，与 `RtgiRestirInit` 换绑
	 *        B-only 表读的是同一个 struct）—— 它**不是**某枚独立开关，而是"这次划分算不算、
	 *        算出来是哪一格"。判据说"无集中亮源"时 enabled=false。
	 *        🔴 它必须与 `RtgiRestirInit` 换绑 B-only 表用的是**同一个 struct**：本类加 A 格的
	 *        光，init 少算 A 格，两边不同源就是双计（都补）或漏计（都不补），症状是整体偏亮/
	 *        偏暗一个与内容成比例的常数，而画面照动、VVL 照静默。判据不在本模块算，也不在这里
	 *        读配置（第二个判定点 = 两处可以各自判得不一样）。
	 *        `enabled=false`（门关 / 无集中亮源）⟹ push 的 sunEnabled=0 ⟹ shader 整段不进
	 *        ⟹ 本 pass 的算术与本刀之前**逐位相同**。
	 * @param denoiseTail 门合取 `rtgi.denoise_shape`（= 去噪尾在不在）。P1 起它多决定一件事：
	 *        要不要写 `rtgi_hitdist`。**本类不判门、只换算**——名字一律经
	 *        `render_graph_model.cppm::rtgiHitDistName(denoiseTail)`（空串 = 尾不在），与图侧 resolve 那条
	 *        **第三条输出边**同源（各判一次 = 图边指 A 而描述符指 B）。它决定两件事，必须一起决定：
	 *        领不领那张图的 storage 槽、以及 push 位 `outHitDist`。空名时描述符**别名**到
	 *        `g_out`（`rtgi_fixed` 的 storage 槽）——SPV 无条件声明 binding 15，mapping 必须覆盖它，
	 *        手法逐字同 `RtgiAtrous` 的 `g_len` 门关档；此时 `outHitDist=0` 保证一次都不写
	 *        （三处写点全在 `if (push.outHitDist != 0u)` 内）。
	 * @param denoiseLive `rtgi.denoise` 五枚调参的**活值**载体（P1.5 起本类要用第五枚
	 *        `hitdistMeterScale`：归一化 hitDist 的那一格必须与 `rtgi_denoise_pack` 用**同一个数**——
	 *        两条路各拷一份档 = 对「多远算远」给出两个答案，P2 对撞当场失去可比性）。
	 *        🔴 nullptr = 装配接线错，判点在门关早退**之前**
	 *        （理由逐字同 `RtgiDenoisePack` / `RtgiDenoiseTemporal` 那两条，后者还记着一次实测 SIGSEGV）。
	 * @param splitTail 门合取 `restir && denoise_shape && denoise_split_tail`
	 *        （P2a：自研尾的分通道档，由 `assembleRtgiTrace` 折好后传进来）。它决定两件事，必须一起决定：
	 *        领不领 `rtgi_fixed_variance` 的 storage 槽（diffuse 路的方差）、以及 push 位 `splitTail`。
	 *        🔴 **本类不判门、只换算**——两个名字一律经
	 *        `render_graph_model.cppm::rtgiFixedVarianceName(splitTail)`（空串 = 本档不在），与图侧 resolve
	 *        那条输出边同源（各判一次 = 图边指 A 而描述符指 B）。空名时那枚描述符**别名**到
	 *        `g_out2`（`rtgi_fixed2` 的 storage 槽）—— SPV 无条件声明 binding 16，mapping 必须覆盖它，
	 *        手法逐字同上面 `denoiseTail` 那枚的
	 *        binding 15；此时 push 位 0 保证一次都不写（`g_out3` 的写点全在
	 *        `if (push.splitTail != 0u) { … }` 花括号内）。
	 *        ⚠ 别名目标是 `rtgi_fixed2`，而门关档那张图里装的是**二阶矩**：门判错的现场是把
	 *        同一份矩盖两遍（无害）到 specular 顶掉它之后（第 2 步）变成"矩覆盖 specular"。
	 *        所以第 2 步的写点判据必须一格不改地留在这个 if 里。
	 */
	RtgiRestirResolve(DeviceContext& device, Resources& resources, RenderTargetCache& rtCache,
		SceneDataService& sceneData, const RtgiTraceSlots& slots, uint32_t depthSlot,
		uint32_t normalSlot, uint32_t albedoSlot, uint32_t metalroughSlot,
		uint32_t positionSlot, vk::Extent2D renderExtent, bool enabled, bool spatial,
		RtgiSkyNeeSelection skyNee, bool splitSpecular, bool denoiseTail, bool splitTail,
		std::shared_ptr<RtgiDenoiseLive> denoiseLive);

	/**
	 * 录一次 dispatch（同链上其余类：不重绑 descriptor heap、尺寸逐帧取执行器给的）。
	 * @param cmd     本帧命令缓冲（录制期）
	 * @param pass    编译 pass 计划（本实现不读它）
	 * @param groups  逐轴组数（口径 = `computeDispatchGroups`）
	 * @param sizeExtent 本帧**自己输出**的 extent（半分辨率；sizeFrom = `rtgi_fixed`）
	 * @param renderExtent 本帧渲染网格（全分辨率）
	 */
	void record(vk::raii::CommandBuffer& cmd, const RgPassPlan& pass,
		const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
		vk::Extent2D renderExtent) override;

private:
	/** 半分辨率输出尺寸（= dispatch 覆盖的像素数，进 push 的越界守卫）。 */
	vk::Extent2D halfExtent{};
	/** 渲染网格（push 里 fullW/fullH：半→全纹素换算，与 init 同口径）。 */
	vk::Extent2D fullExtent{};
	/**
	 * 实例数（= 颜色表长度 = 实例几何表长度，进 push 给 `rtgiHitUv` / MASK 表的越界护栏）。
	 * 随槽号一起从烘焙取（`RtgiTraceSlots::instanceCount`），不在这里数 TLAS 实例数
	 * （那是第二个真相源），与 `RtgiRestirInit::instanceCount` 同一个来源。
	 */
	uint32_t instanceCount = 0;
	/**
	 * A 格的 push 载荷（第 5 刀：天空亮格 NEE）。构造期由 `skyNeeSunPayload(skyNee)` 填一次，
	 * 逐帧原样进 push —— 它是启动期常量，**连帧号都不吃**，所以这一项的逐帧方差恒为 0
	 * （这正是它存在的理由：把太阳格从"逐帧来去的随机候选"变成确定项）。
	 */
	RtgiSkyNeeSunPayload sun{};
	/** restir_resolve.comp 的 compute shader object（raii 无默认构造 ⟹ optional；门关 = 空）。 */
	std::optional<vk::raii::ShaderEXT> shader;
	/** true = `g_out2` 写原始 specular（厂商去噪尾）；false = 写二阶矩（自研 à-trous 尾）。 */
	bool splitSpecular = false;
	/**
	 * true = push 的 `outHitDist` 置 1，⟹ `g_outHitDist` 写 `rtgi_hitdist`（原始米制命中距离）。
	 * 与 `hitDistSlot` 同生同死（构造期一个决定），见下面那枚槽的注释。
	 */
	bool outHitDist = false;
	/**
	 * `g_outHitDist`（binding 15）实际指向的 storage 槽。
	 * 🔴 尾在 = `rtgi_hitdist` 的槽；尾不在 = **别名**到 `g_out`（`rtgi_fixed`）的槽，靠
	 *    `outHitDist = false` 保证永不写入。别名的唯一理由 = SPV 无条件声明那条 binding，
	 *    `makeMappedCompute` 要求 mapping 覆盖它（同 `RtgiAtrous` 的 `g_len`）。
	 */
	uint32_t hitDistSlot = 0u;
	/**
	 * true = push 的 `splitTail` 置 1，⟹ `g_out3` 写 `rtgi_fixed_variance`（搬出 `g_out2` 的矩）。
	 * 与 `momentsSlot` 同生同死（构造期一个决定），见下面那枚槽的注释。
	 */
	bool splitTail = false;
	/**
	 * `g_out3`（binding 16）实际指向的 storage 槽 = **diffuse 路**的方差落点。
	 * 🔴 分通道档在 = `rtgi_fixed_variance` 的槽；不在 = **别名**到 `g_out2`（`rtgi_fixed2`）的
	 *    槽，靠 `splitTail = false` 保证永不写入。逐字同上面 `hitDistSlot` 那条（同一条静默错、
	 *    同一个别名手法的第二个实例）。
	 */
	uint32_t momentsSlot = 0u;
	/**
	 * `rtgi.denoise` 的活值载体（P1.5：`hitdistMeterScale` 每帧现取）。构造期非空已判，
	 * 所以 `record()` 里直接 `denoise->value.*` 不用再判。
	 */
	std::shared_ptr<RtgiDenoiseLive> denoise;
};

/**
 * `restir_temporal` 的节点体（第 2 段）：本帧 init 的四张图 + 上一帧的四张历史 → 表面匹配
 * → Jacobian → target PDF 重加权 → 可见性 → Combine → basic bias correction → 写四张 temporal 图。
 *
 * ## 为什么单独一个类（而不是并进 init 或 resolve）
 *
 * 三条 pass 的失效形态互不重叠，而这一条的失效形态最特殊：init 错 = 能量偏（全图按比例），
 * resolve 错 = 展开错（à-trous 停不停），**本类错 = 历史错**。后者的现场不是"错"而是
 * "对的场景对、动的场景鬼影"或"看着收敛慢"——静止机位下几乎所有错法都看不出来（这是
 * 时域算法的结构性陷阱，`restir_temporal.comp.slang` 文件头那条 y 翻转教训就是它的实例：
 * 写反了静止机位照样"收敛"）。把它并进任何一条都会让"门开 + 静止机位"那组读数失去归因能力。
 *
 * ## 本模块**唯一**持有跨帧状态的类
 *
 * 四张 hist 是 `history = true` 而 `storageImage = false`（写者是帧末四条 `restir_commit*`
 * blit），所以本类只领它们的 **采样** 槽，规格走 `ensureRtgiHistoryTarget`（与对照臂的
 * `rtgi_hist` 同一个函数、同一份规格）。
 * 🔴 换代判据（resize / 图重建）逐字照 `RtgiRealtime` 的 temporal：四枚 generation
 * **任一代变都算换代**，本帧 `historyValid = 0`。四张图必须同新旧 —— 混帧的后果不是"某一通道
 * 旧一帧"这种可解释的错，而是 reservoir 的 position 与它的 q̂ 来自不同帧（重加权直接错）。
 *
 * ## 与 init 一样引用烘焙（可见性射线要 TLAS）
 *
 * ⟹ 同一条「本对象必须先于 `RtgiBake` 析构」红线，保证方式也逐字相同（只拷槽号、不持引用，
 * 节点体由 `ComputeRegistry` 持有，而注册表析构早于烘焙）。门关 = 构造首行早退。
 */
export class RtgiRestirTemporal final : public ComputePassBody {
public:
	/**
	 * @param device       设备层（raii device）
	 * @param resources    资源层（descriptor heap 尺寸 + compute 访问日志）
	 * @param rtCache      RT 缓存（init 四张与 temporal 四张的 storage/sampled 槽 + 四张 hist 的采样槽）
	 * @param sceneData    scene data 服务（binding 22 头区 + **binding 30 TAA 区**：重投影要吃
	 *                     上一帧的 proj·view，与 `restir_temporal` 同一份）
	 * @param depthSlot    主深度图的 **SAMPLED_IMAGE** 堆槽（与 init/trace 同一份）
	 * @param normalSlot   `gbuffer_normal` 的 SAMPLED_IMAGE 堆槽（与 init 同一份）
	 * @param albedoSlot   `gbuffer_albedo` 的 SAMPLED_IMAGE 堆槽（binding 17）。🔴 2026-11-11
	 *                     起本 pass **要**它：target = `lum(BRDF·L·cos)`，而 target 是本 pass 的
	 *                     选择权重与 bias correction 的归一化常数。材质永远取**当前像素**那份
	 *                     （规格 §3.2：`target(h, 当前面)`，接收面参数 = 当前表面）。
	 * @param metalroughSlot `gbuffer_metalrough` 的 SAMPLED_IMAGE 堆槽（binding 18）。
	 * @param renderExtent **渲染**网格（半分辨率由 `resolvedRtExtent` 现算，不传半尺寸）
	 * @param enabled      门位（= 图事实 `rtgiTraceDecorated` **且** 配置 `rtgi.realtime`）。
	 *                     false = 首行早退，零分配
	 * @throw std::runtime_error 门开时：RT ensure 失败、任一图无对应堆槽、`makeMappedCompute`
	 *                           的三类构造期抛（SPV 缺失 / binding 名解析失败 / 未申报 hazard）
	 */
	/**
	 * @param historyWindow 时域窗长 = M 上限（配置 `rtgi.restir_history`，合法域 **0..20**）。
	 *        🔴 **合法域的权威判点在本构造函数**（越界 = 抛 = 拒启动并点名，不钳制：钳制 =
	 *        静默换档）。配置层不校验，理由逐字同 `RtgiRestirInit` 的 `candidates` 那条
	 *        （配置层拦不住 RPC/直调那条路，只校验一层 = 给人"已经防住"的错觉）。
	 *        `0` = 历史权重归零（temporal 退化成透传，即 k4n 臂）；`20` = Stage 2.5 那条标准
	 *        temporal。它经 push 进 shader —— `restir_temporal.comp.slang` 里那个
	 *        `kMaxHistoryLength` 常量**已删除**，本处是**唯一写入点**（两份真相 = 任务书红线）。
	 *        🔴 债-215 起它是**静止档上限**（默认 8）；`record` 每帧读 `restirWindowLive`
	 *        的位移选静止/运动两档，运动档 = min(本值, 2)。门关锚仍逐位不变：静止机位
	 *        位移恒 0 ⟹ 选回本值 ⟹ push 与改前相同。
	 * @param restirWindowLive 帧循环写入的位移载体（唯一真相源，节点体只读）。nullptr
	 *        只会出现在诊断直调里；此时退化为整帧静止档 = 改前行为。
	 */
	RtgiRestirTemporal(DeviceContext& device, Resources& resources, RenderTargetCache& rtCache,
		SceneDataService& sceneData, uint32_t depthSlot,
		uint32_t normalSlot, uint32_t albedoSlot, uint32_t metalroughSlot,
		uint32_t positionSlot, vk::Extent2D renderExtent, bool enabled, uint32_t historyWindow,
		std::shared_ptr<RestirHistoryLive> restirWindowLive);

	/**
	 * 录一次 dispatch（同链上其余类：不重绑 descriptor heap、尺寸逐帧取执行器给的）。
	 * @param cmd     本帧命令缓冲（录制期）
	 * @param pass    编译 pass 计划（本实现不读它）
	 * @param groups  逐轴组数（口径 = `computeDispatchGroups`）
	 * @param sizeExtent 本帧**自己输出**的 extent（半分辨率；sizeFrom = `restir_temporal0`）
	 * @param renderExtent 本帧渲染网格（全分辨率；push 里 fullW/fullH 与半→全纹素换算的基准）
	 */
	void record(vk::raii::CommandBuffer& cmd, const RgPassPlan& pass,
		const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
		vk::Extent2D renderExtent) override;

private:
	/**
	 * RT 缓存（`record` 每帧读四张 hist 的 generation 判历史是否换代）。
	 * 🔴 引用成员在**成员初始化列表**里绑，早退之前就已绑好——那只是绑一个引用，
	 * 不发任何 Vulkan 调用，「门关 = 零设备调用」这条判据不受影响（逐字同 `RtgiTemporal`）。
	 */
	RenderTargetCache& rtCache;
	/**
	 * scene data 服务（`record` 每帧读 CPU 侧的 `historyEvents()`：首帧 / resize / 相机跳切
	 * 与 TAA、去噪尾、FSR 同一份来源，B2 / V24）。
	 * 引用成员在成员初始化列表里绑，早退之前就已绑好——只是绑引用，不发 Vulkan 调用。
	 */
	SceneDataService& sceneData;
	/** 半分辨率输出尺寸（= dispatch 覆盖的像素数，进 push 的越界守卫）。 */
	vk::Extent2D halfExtent{};
	/** 渲染网格（push 里 fullW/fullH）。 */
	vk::Extent2D fullExtent{};
	/**
	 * 样本序号（进 push 的 frameIndex，只喂邻域起点与选中随机数的哈希）。
	 * 🔴 **必须与 `RtgiRestirInit::frameIndex` 同源同值**：两者各自 `++` 就从同一计数出发，
	 * 只要构造顺序不变就一致（两者都由 `registerRestirProduction` 在同一处 new 出来）。
	 * 真分叉了症状是"邻域起点与候选方向相关"，与撞流同一条，见 shader 里那条 salt 注释。
	 */
	uint32_t frameIndex = 0;
	/**
	 * 七张 hist 上一次的 generation = 四张 reservoir 历史 + **三张 primary 接收面历史**
	 * （下标顺序 = `kRestirAllHistNames`）。换代判据的读数本体，逐字照 `RtgiRealtime` 的
	 * histGeneration（那条"为什么不用累计判据"的原文在那边，不重述）。
	 *
	 * 🔴 第 2.5 段起**必须**把接收面那三张也算进来：表面匹配与 Jacobian 的旧接收面读的是它们，
	 * 若它们换代而 reservoir 历史没换，本帧会拿"新接收面 + 旧 reservoir"做重加权 ——
	 * 那正是"样本与它的旧接收面来自不同帧"的形态（target/Jacobian 用错面），不崩不 NaN，只是偏。
	 * B2 起比较与基准推进收口到 `history_events.cppm::historyGenerationAdvanced`（精确逐元素，
	 * 不是哈希），本成员只是那份快照。
	 */
	HistoryGenerationEpoch<8> histEpoch{};
	/**
	 * 时域窗长的**静止档上限**（= 配置 `rtgi.restir_history`，构造期校验 0..20）。
	 * 🔴 它不再是逐帧 push 的值：shader 里没有 `kMaxHistoryLength` 常量，push 的值每帧由
	 * `selectRestirHistoryWindow(live->reprojectionPx, live->tuning)` 现算（静止档 = 本值，
	 * 运动档 = min(本值, 2)）。判据与阈值住在 `restir_window`，本类只有这一枚上限。
	 */
	uint32_t historyWindow = 0;
	/** 帧循环写入的重投影位移载体（本类只读，不读 ECS、不算位移）。 */
	std::shared_ptr<RestirHistoryLive> restirWindowLive;
	/** restir_temporal.comp 的 compute shader object（raii 无默认构造 ⟹ optional；门关 = 空）。 */
	std::optional<vk::raii::ShaderEXT> shader;
};

/**
 * `restir_spatial` 的节点体（第 3 段：同帧空间重采样）。
 *
 * ## 为什么单独一个类（而不是并进 temporal）
 *
 * 三条 pass 的失效形态互不重叠，而本类与 temporal 的差别恰好是**最不该混的那一维**：
 * temporal 的失效形态是"历史错"（静止机位下几乎看不出来），本类的失效形态是
 * **"邻居错"**——静止机位与运动下**都看得出来**（邻居半径、表面匹配、跨面 bleeding），
 * 但它的现场是"糊了一点 / 边缘吃了隔壁面的能量"，与"历史没重建好"是两种不同的病。
 * 混在一个类里，两组读数（跨帧的 M/age 与同帧的邻居接受率）就共用一份文件头互相解释。
 *
 * ## 本类**没有跨帧状态**（与上面那条的构造性差别，不是省代码）
 *
 * 没有 hist 附件、没有 generation、没有 `historyValid`、没有 commit blit。
 * ⟹ 它不引用 `rtCache` 做逐帧换代判据（init / resolve 也一样），
 *   也就**不新增**「必须先于 `RtgiBake` 析构」那条生命周期红线的持有者
 *   （它拿的是 TLAS 的**槽号值**，与 init/temporal 同一条做法）。
 *   这条"没有状态"就是"spatial 结构上不可能产生运动瞬态"这一论证的实现侧根据。
 *
 * ## 与 temporal 一样要 TLAS
 *
 * 保守可见性射线（当前 P → 邻居样本的 samplePos）。线段本体与 temporal 共用
 * `restir_gi.slang::restirGiSampleRay`，所以远界 `tMax` 也必须与 init 同一个值。
 *
 * ## 本模块**唯一**持自有 GPU 资源的类
 *
 * 一枚 host-visible 的邻居偏移表（`RestirNeighborOffsetTable` = buffer + 堆槽号，64 KiB，
 * 构造期写一次）。它**不是**图附件、不进图、不参与 barrier —— 描述符走 descriptor heap，
 * shader object 构造前就写好。为什么它不归烘焙、不归 RT 缓存、为什么必须是成员而不是
 * 构造期局部量（局部量 = 析构后 BDA 悬空、VVL 不响）→ 本文件头「资源」那一段。
 */
export class RtgiRestirSpatial final : public ComputePassBody {
public:
	/**
	 * @param device       设备层（raii device）
	 * @param resources    资源层（descriptor heap 尺寸 + compute 访问日志）
	 * @param rtCache      RT 缓存（temporal 四张的 sampled 槽 + spatial 四张的 storage 槽）
	 * @param sceneData    scene data 服务（**只有 binding 22 头区**：重建当前/邻居 primary 的
	 *                     `worldFromDepth` 要 skyInvVP。🔴 不吃 TAA 区 30 —— 本段不重投影，
	 *                     SPV 里因此没有 sceneTaa，映射表多一条就是 VVL 报布局不符）
	 * @param slots        烘焙的 trace 槽（🔴 **按值**收，只拷 TLAS 一枚槽号）
	 * @param depthSlot    主深度图的 SAMPLED_IMAGE 堆槽（与 init/temporal 同一份）
	 * @param normalSlot   `gbuffer_normal` 的 SAMPLED_IMAGE 堆槽（同上）
	 * @param albedoSlot   `gbuffer_albedo` 的 SAMPLED_IMAGE 堆槽（材质相似判据 + 标准 target
	 *                     的漫反射项，binding 11）
	 * @param metalroughSlot `gbuffer_metalrough` 的 SAMPLED_IMAGE 堆槽（binding 12，
	 *                     `.r = metallic`、`.g = roughness`）。🔴 2026-11-11 这一刀加的：
	 *                     标准 target 的 GGX 项要它。它同时喂**两个**用途（材质相似判据只吃
	 *                     albedo，target 吃整条材质），别混 —— 判据问"能不能复用邻居"，
	 *                     target 问"这个样本对我多重要"。
	 * @param renderExtent **渲染**网格（半分辨率由 `resolvedRtExtent` 现算）
	 * @param enabled      门位（= 图事实 `rtgiTraceDecorated` **且** 配置 `rtgi.realtime`）。
	 *                     false = 首行早退，零分配（**含**邻居偏移表：门关连那 64 KiB 都不建）
	 * @param samples      邻居样本数（配置 `rtgi.restir_spatial_samples`，规格默认 **2**，§5.2）。
	 *                     🔴 合法域 **1..8** 的权威判点就在这里（与上面 `RtgiRestirInit` 的
	 *                     `candidates`、`RtgiRestirTemporal` 的 `historyWindow` 同一条纪律：
	 *                     配置层只解析、不校验，因为 RPC / 直调绕过它，只校验一层 = 假防线）。
	 *                     上界 8 = shader 里那个 `cached` 位掩码只有 8 位（`1u << i`）——
	 *                     超过它第二轮会**静默漏加** `piSum`（归一化偏小、整体偏亮）。
	 *                     下界 1：0 = 一条邻居都不看，本段退化成透传，而图里那条 pass 照跑、
	 *                     日志照报"spatial 开"——那是"配了能力而什么都没发生"的形态，拒启动。
	 * @param radius       邻居半径，**半分辨率像素**（配置 `rtgi.restir_spatial_radius`，
	 *                     规格默认 **32.0**，§5.2）。合法域 > 0 且**有限**，越界同样抛（半径 0 =
	 *                     每个邻居都落回本像素自己 ⟹ 同一条 reservoir 被 `Combine` `samples`
	 *                     次 ⟹ `M` 与 `weightSum` 一起双计，**有偏且不报错**）。
	 *                     ⚠ 半径与表配合后的**实际**最大偏移 = `floor(0.999898 × radius)`
	 *                       （表是归一化单位圆盘，见 `kRestirNeighborOffsetMaxRadiusBound`），
	 *                       所以 32 实际是 31 像素，不是 32。而 `radius < 1.0` 会让**全部**
	 *                       8192 项偏移截成 0（退化形态同半径 0）—— 本判据**不**拒它（抬下界
	 *                       要凭空选一个数，而规格只规定默认 32），只拒 0 与非有限值。
	 *                     🔴 旧的整数 3×3 档**不能**用 `samples=8 / radius=1` 配回来，
	 *                       理由与实测读数 → `RuntimeConfig::rtgiRestirSpatialSamples` 声明处。
	 * @throw std::runtime_error 门开时：samples / radius 越界、RT ensure 失败、任一图无对应堆槽、
	 *                           邻居偏移表 buffer 或堆槽分配失败、`makeMappedCompute`
	 *                           的三类构造期抛
	 */
	RtgiRestirSpatial(DeviceContext& device, Resources& resources, RenderTargetCache& rtCache,
		SceneDataService& sceneData, const RtgiTraceSlots& slots, uint32_t depthSlot,
		uint32_t normalSlot, uint32_t albedoSlot, uint32_t metalroughSlot,
		uint32_t positionSlot, vk::Extent2D renderExtent, bool enabled, uint32_t samples,
		float radius);

	/**
	 * 录一次 dispatch。
	 * @param sizeExtent 本帧**自己输出**的 extent（半分辨率；sizeFrom = `restir_spatial0`）
	 * @param renderExtent 本帧渲染网格（push 里 fullW/fullH 与半→全纹素换算的基准）
	 */
	void record(vk::raii::CommandBuffer& cmd, const RgPassPlan& pass,
		const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
		vk::Extent2D renderExtent) override;

private:
	/** 半分辨率输出尺寸（= dispatch 覆盖的像素数，进 push 的越界守卫）。 */
	vk::Extent2D halfExtent{};
	/** 渲染网格（push 里 fullW/fullH）。 */
	vk::Extent2D fullExtent{};
	/**
	 * 样本序号（进 push 的 frameIndex，只喂邻域起点与选中随机数的哈希）。
	 * 🔴 与 `RtgiRestirInit` / `RtgiRestirTemporal` 的 frameIndex **同源同值**（三者都由
	 * `registerRestirProduction` 在同一处 new 出来、每帧各 record 一次）。分叉了的症状是
	 * "邻居起点与候选方向相关"（= 与撞同一条哈希流同一条失效），见 shader 里 salt 那条。
	 */
	uint32_t frameIndex = 0;
	/**
	 * 邻居样本数 / 半径（构造期校验过合法域，逐帧原样进 push 的末两格）。
	 * 🔴 与 `RtgiRestirTemporal::historyWindow` 同一条纪律：**值只住配置**，shader 里没有对应的
	 * 常量（旧版那两个 `kSpatialSampleCount` / `kSpatialRadius` 已删 —— 留着就是两份真相，
	 * 而"配置写 2、shader 里还是 8"没有任何地方会出声）。存成员而不是逐帧问配置：配置可热重载，
	 * 而"同一张图的两个读数来自不同半径"正是本参数存在的目的（可复现的对照）的反面。
	 */
	uint32_t samples = 0;
	float radius = 0.0f;
	/**
	 * 邻居偏移表（8192 项 = 64 KiB，host-visible + BDA + 堆槽号，构造期写一次）。
	 * 🔴 **必须声明在 `shader` 之前**：析构按声明逆序 ⟹ 先毁 shader object、再毁 buffer。
	 * 反过来（buffer 先析构）就是让描述符里那个 `VkDeviceAddress` 指向已归还 VMA 的内存，
	 * 而**没有任何一层会报错**（VVL 不校验地址存活）。理由全文 → 本文件头「资源」那一段。
	 * buffer 与槽号装在同一个 `RestirNeighborOffsetTable` 里（同生同死是类型不变量）
	 * → `rtgi_restir_offsets.cppm`。门关 = 默认构造的空持有者（零分配）。
	 */
	RestirNeighborOffsetTable neighborOffsets;
	/** restir_spatial.comp 的 compute shader object（门关 = 空）。 */
	std::optional<vk::raii::ShaderEXT> shader;
};

}  // namespace Knodax
