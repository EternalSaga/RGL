module;
#include <entt/entt.hpp>  // entt::registry（assembleDdgiPasses 的探针重定位入参）
#include <glm/glm.hpp>      // dvec3 的 operator==（视口原点比较，装配层裸用）
#include <fmt/format.h>

// 入口模块 main 的分区实现单元（module main:gi;）——**GI 链的节点体登记与装配**这一族：
// 把「图里有哪些 GI pass」翻译成「ComputeRegistry 里有哪些节点体」，并守住这层翻译的
// 三条硬失败判据与两条槽号来源。
//
// 【为什么从 main:scene 拆出来】main:scene 在 465/500 代码行，而 ReSTIR 第 3 段要往
// `registerRestirProduction` 再加一条节点体登记（`restir_spatial`）。上限不是要绕的，
// 是要找缝的（先例 = main:assets 那次拆，判据写在它的文件头）。缝在这里，而且是一条
// **本来就存在**的缝：
//
//   · 本单元 = **GI 生产段与探针链**：两条臂（对照臂 rtgi_trace/skynee/temporal/history_fix、
//     实验臂 restir_init/temporal/spatial/resolve）的节点体登记，加上 DDGI 那条独立探针链
//     （含启动期一次性 relocation 的发射账）。它们回答的是"**GI 这一束 pass 的节点体怎么装、
//     装错要怎么响亮地死**"。
//   · main:scene = 场景实体注册、HDR/AO 后处理链、FSR 可用性判定、剔除候选表、Renderer
//     构造。它回答的是"**渲染后端怎么拼起来**"。
//   ⟹ 判据 = **被测对象是不是 GI 的时域/探针语义**。本单元里每一个 throw 都在判 GI 的蕴含关系
//     （`rtgi.realtime` ⇒ `rtgi.enabled`、图里有 pass ⇒ 注册表有条目），而 main:scene 里的
//     每一个 throw 都在判后端装配顺序。两类失败没有一条重合。
//
// 顺带一条真实收益：`assembleRtgiTrace` 与 `assembleDdgiPasses` 的入参表（各 9~11 项）
// 以前和 `assembleBackEnd` 挤在同一份文件里，改一条臂的人要在 1000 行里翻；现在它们
// 与两条 `register*Production` 同屏。
//
// 🔴 **纯搬移的无损判据**：搬前后对「非注释非空行」做多重集差，被搬的四条函数体一字未改
// （含全部注释与判据）。跨分区的两条入口（`assembleRtgiTrace` / `assembleDdgiPasses`）
// 按 main:assets 的先例在 main.cppm 里加声明，调用点（`assembleBackEnd`）一个字未改。
module main:gi;

import main;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import rlstd;
import vk_device;
import vk_resources;
import vk_swapchain;
import scene_data;      // SceneDataService
import scene_context;  // RenderOrigin（DDGI 探针重定位的视口原点来源）
import render_target_cache;  // RenderTargetCache
import shader_registry;      // ShaderRegistry（DDGI 的管线条目）
import compute_registry;     // ComputeRegistry（节点体的登记处）
import rtgi_realtime;        // RtgiRealtime / RtgiHistoryFix（对照臂生产段节点体）
import rtgi_di;              // RtgiDiInitial/Temporal/Spatial/Final（Stage 4b：DI 四条 pass）
import rtgi_restir;          // RtgiRestirInit / Temporal / Resolve（实验臂生产段节点体）
import rtgi_nrd;             // RtgiNrdPack / RtgiNrdTemporal / RtgiNrdUnpack（门 `rtgi.nrd_shape` 的三条节点体）
import rtgi_wet_spec_filter;  // RtgiWetSpecFilter（P4a 能力组 `rtgi.denoise.wet_spec_filter` 一条节点体；
                             // 独立模块的理由 → 那个文件头，一句话：注册条件与失效形态都不同轴）
#if defined(RGL_NRD)
import rtgi_nrd_external;    // 真 NRD 的 adapter / external / external_unpack（门 `rtgi.nrd_external`）
#endif
import rtgi_bake;            // RtgiBake::traceSlots（TLAS / 颜色表 / 天空表的槽位来源）
import ddgi_passes;          // DdgiTrace / DdgiBlendIrradiance / DdgiBlendDistance
import ddgi_volume;          // DdgiVolumeDesc + ddgiCheckEnabled（蕴含关系判点）
import ddgi_relocate;        // runDdgiRelocation（启动期一次性，不在图内）
import offgraph_sync;        // OffGraphSync（DDGI relocation 那条边的发射账）
import render_graph;         // 图事实谓词与 pass 名常量
import diagnostics;          // 诊断门（日志与状态）
import runtime_config;       // RtgiDenoiseLive（`rtgi.denoise` 九枚调参的**活值**载体：本分区
                             // 只把它**原样递给节点体**，不判值域、不挑默认值、不拷值——拷值 =
                             // 热载改不到 ⟹ `RtgiDenoiseTuning` / `RtgiDenoiseLive` 声明处）
import rllogger;

namespace RGL {

/**
 * **对照臂**（`rtgi.restir = false`，出厂默认）生产段的四条节点体登记：
 * `rtgi_trace` →（门开：`rtgi_skynee`）→ `rtgi_temporal` → `rtgi_history_fix`。
 *
 * 从 `assembleRtgiTrace` 拆出的判据 = **臂**（与装饰器 `decorateRtgiTracePass` 里 `if (restir)`
 * 的早退同一条边界）：两条臂的生产段节点体没有一行共享。混在一个函数里就得在每条 `add` 前挂
 * `if (!restir)`，而"漏挂一个 if"的失效形态是门开时多注册一条图里不存在的 pass（不红，
 * 只是白建 shader object）—— 拆分能避免的正是这类静默。纯搬移，四条 `add` 的实参一个字未改。
 */
void registerRtgiLegacyProduction(ComputeRegistry& computeRegistry, DeviceContext& device,
		Resources& resources, RenderTargetCache& rtCache, SceneDataService& sceneData,
		Swapchain& swapchain, RGL::RtgiBake& rtgiBake, uint32_t depthSlot, uint32_t normalSlot,
		bool rtgiHistoryFix, bool rtgiSkyNee) {
	computeRegistry.add(std::make_unique<RtgiRealtime>(device, resources, rtCache, sceneData,
		rtgiBake, depthSlot, normalSlot, swapchain.getRenderExtent(), /*enabled=*/true),
		std::string{kRtgiTracePassName});
	// ── 天空亮格显式采样（门 `rtgi.sky_nee`）：一条 pass 一个条目，插在 trace 与 temporal 之间 ──
	// 🔴 注册条件 = **图事实**（装饰器按同一个 bool 插了这条 pass），不是配置意图。少注册 =
	// `Renderer` 构造期 throw 点名缺的 state（同下面那条核对）；多注册（门关时注册了）不会红，
	// 但那条节点体的 shader object 就白建了——所以本行吃的必须是 `rtgiSkyNee`，与装饰器同源。
	// 它也借烘焙的 TLAS ⟹ 同一条「必须先于 RtgiBake 析构」红线（保证方式逐字同 trace）。
	if (rtgiSkyNee)
		computeRegistry.add(std::make_unique<RtgiSkyNee>(device, resources, rtCache, sceneData,
			rtgiBake, depthSlot, normalSlot, swapchain.getRenderExtent(), /*enabled=*/true),
			std::string{kRtgiSkyNeePassName});
	// temporal 不碰烘焙的 TLAS / 颜色表 / 天空表（那是 trace 的活），只要 depth + scene data
	// 的两枚子范围槽 + RT 缓存的图 ⟹ 构造参数比 trace 少两枚，也少一条"必须先于 RtgiBake
	// 析构"的红线（它不引用烘焙）。
	// 🔴 末尾那个 `rtgiSkyNee` 与上面装饰器插的输入边**同一个变量**：它决定 temporal 的 g_signal
	// 绑 `rtgi_signal` 还是 `rtgi_signal_nee`，两处不同源 = 描述符指一张图而 barrier 按另一张转。
	computeRegistry.add(std::make_unique<RtgiTemporal>(device, resources, rtCache, sceneData,
		depthSlot, swapchain.getRenderExtent(), /*enabled=*/true, rtgiSkyNee),
		std::string{kRtgiTemporalPassName});
	// ── 探针先验（§6 刀 6 后半）：读 temporal 的 accum/accum2 + 探针场，写 fixed/fixed2。
	// 不引用 RtgiBake（探针场槽走 `Resources::ensureRtgiGridSlots`，与成片 GI 同一批）。
	computeRegistry.add(std::make_unique<RtgiHistoryFix>(device, resources, rtCache, sceneData,
		depthSlot, normalSlot, swapchain.getRenderExtent(), /*enabled=*/true, rtgiHistoryFix),
		std::string{kRtgiHistoryFixPassName});
}

/**
 * **实验臂**（门 `rtgi.restir`）生产段的三条节点体登记：
 * `restir_init` → `restir_temporal` → `restir_resolve`。
 *
 * 与对照臂同一条核对（少注册 = `Renderer` 构造期 throw 点名 state），差别只在接的附件。
 * 三条都**不引用** `RtgiBake`：init 与 temporal 吃的是它的 `traceSlots()` 取出的**槽号值**
 * （TLAS / 颜色表 / 两张天空表 / 实例几何表，与 trace 同一批，不另建），resolve 只要
 * depth + 四张 reservoir。
 * ⟹ 本臂不新增「必须先于 `RtgiBake` 析构」那条生命周期红线（拿的是值，不是引用）。
 *
 * 🔴 **三条一起注册**（第 2 段起）：漏 `restir_temporal` 的现场不是"没有时域复用"，
 * 而是 `Renderer` 构造期 throw「图里有 pass 而 ComputeRegistry 无条目」——那是响亮失败，
 * 比静默好；反过来，**多**注册（门关时注册）不红但白建 shader object，所以本函数只在
 * 门开时被调（调用方 = `assembleRtgiTrace`，与装饰器同一个 bool 同源）。
 *
 * ## 为什么 NRD 形状尾那三条也登记在这里（而不是住在去噪尾那一组）
 *
 * 去噪尾的注册点在 `assembleRtgiTrace`（à-trous×3 + upsample，**两条臂共享**），而
 * `rtgi_nrd_pack` / `rtgi_nrd_temporal` / `rtgi_nrd_unpack` 的门是 `restir && nrdShape`——与
 * `appendRtgiDenoiseTail` 里折出来的那个 `nrdTail` 逐字同形。本函数已经在 `restir` 为真时才被调，
 * 所以这里只需要再判 `nrdShape` 一枚；把三条放进共享的那一段，就得在**每条臂**的调用路径上各折
 * 一次同一个合取。
 * @param nrdShape 门 `rtgi.nrd_shape`（由 `assembleRtgiTrace` 透传，与图侧同一个配置源）。
 * @param spatialSamples / spatialRadius spatial 的**邻居图案**两枚（`rtgi.restir_spatial_samples` /
 *        `rtgi.restir_spatial_radius`，默认 **2 / 32** = 规格 §5.2 的默认档）。两枚都只透给
 *        `RtgiRestirSpatial` 的 push，纪律与上面 `historyWindow` 相同：它们改的是那条 pass
 *        **采哪些邻居**（图案），不新增 pass、不新增附件，所以本函数不为它们做任何图侧裁决。
 *        🔴 合法域（samples 1..8、radius > 0）的判点在 `RtgiRestirSpatial` 构造函数（唯一消费点），
 *        本函数与配置层都不校验；shader 里那两个 `kSpatialSampleCount` / `kSpatialRadius`
 *        常量已删 ⟹ 这条路径是那两个值的唯一来源。
 *        ⚠ 邻居偏移**表**不在这里透传：它是节点体构造期自己生成的自有资源（8192 项常量，
 *        与配置无关），见 `RtgiRestirSpatial::neighborOffsets`。
 * @param metalroughSlot `gbuffer_metalrough` 的 SAMPLED_IMAGE 堆槽（= `(*gbSlots)[3]`，
 *        契约表序）。两条臂都要它，但**问的是两件事**：
 *         · `RtgiNrdPack`（第二刀起）读全分辨率 G-buffer 算 viewZ / 法向 / roughness 去噪 guide；
 *         · ReSTIR 的四条 pass（2026-11-11 起）读它算 **BRDF**：`.r = metallic`、`.g = roughness`
 *           连同 `albedoSlot` 那条一起喂 target（选择权重）与 final（出射 radiance）。
 *        与 normalSlot 同一条纪律：槽由装配层领（`gBufferSlotsAndLightEntry`），
 *        本函数**不**自己 ensure（第二份规格 = `checkSpec` 项数对账报漂移）。
 * @param velocitySlot `velocity` 的 SAMPLED_IMAGE 堆槽（同为装配层领，`assembleHdrAoChain`
 *        在 RT 建好后 `heapSlot(kVelocityName)` 取）。第四刀起 pack 的 motion 从假 0 换成真
 *        MV；它的门 `velocityField` 由 `deriveVelocityField` 派生（`aa=fsr || rtgi.nrd_shape`），
 *        所以 `nrdShape` 为真时这张图必在图里——取不到槽 = 派生/装饰/装配三者之一漂了，
 *        `assembleRtgiTrace` 在那之前已响亮 throw，本函数只在 `nrdShape` 分支里用这个号。
 * @param denoise 降噪尾可调常数的**活值**载体（`rtgi.denoise`，由 `assembleRtgiTrace` 原样透传，
 *        唯一实例在 `assembleBackEnd` 里创建并 emplace 进 `registry.ctx()`）。本函数只用它的三枚
 *        （帽子两枚 + γ），落点唯一 = `RtgiNrdTemporal` 构造 → 它每帧填的那个 push。
 *        🔴 与上面 `candidates` / `historyWindow` 那几枚**不同一条纪律**：那几枚的合法域判点在
 *        各自构造函数（那里还要按值做资源决定），本枚在**解析期**就拒完了（`readRtgiDenoiseBlock`，
 *        热载那条写入路径也经它），所以本函数与节点体都**不**再判一次——写第二个判点 = 两处可以
 *        各自判得不一样。
 *        🔴 **指针而非值**（2026-11-17 热载这一刀）：本函数往下传的是同一份 shared_ptr，中途
 *        一处改成"拷一份 `RtgiDenoiseTuning` 再传"= 那条尾当场退回"改档要重启"。
 */
void registerRestirProduction(ComputeRegistry& computeRegistry, DeviceContext& device,
		Resources& resources, RenderTargetCache& rtCache, SceneDataService& sceneData,
		Swapchain& swapchain, const RtgiTraceSlots& slots, uint32_t depthSlot, uint32_t normalSlot,
		uint32_t albedoSlot, uint32_t metalroughSlot, uint32_t velocitySlot, uint32_t candidates,
		bool spatial, uint32_t spatialSamples, float spatialRadius, uint32_t historyWindow,
		bool nrdShape, bool nrdExternal, bool nrdSplitTail,
		bool wetSpecFilter, uint32_t wetSpecStep, bool wetSpecFirefly,
		std::shared_ptr<RtgiDenoiseLive> denoise) {
	// ── 初始 reservoir：K=4 余弦候选 → Make/Combine/Finalize → 三张半分辨率 RGBA32F ──
	// 🔴 2026-11-11 起三条 pass（init/temporal/resolve）**都要**材质：target = `lum(BRDF·L·cos)`
	// 是选择权重，final 的 `BRDF·radiance·weightSum` 是出射 radiance。三处吃的是**同一对**槽
	// （本函数的 `albedoSlot` / `metalroughSlot`，装配层按契约表序 `[0]`/`[3]` 领），
	// 于是"同一帧的 fresh target 在 init 与 temporal 里逐位相同"这条前提有结构保证 ——
	// 各自 ensure 一份就是给同一张图造两个规格（`checkSpec` 项数对账报漂移的那条红线）。
	computeRegistry.add(std::make_unique<RtgiRestirInit>(device, resources, rtCache, sceneData,
		slots, depthSlot, normalSlot, albedoSlot, metalroughSlot, swapchain.getRenderExtent(),
		/*enabled=*/true, candidates),
		std::string{kRestirInitPassName});
	// ── 时域复用（第 2 段）：本帧 init 四张 + 上一帧 hist 四张 → 合并 → temporal 四张 ──
	// 它**不再**收 slots：Basic 档一根射线都不追，原先那枚 TLAS 绑定 2026-11-14 从 shader 与
	// 节点体一起删掉（接回 ray-traced bias correction 时连参数带绑定一起加回来）。
	// 它也是本臂**唯一**持有跨帧状态的节点体（四枚 generation 判换代）。
	// 窗长（`rtgi.restir_history`）在这里进节点体：它是 shader 侧那个 M 上限的**唯一来源**
	// （shader 里的 `kMaxHistoryLength` 常量已删），合法域 0..20 的判点也在那个构造函数。
	computeRegistry.add(std::make_unique<RtgiRestirTemporal>(device, resources, rtCache,
		sceneData, depthSlot, normalSlot, albedoSlot, metalroughSlot,
		swapchain.getRenderExtent(), /*enabled=*/true, historyWindow),
		std::string{kRestirTemporalPassName});
	// ── 同帧空间重采样（第 3 段）：temporal 本帧刚写的四张 + 同帧邻居 → spatial 四张 ──
	// 它要 `gbuffer_albedo`（材质相似判据）；TLAS 绑定保留给 ray-traced bias correction
	// （Basic 不追样本可见性），构造参数与 temporal 同形；
	// 它与 temporal 唯一的构造性差别 = **没有跨帧状态**（无 hist 槽、无 generation、无 commit）。
	// 🔴 按门 `rtgi.restir_spatial` **注册**（门关 = 连 shader object 都不建）。它必须与图侧
	// `insertRestirSpatialPass` 那个 if 同源：图里插了 pass 而这里不注册 = `Renderer` 构造期
	// throw 点名缺的 state（响亮）；反过来这里注册了而图里没有 = 不红、只是白建一份
	// shader object（静默）—— 所以两边都吃同一个 bool，而不是各自判。
	if (spatial)
		computeRegistry.add(std::make_unique<RtgiRestirSpatial>(device, resources, rtCache,
			sceneData, slots, depthSlot, normalSlot, albedoSlot, metalroughSlot,
			swapchain.getRenderExtent(),
			/*enabled=*/true, spatialSamples, spatialRadius),
			std::string{kRestirSpatialPassName});
	// ── final shading：读 temporal 或 spatial 刚写的四张图，写既有的 fixed / fixed2 ──
	// 它不碰烘焙（无 TLAS、无表），构造参数比 init 少一截；与对照臂的 history_fix 写的是
	// **同两个附件**，这一条接缝是 à-trous 三轮与 upsample 零改动的全部依据。
	// 🔴 `spatial` 决定它吃哪四张（走 `restirResolveImageNames`，图侧输入边同一个函数）。
	// 第 5 刀：它还要 sceneData / slots / normalSlot / slots.skyNee —— 天空亮格的 NEE 项要
	// 重建世界点（sceneHeader）、发一根阴影射线（TLAS）、算 cosθ（normal），而 A 格的判定
	// 🔴 **必须与上面 init 换绑 B-only 表读的是同一个 struct**（`slots.skyNee`，烘焙启动期算好的
	// 那一个）。两边不同源 = 双计（都补 A）或漏计（都不补 A），症状是整体偏亮/偏暗一个与内容
	// 成比例的常数，而画面照动、VVL 照静默、编译照过。
	computeRegistry.add(std::make_unique<RtgiRestirResolve>(device, resources, rtCache,
		sceneData, slots, depthSlot, normalSlot, albedoSlot, metalroughSlot,
		swapchain.getRenderExtent(), /*enabled=*/true,
		// P1 末位 = 尾的合取（resolve 是否写 `rtgi_hitdist`）。本函数只在 `restir` 为真时被调，
		// 所以这里传 `nrdShape` 与图侧 `restir && nrdShape` 等价；节点体内部经 `rtgiHitDistName`
		// 换算成名字（与图侧那条输出边同一个函数）。
		// P1.5 末位 = 活值载体（命中距离米刻度，与下面 pack 传的是**同一个 shared_ptr**）。
		// P2a 的末实参 = 调用方（`assembleRtgiTrace`）**已经折好**的合取 `splitTailArm`
		// （`restir && nrd_shape && !nrd_external && nrd_split_tail`）。本函数不再自己判一遍：
		// 与图侧 `decorateRtgiTracePass` 的 `splitTailArm` 同形（那边多一条裸 `restir`，本函数
		// 已在 restir 为真时被调）。节点体内部经 `rtgiFixedVarianceName` 换算成名字，与图侧那条
		// **第四条输出边**同一个函数。互斥判据（与 nrd_external 同时开）在
		// `main_graph.cppm::requireNrdSplitTailRelations` 已拒启动。
		spatial, slots.skyNee, nrdExternal, nrdShape, nrdSplitTail, denoise),
		std::string{kRestirResolvePassName});
	// ── NRD 形状去噪尾（门 `rtgi.nrd_shape`）的三条 pass ──
	// 🔴 注册条件与图侧 `appendRtgiDenoiseTail` 里插 pass 的条件**同一个合取**（本函数已在
	// restir 为真时被调，所以这里只剩 `nrdShape` 一枚）。少注册 = `Renderer` 构造期 throw 点名
	// 缺的那条 state（响亮）；多注册 = 不红、只是白建三份 shader object（静默）——
	// 所以两边吃同一个 bool，而不是各自判（同上面 `spatial` 那条逐字同一条纪律）。
	// 🔴 **三条一起注册**（第二刀起）：漏 `rtgi_nrd_temporal` 的现场不是"没有时域复用"，而是
	// `Renderer` 构造期 throw「图里有 pass 而 ComputeRegistry 无条目」——那是响亮失败。
	// 三个类**不引用** `RtgiBake`（只借 RT 缓存的槽 + scene data 的头区）⟹ 本臂不新增生命周期红线。
	if (nrdShape) {
		// pack 是三家里唯一要 G-buffer 的：depth + normal + metalrough + velocity 四枚采样槽
		// + sceneHeader。两条尾（自研 / 真 NRD）都从它开始。
		computeRegistry.add(std::make_unique<RtgiNrdPack>(device, resources, rtCache, sceneData,
			depthSlot, normalSlot, metalroughSlot, velocitySlot, swapchain.getRenderExtent(),
			// P1.5：与上面 resolve 传的是**同一个** shared_ptr（ctx 里那一份）——两条命中距离
			// 消费路同档的唯一机器保证；nullptr 会被两边构造期当场拒（见各自那条 refuse）。
			denoise, /*enabled=*/true,
			// P2a 第 2 步：分通道档合取（与上面 resolve 那枚**同一个** bool，也与图侧
			// `rtgiNrdPackPassDesc` 挂不挂那两条 `_spec` 边同一个决定）。它在这里只决定"第五张
			// 输出到底存不存在"，不决定前四张的任何字节。
			nrdSplitTail,
			// P4a 能力组（合取 `splitTail && wet_spec_filter`，与图侧 `rtgiNrdPackPassDesc` 挂
			// 那条 `rtgi_wet_weight` 输出边**同一个折法**）。它只决定"第六张输出存不存在"，
			// 不改前五张的一个字节。
			wetSpecFilter),
			std::string{kRtgiNrdPackPassName});
		if (nrdExternal) {
#if defined(RGL_NRD)
			// resolve 在外部尾把 `rtgi_fixed2` 写成**原始 specular**（不是二阶矩），adapter 从这里
			// 读第二路信号。resolve 的构造已经在上面 ensure 过 fixed2 的采样槽。
			const auto fixed2Slot = rtCache.heapSlot(std::string{kRtgiFixed2Name});
			if (!fixed2Slot)
				throw std::runtime_error(
					"rtgi restir: rtgi.nrd_external=true 但 rtgi_fixed2 的采样槽不在场——"
					"resolve 没 ensure 成功（看启动日志 rtgi restir 那一行）");
			computeRegistry.add(std::make_unique<RtgiNrdAdapter>(device, resources, rtCache,
				sceneData, depthSlot, *fixed2Slot, swapchain.getRenderExtent(), /*enabled=*/true),
				std::string{kRtgiNrdAdapterPassName});
			computeRegistry.add(std::make_unique<RtgiNrdExternal>(device, resources, rtCache,
				sceneData, swapchain.getRenderExtent(), /*enabled=*/true),
				std::string{kRtgiNrdExternalPassName});
			computeRegistry.add(std::make_unique<RtgiNrdExternalUnpack>(device, resources, rtCache,
				albedoSlot, metalroughSlot, swapchain.getRenderExtent(), /*enabled=*/true),
				std::string{kRtgiNrdExternalUnpackPassName});
#else
			throw std::runtime_error("rtgi.nrd_external = true 需要 RGL_NRD=ON 的构建"
				"（本构建没有 NRD SDK / 节点体；出厂默认 RGL_NRD=OFF）");
#endif
		} else {
			// temporal 只要 RT 缓存的槽（五张输入 + 四张历史 + 四张输出），不碰 G-buffer；它的 SPV
			// 里连 sceneHeader 都没有（`rtgi_nrd_temporal.comp.slang` 文件头那条）。给它 sceneData
			// **只为** CPU 侧的相机跳切位 `nrdCamera().historyValid`（叠加到 push 的 historyValid 上），
			// 不领任何描述符——"接了相机历史作废判据"≠"绑了 scene data"。
			// P2a 第 2 步：这两条节点体吃的档位与上面 resolve 那个是**同一个 bool**
			//   （形参 `nrdSplitTail` = 调用方 `assembleRtgiTrace` 折好的 `splitTailArm`），
			//   也即与图侧 `appendRtgiNrdSelfPasses` 挂边时吃的是同一个决定：temporal 用它换
			//   矩源的名字、unpack 用它决定"重建出射"那一支与那三条读边。本函数**不再自己判**。
			computeRegistry.add(std::make_unique<RtgiNrdTemporal>(device, resources, rtCache,
				sceneData, swapchain.getRenderExtent(), denoise, /*enabled=*/true, nrdSplitTail,
				/*specPath=*/false),
				std::string{kRtgiNrdTemporalPassName});
			// ── P2a 第 2 步：specular 那一路的 temporal（**同一个类、同一份 SPV**，只换名字）──
			// 🔴 注册条件 = 图侧 `appendRtgiNrdSelfPasses` 插那条 pass 的条件（同一个 `nrdSplitTail`）：
			//   少注册 = `Renderer` 构造期 throw「图里有 pass 而 ComputeRegistry 无条目」（响亮），
			//   多注册 = 白建一份 shader object（静默）——所以两边吃同一个 bool。
			// 🔴 P2b（2026-11-18）：这一路**现在有自己的四张历史**（`rtgi_nrd_hist*_spec` + 帧末
			//   四条 commit，申报条件与它同一条合取），所以原来那枚 `withHistory=false` 连同它的
			//   形参一起删了。"这一路读哪四张"由节点体按 `specPath` 选表，装配层不再表态 ——
			//   在这里再留一枚恒真的门位 = 给不可达状态写静默语义。
			if (nrdSplitTail)
				computeRegistry.add(std::make_unique<RtgiNrdTemporal>(device, resources, rtCache,
					sceneData, swapchain.getRenderExtent(), denoise, /*enabled=*/true,
					nrdSplitTail, /*specPath=*/true),
					std::string{kRtgiNrdTemporalSpecPassName});
			// ── P4a 能力组（合取 `splitTail && rtgi.denoise.wet_spec_filter`）的节点体 ──
			// 🔴 注册条件 = 图侧 `appendRtgiNrdSelfPasses` 插那条 pass 的条件（**同一个**折好的
			//   合取，由 `assembleRtgiTrace` 传下来）。少注册 = `Renderer` 构造期 throw
			//   「图里有 pass 而 ComputeRegistry 无条目」（响亮，与上面几条同一条核对）；
			//   多注册 = 白建 shader object（静默）⟹ 两边必须吃同一个 bool，不各自判。
			// depth/normal 用的是**本函数已有的那两枚**槽（与 pack / à-trous / upsample 同一对，
			// 各自 ensure = 第二个规格）。step 是结构档：构造期定一次，不热载（`RtgiDenoiseLive`
			// 里没有它，也不该有）。
			if (wetSpecFilter)
				computeRegistry.add(std::make_unique<RtgiWetSpecFilter>(device, resources, rtCache,
					depthSlot, normalSlot,
					// 中心格粗糙度 → 共享核的法向门（2026-11-19 噪点批）。与 pack / unpack /
					// restir 那族吃的是**同一枚** metalrough 槽（契约表序 [3]，装配层领一次）。
					metalroughSlot, swapchain.getRenderExtent(), wetSpecStep,
					// P4b 火点档：只在**本条 pass 已经在图里**时才有意义（上面那个 if）。它不改图
					// 形态 ⟹ 这里不需要再折一次合取，原样透传配置位。
					wetSpecFirefly,
					/*enabled=*/true),
					std::string{kRtgiWetSpecFilterPassName});
			// unpack 的两枚材质槽与 pack / resolve 吃的是**同一对**（契约表序 [0]/[3]），
			// 各自 ensure 一份 = 给同一张图造两个规格（`checkSpec` 那条红线）。
			computeRegistry.add(std::make_unique<RtgiNrdUnpack>(device, resources, rtCache,
				albedoSlot, metalroughSlot, swapchain.getRenderExtent(), /*enabled=*/true,
				nrdSplitTail,
				// 🔴 P4a：unpack 的 `g_specular` 读哪一张 = 与图侧那条输入边同一个选择函数的返回值；
				//   这里传的 bool 与上面 pack / 新 pass 的是**同一个局部量**。
				wetSpecFilter),
				std::string{kRtgiNrdUnpackPassName});
		}
	}
}

/**
 * ReSTIR DI Stage 4b 的节点体登记（声明与 @throw 见 main.cppm 接口注释）。
 * 门关 / 图里没有 pass = `enabled=false` = 首行早退，不注册、不建 shader object。
 */
void assembleRtgiDi(ComputeRegistry& computeRegistry, DeviceContext& device,
	Resources& resources, RenderTargetCache& rtCache, SceneDataService& sceneData,
	RGL::RtgiBake& rtgiBake, uint32_t depthSlot, uint32_t normalSlot, uint32_t albedoSlot,
	uint32_t metalroughSlot, uint32_t diLightSlot, vk::Extent2D renderExtent, bool pairwise,
	bool enabled) {
	// 门关 / 图里没有这条 pass = 调用方传 false ⟹ 不注册（结构性零改动）。
	if (!enabled)
		return;
	// 历史年龄上限 = 规格 §5.1 的默认档 20。本刀不接配置（任务书给的就是这个常量）；
	// 将来要调时**只准**从这里换成配置值 —— shader 里不写默认值（否则是两份真相）。
	constexpr uint32_t kRtgiDiMaxHistoryLength = 20;
	const auto slots = rtgiBake.traceSlots();
	if (!slots)
		throw std::runtime_error(
			"rtgi.di=true 但 RtgiBake 没给出 trace 槽（TLAS）——rtgi.di 蕴含 rtgi.enabled，"
			"烘焙没跑/RtgiBake::run 失败/buildSceneTlas 没跑三者之一；DI 不另建第二份 TLAS");
	computeRegistry.add(std::make_unique<RtgiDiInitial>(device, resources, rtCache, sceneData,
		slots->tlas, depthSlot, normalSlot, albedoSlot, metalroughSlot, diLightSlot,
		renderExtent, /*enabled=*/true),
		std::string{kRtgiDiInitialPassName});
	// temporal 不吃 TLAS（0 射线），但吃 TAA 区（`prevViewProj`）与当前材质。
	computeRegistry.add(std::make_unique<RtgiDiTemporal>(device, resources, rtCache, sceneData,
		depthSlot, normalSlot, albedoSlot, metalroughSlot, diLightSlot, renderExtent,
		kRtgiDiMaxHistoryLength, /*enabled=*/true),
		std::string{kRtgiDiTemporalPassName});
	// spatial 不吃 TLAS（0 射线），但自己持一枚邻居偏移表（自有 GPU 资源）。
	computeRegistry.add(std::make_unique<RtgiDiSpatial>(device, resources, rtCache, sceneData,
		depthSlot, normalSlot, albedoSlot, metalroughSlot, diLightSlot, renderExtent, pairwise,
		/*enabled=*/true),
		std::string{kRtgiDiSpatialPassName});
	// final 吃 TLAS：对最终被选中的样本追**恰好一根** final visibility（论文口径，每帧无条件追，
	// 没有复用窗口 / shortcut）。
	computeRegistry.add(std::make_unique<RtgiDiFinal>(device, resources, rtCache, sceneData,
		slots->tlas, depthSlot, normalSlot, albedoSlot, metalroughSlot, diLightSlot,
		renderExtent, /*enabled=*/true),
		std::string{kRtgiDiFinalPassName});
}

/**
 * 按**路**登记三轮 à-trous 的节点体（P2a 第 2 步：门 `rtgi.nrd_split_tail` 开时多一条 specular
 * 那一路 = 同一张接线表的 `_spec` 版，**同一个类、同一份 SPV、同样的三轮**）。
 *
 * ## 为什么这是一条缝（判据 = 职责，不是"调用方又长了"）
 *
 * `assembleRtgiTrace` 的职责是「按门决定哪些支线存在、按什么顺序装配」；「一轮 à-trous 到底
 * 怎么登记」（查哪张接线表、round 从哪来、state 名取哪一格）是另一件事。两件事混住时认知
 * 复杂度当场超线（实测 20 > 15，2026-11-18 本刀），而那正是"两件事挤在一个函数里"的机器读数
 * ——拆的判据是数据流方向（这里 = 表→条目 vs 门→支线），不是行数。
 *
 * 🔴 门关档只跑**一遍**内层循环（`specPath && !splitTail` 直接跳过），所以出厂 / legacy /
 *   外部三档的注册**条数与顺序逐字不变**；`splitTail` 与图侧 `appendRtgiNrdSelfPasses` 插
 *   那三条 pass 的条件是**同一个 bool**（少注册 = `Renderer` 构造期 throw 点名缺的 state，
 *   响亮；多注册 = 白建三份 shader object，静默 —— 所以两边必须同源，不在这里再判一次门）。
 * @param splitTail 装配层折好的分通道档合取（`assembleRtgiTrace` 里那枚局部量）。
 */
void registerAtrousStages(ComputeRegistry& computeRegistry, DeviceContext& device,
	Resources& resources, RenderTargetCache& rtCache, uint32_t depthSlot, uint32_t normalSlot,
	uint32_t metalroughSlot, vk::Extent2D renderExtent, bool nrdTail, bool splitTail,
	std::shared_ptr<RtgiDenoiseLive> denoise) {
	for (const bool specPath : {false, true}) {
		if (specPath && !splitTail)
			continue;
		const auto& stages = rtgiAtrousStages(specPath);
		for (uint32_t round = 0u; round < stages.size(); ++round)
			computeRegistry.add(std::make_unique<RtgiAtrous>(device, resources, rtCache,
				depthSlot, normalSlot, metalroughSlot, renderExtent, round, /*enabled=*/true,
				nrdTail, denoise, specPath, splitTail),
				std::string{stages[round].passName});
	}
}

/**
 * 实时链的**全部节点体**：生产段（两条臂二选一）+ 去噪尾（à-trous×3 + upsample，两条臂共享）。
 * 所有节点体共用同一扇门（调用方给的 `rtgiBake != nullptr` = 图事实 `rtgiTraceDecorated`），
 * 少注册任何一条 = `Renderer` 构造期 throw 点名缺的 state。
 *
 * ## 两条臂（`rtgiRestir` 决定，与装饰器 `decorateRtgiTracePass` 同一个 bool）
 *
 *  · 对照臂（默认）= `rtgi_trace` →（门开：`rtgi_skynee`）→ `rtgi_temporal` → `rtgi_history_fix`
 *    四条，在 `registerRtgiLegacyProduction`；
 *  · 实验臂（门 `rtgi.restir`）= `restir_init` → `restir_resolve` 两条，
 *    在 `registerRestirProduction`。
 *
 * 拆成两个函数的判据 = **臂**（不是行数）：两条臂的生产段节点体没有一行共享，混写就要在每条
 * `add` 前挂 `if`，而漏挂一个 `if` 不红、只是白建 shader object。去噪尾**不拆**：两条臂逐字同图
 * （`restir_resolve` 写的就是 `history_fix` 写的那两个附件），共享它正是 A/B 读数可归因的前提。
 *
 * ## 为什么抽成函数
 *
 * `assembleBackEnd` 的认知复杂度已压线（`resolveFsrTemporal` 头注释记的"内联加两行即超 15
 * 被 source_checks 点名"就是这条线的实录），而本段有**三条各自独立**的失败判据 + 两条槽号来源
 * ——每多一个节点体只多一行注册（名单 = 图里的 pass 名，注册表按名查）。
 *
 * ## 三条失败判据（全部硬失败，无静默回落）
 *
 *  1. `rtgiBake == nullptr` 而图里有 `rtgi_trace` pass —— 装配错（调用方漏传），不是配置错。
 *     判它没意义？不：这条把「图与装配的判据分家」从"Renderer 构造期 throw 一条不点 rtgi 的名"
 *     变成"这里 throw 并点名"。判据 = 图事实（编译产物里有没有这条 pass），不是配置意图。
 *  2. `bake->traceSlots()` 无值 —— `rtgi.realtime=true` 而 `rtgi.enabled=false`，或烘焙跑了但
 *     失败。这是**蕴含关系**的判点（`rtgiRealtime` 声明处写了"门开但 enabled=false = 启动期硬
 *     失败"），回落 = 图看起来正常而 GI 来源不明。
 *  3. G-buffer normal 槽不在场（`gbSlots` 无值）—— 装饰器的 G-buffer 契约表判据已经保证图里有
 *     那些附件，而 `gbSlots` 是 `deferredMode || ssrDecorated` 才领的；rtgi_trace 的锚点是
 *     deferred 光照 pass ⟹ deferredMode 必真 ⟹ 本判据今天不可达。留着它是**防御性断言**
 *     （同 `resolveFsrTemporal` 那条），因为"今天不可达"依赖的是另一个函数的分支条件。
 *
 * ## 两条槽号来源（都不在本函数申请）
 *
 *  - depth 采样槽 = `Resources::ensureDepthSampleSlot()`，**与 ao / velocity / taa / ssr /
 *    temporal 复用同一枚**（自己算偏移是 `vkresources.cppm` 记过的事故先例；本函数再调一次是
 *    幂等取号，`assembleHdrAoChain` 已经调过）。
 *  - gbuffer_normal 采样槽 = `gbSlots[1]`（下标 = `kGBufferAttachments` 的 normal 条目，
 *    与 `addSsrTraceEntry` 那边同一个来源）。
 *
 * @throw std::runtime_error 上面三条之一，或两个节点体构造自身抛（RT ensure / makeMappedCompute）
 *
 * ## 门 `rtgi.nrd_shape`（NRD 形状去噪尾）在本函数里折成 `nrdTail` 一次
 *
 * 图侧把两枚门折成 `restir && nrdShape` 的地方是 `appendRtgiDenoiseTail` 与
 * `appendRtgiAttachments`（两处同形）。装配侧只准有**一个**同样的折点，于是
 * `RtgiAtrous` / `RtgiUpsample` / `registerRestirProduction` 三处吃的是同一个局部量：
 * 三处各折一次 = 任一处漏 `restir` 就会让描述符指一张图而图边指另一张（VVL 报布局不符），
 * 而门关路径上它还会把两条不在图里的 pass 注册进表（不红，只是白建）。
 * 蕴含判据（`nrd_shape` 而 `restir` 关 = 拒启动）在 `decorateRtgiTraceOrThrow` 已拒过，
 * 本函数不重复判——但也不依赖它没漏判：折点写的是合取，不是 `rtgiNrdShape` 单独。
 */
void assembleRtgiTrace(ComputeRegistry& computeRegistry, DeviceContext& device,
	Resources& resources, RenderTargetCache& rtCache, SceneDataService& sceneData,
	Swapchain& swapchain, const std::optional<std::array<uint32_t, 5>>& gbSlots,
	RGL::RtgiBake* rtgiBake, bool rtgiHistoryFix, bool rtgiSkyNee, bool rtgiRestir,
		uint32_t rtgiRestirCandidates, bool rtgiRestirSpatial,
		uint32_t rtgiRestirSpatialSamples, float rtgiRestirSpatialRadius,
		uint32_t rtgiRestirHistory, bool rtgiNrdShape, bool rtgiNrdExternal,
		bool rtgiNrdSplitTail, RtgiWetSpecFilterGate rtgiWetSpecFilter,
		std::shared_ptr<RtgiDenoiseLive> rtgiDenoise) {
	// 门关：调用方传 nullptr。这里**不查图**——判"该不该装"的权力在调用方（它同时拿着
	// graphResult 与配置），本函数只负责"要装则必须装成"。判据 1 因此写成"给了指针才往下走"
	// 而不是"图里有 pass 却没指针"：后者要在这里重扫一遍编译图，而那份扫描的唯一主人是
	// 装饰器与 `graphHasPassState`（在本处再写一份 = 第三个判定点）。
	if (rtgiBake == nullptr)
		return;
	const auto slots = rtgiBake->traceSlots();
	if (!slots)
		throw std::runtime_error(
			"rtgi.realtime=true 但 RtgiBake 没给出 trace 槽（TLAS / 颜色表 / 天空表）——"
			"三种来源之一：rtgi.enabled=false（实时 trace 蕴含它，烘焙没跑）；RtgiBake::run 返回 "
			"Error（烘焙失败，看启动日志 rtgi 那几行）；buildSceneTlas 没跑（TLAS 地址为 0）。"
			"实时 trace 不另建第二份 TLAS/颜色表（那是第二个真相源），所以烘焙不在场就没法接");
	if (!gbSlots)
		throw std::runtime_error(
			"rtgi.realtime=true 但 G-buffer 槽表不在场（gbSlots 无值）——rtgi_trace 采 "
			"gbuffer_normal，而它只在 deferred 装配里领槽。装饰器的 G-buffer 契约表判据与这条"
			"对不上 = 装配接线被改过，查 gBufferSlotsAndLightEntry 的 deferredMode 分支");
	const auto depthSlot = orThrow(resources.ensureDepthSampleSlot(),
		"rtgi.realtime: 深度采样槽分配失败");
	// 🔴 NRD 形状尾的门在本函数里**只折这一次**（= 图侧 `appendRtgiDenoiseTail` 里那个 `nrdTail`
	// 的装配侧对应物，同一个合取）。下面三处消费它：NRD 尾三条 pass 的注册、à-trous 的 `g_m1`、
	// upsample 的 `g_diffuse`。逐字理由见函数头那条「折成 nrdTail 一次」。
	const bool nrdTail = rtgiRestir && rtgiNrdShape;
	// 🔴 P2a 分通道档的合取：与图侧 `decorateRtgiTracePass` 里的 `splitTailArm` **同形**（那边
	// 多一条裸 `restir`，本行的 `nrdTail` 已含它）。两枚都只喂 `rtgiFixedVarianceName` 一个换算，
	// 判据本体不住在这里。与 `nrd_external` 同时为真的配置在 `main_graph.cppm` 的
	// `requireNrdSplitTailRelations` 就被拒启动（跑在本函数之前），所以这里不必重复判；
	// 合取里仍带 `!rtgiNrdExternal` 是为了让"哪两枚互斥"这件事在两侧都写在同一行里。
	const bool splitTailArm = nrdTail && !rtgiNrdExternal && rtgiNrdSplitTail;
	// 🔴 P4a 能力组的合取：与图侧 `decorateRtgiTracePass` 里的 `wetSpecFilterArm` **同形**
	//   （那边是 `splitTailArm && 配置位`，本行的 `splitTailArm` 已含 `nrdTail && !nrdExternal`）。
	//   两侧各折一次就是本仓那条"图边指 A 而描述符指 B"的入口，所以这里只折**一次**、
	//   往下三处消费点（pack / 新 pass / unpack）全吃这同一个局部量。
	// ⚠ 配置里单开 `wet_spec_filter` 而没开 `nrd_split_tail` 的组合同样在这里被折掉，
	//   而**拒启动**的判点在 `main_graph.cppm::requireWetSpecFilterRelations`（跑在本函数之前）——
	//   两边都做不是重复：那边给人看（"你配了个跑不起来的东西"），这边保证图与节点体同真同假。
	const bool wetSpecFilterArm = splitTailArm && rtgiWetSpecFilter.enabled;
#if !defined(RGL_NRD)
	if (nrdTail && rtgiNrdExternal)
		throw std::runtime_error("rtgi.nrd_external = true 需要 RGL_NRD=ON 的构建"
			"（图里会插 adapter/external/external_unpack，但本构建没有对应节点体）");
#endif
	// NRD pack 的第四张全分辨率输入 velocity：槽由 `assembleHdrAoChain` 领（它在
	// `assembleRtgiTrace` 之前跑），这里按名取号、**不** ensure（第二份规格）。门是
	// `deriveVelocityField` 派生的 `aa=fsr || rtgi.nrd_shape`，走到 `nrdTail` 时后者必真 ⟹
	// 槽必在；取不到 = 派生 / 图装饰 / 装配三者之一漂了，响亮 throw 而不是烘 0 号槽
	// （0 号槽恰好是别的图时 VVL 不响、motion 只是全错）。
	uint32_t velocitySlot = 0u;
	if (nrdTail) {
		const auto slot = rtCache.heapSlot(std::string{kVelocityName});
		if (!slot)
			throw std::runtime_error(
				"rtgi.nrd_shape=true 但 velocity RT 采样槽不在场——三条来源之一："
				"deriveVelocityField 没把 rtgi.nrd_shape 纳入（aa=off 时不会有速度场）、"
				"decorateVelocityPass 没落图、assembleHdrAoChain 没领槽；pack 的 motion 通道"
				"会读到未初始化描述符");
		velocitySlot = *slot;
	}
	// 🔴 生产段 + 去噪尾全部节点体、**同一个门**（调用方给的 `rtgiBake != nullptr` = 图事实
	// rtgiTraceDecorated）。少注册一条 = `Renderer` 构造期 throw 点名缺的那条 state（那条核对
	// 是 compute pass 档第一刀立的），所以这里不存在"接了一半"的静默形态。
	// ⚠ 这里**不抄 pass 条数**（原来写的"六条 / 五类"随门 `rtgi.sky_nee` 就已经是错的数）：
	// 名单的唯一主人是图，核对方式是注册表按名查、缺即 throw。
	// 顺序不敏感（注册表按 state 名查），但按图里的先后写，读起来不用回头查图。
	// ── 生产段：两条臂二选一（与装饰器 `decorateRtgiTracePass` 的 `if (restir)` 同一个 bool）──
	// 🔴 注册集合必须与图里**实际插了哪些 pass** 逐条对齐：少注册 = `Renderer` 构造期 throw
	// 点名缺的那条 state（compute pass 档第一刀立的核对）；多注册不会红，只是白建 shader object。
	// 这就是本行吃的必须是 `rtgiRestir`（与装饰器同源）的原因。
	// 🔴 `(*gbSlots)[3]` = `gbuffer_metalrough`（**契约表序**：albedo/normal/position/metalrough/
	// emissive，见 `kGBufferAttachments`）。第二刀起 pack 要它算 roughness guide。下标写在这里
	// 与上面 `[0]`/`[1]` 同一条已知残余：契约表改序会静默指错通道（债-118 那个洞的又一处，
	// 今天没有机器判据，只有这条注释 + `tests/test_render_graph.cppm` 的按名断言兜着）。
	if (rtgiRestir)
		registerRestirProduction(computeRegistry, device, resources, rtCache, sceneData, swapchain,
			*slots, depthSlot, (*gbSlots)[1], (*gbSlots)[0], (*gbSlots)[3], velocitySlot,
			rtgiRestirCandidates, rtgiRestirSpatial, rtgiRestirSpatialSamples,
			rtgiRestirSpatialRadius, rtgiRestirHistory, nrdTail, rtgiNrdExternal, splitTailArm,
			wetSpecFilterArm, rtgiWetSpecFilter.step, rtgiWetSpecFilter.firefly, rtgiDenoise);
	else
		registerRtgiLegacyProduction(computeRegistry, device, resources, rtCache, sceneData,
			swapchain, *rtgiBake, depthSlot, (*gbSlots)[1], rtgiHistoryFix, rtgiSkyNee);
	// ── 去噪：à-trous 多轮（同一个类多个实例，round = 表的行号）──
	// 🔴 轮数与每轮的 state 名/接线全部来自 `render_graph.cppm` 的 `kRtgiAtrousStages`——本处
	// **不再抄第二份名字数组或 3 这个数**（加一轮只改表 + 词表；漏词表 = 编译期 static_assert 红）。
	// 注册序不敏感（注册表按 state 名查），按表序写。少注册任何一条 = `Renderer` 构造期 throw
	// 点名缺的那条 state（同上面两条的核对，不存在"接了一半"）。
	// 🔴 末尾那个 `nrdTail` 与图侧给三轮挂的那条 m1 输入边**同一个局部量**：它决定 `g_m1` 绑
	// `rtgi_fixed` 还是 `rtgi_nrd_accum`（temporal 的输出，第二刀起），两处不同源 = 描述符指一张
	// 图而 barrier 按另一张转。
	// 🔴 P2a 第 2 步：分通道档时**两张表各注册一轮**（`rtgiAtrousStages(specPath)`，同一份 SPV、
	//   同一份 round 循环，只有 pass 名与接线表不同）。这里不另写一段三轮的复制体：加一轮 / 改
	//   workgroup 时"改一处漏另一路"正是这条写法要消掉的东西（图侧 `appendRtgiNrdSelfPasses`
	//   里那两条 for 同一条理由）。`specPath` 与 `splitTailArm` 同真同假 ⟹ 门关档这个内层循环
	//   只跑一次，出厂/legacy/外部三档的注册序与条数**逐字不变**。
	// 🔴 P2a 第 2 步：两轮注册（diffuse 路恒在；specular 那一路只在分通道档存在）收进
	// `registerAtrousStages`，本函数只留"这条支线在不在"这一个决定（拆的判据与逐字理由见那个函数）。
	// 🔴 2026-11-19 噪点批：多传 `(*gbSlots)[3]` = `gbuffer_metalrough`（契约表序，装配层已经在
	//   `registerRestirProduction` 那里吃过同一枚；这里**不**另 ensure，同一条"第二份规格 =
	//   `checkSpec` 报漂移"的纪律）。门关/legacy 档它也被映射但不被读（门在 push 位上）。
	if (!rtgiNrdExternal)
		registerAtrousStages(computeRegistry, device, resources, rtCache, depthSlot,
			(*gbSlots)[1], (*gbSlots)[3], swapchain.getRenderExtent(), nrdTail, splitTailArm,
			rtgiDenoise);
	// ── 全分辨率联合双边上采样（§6 刀 7）：一条 pass，消费者 binding 52 指它写的
	// `rtgi_diffuse_full`。少注册 = `Renderer` 构造期 throw 点名缺的 state（同上一条核对）。
	// 🔴 `nrdTail` 同上：它决定 `g_diffuse` 绑 `rtgi_diffuse` 还是 `rtgi_nrd_diffuse`。
	computeRegistry.add(std::make_unique<RtgiUpsample>(device, resources, rtCache,
		depthSlot, (*gbSlots)[1], (*gbSlots)[3], swapchain.getRenderExtent(), /*enabled=*/true,
		nrdTail, splitTailArm),
		std::string{kRtgiUpsamplePassName});
}

/**
 * DDGI（M1-B）三条 compute pass 的**节点体**：构造并登记进 compute 注册表；登记之前先跑一次
 * 启动期 probe relocation（M3，图外，见 `ddgi_relocate.cppm`）。
 *
 * ## 为什么与 `assembleRtgiTrace` 是两个函数（而不是往那个函数里加三段）
 *
 * 那个函数的三条失败判据全部关于**屏幕空间**链（G-buffer 槽、depth 采样槽、烘焙 trace 槽），
 * 本函数一条都不读——DDGI 三条 pass 一条 G-buffer 输入都没有（探针摆在哪由 `rtgi.grid` 决定）。
 * 合在一起会让「装配 rtgi 时为什么要求 gbSlots」这类注释要同时解释两条链，而它们唯一的共同点
 * 是都借烘焙那三枚槽。拆的判据 = 哪条链，与 `ddgi_passes.cppm` 头注释那条同源。
 *
 * ## 三条失败判据（全部硬失败，无静默回落）
 *
 *  1. `rtgiBake == nullptr` 而 `ddgiDecorated` 为真 —— 这条**可达**（M1-B 接线实测后改准）：
 *     调用方按 `rtgi.enabled` 给指针，而 `ddgiDecorated` 只要求图里有那三条 pass，
 *     两者之间没有蕴含 ⟹ `rtgi.enabled=false` + `gi_source="ddgi"` 走到这里就是 nullptr。
 *     它不由本判据单独报错，而是由下面第 2 条（`ddgiCheckEnabled` 的 `rtgi.enabled` 那一条）
 *     报出**点名配置键**的消息 —— 这才是"拒启动且说清缺什么"的形态。
 *     ⚠ 本函数**不许**改回吃实时链那个指针：那个的门是 `rtgi.realtime`，
 *     读错门 = `rtgi.realtime=false` 时把"烘焙在场"误报成"rtgi.enabled=false"（实测踩过）。
 *  2. `ddgiCheckEnabled` 拒绝 —— `gi_source = "ddgi"` 而 `rtgi.enabled=false`，或烘焙没跑成。
 *     这是任务书点名的**蕴含关系判点**（M1-A 那条「本刀不存在」的账在这里收）：回落 = 图看起来
 *     正常而 GI 来源不明。实机验收 = `just smoke --set gi_source='"ddgi"' --set rtgi.enabled=false`
 *     非零退出且日志点名。
 *  3. 消费者三枚槽不在场（`ddgiSlots.allocated()` 为假）—— `wireDdgiConsume` 没跑或跑在本函数
 *     之后。图集 storage 槽取不到 = 规格漂了（`checkSpec` 那条红线的成因）。
 *  4. `RenderOrigin` / `RtgiGridTuning` 有一枚不在 registry ctx 里 —— 启动期 relocation 的
 *     `centerRt` 要吃这一对原点，缺省按 0 算的失败形态与债-187 同形（静默偏一整枚原点），
 *     所以当场拒。
 *
 * @throw std::runtime_error 上面四条之一，或三个节点体构造自身抛（RT ensure / makeMappedCompute），
 *        或启动期 relocation 提交失败（`runDdgiRelocation`）
 */
void assembleDdgiPasses(ComputeRegistry& computeRegistry, DeviceContext& device,
	Resources& resources, RenderTargetCache& rtCache, SceneDataService& sceneData,
	RGL::RtgiBake* rtgiBake, const DdgiConsumerSlots& ddgiSlots,
	const DdgiVolumeDesc& volume, entt::registry& registry, OffGraphSync& sync,
	bool ddgiDecorated) {
	// 门关：调用方传 ddgiDecorated = false。这里**不查图**——判「该不该装」的权力在调用方
	// （它同时拿着 graphResult 与配置），本函数只负责「要装则必须装成」。逐字同上那个函数。
	if (!ddgiDecorated)
		return;
	if (const auto check = ddgiCheckEnabled(/*giSourceIsDdgi=*/true, rtgiBake != nullptr,
			rtgiBake != nullptr && rtgiBake->traceSlots().has_value()); !check.enabled)
		throw std::runtime_error(std::string{"rtgi.gi_source = \"ddgi\" 装配被拒："} + check.refusal);
	if (!ddgiSlots.allocated())
		throw std::runtime_error(
			"ddgi 消费者三枚堆槽不在场（binding 53/54/55）——wireDdgiConsume 必须早于管线条目烘焙，"
			"而本函数用的必须是它与本函数共用的那一份；对不上 = 装配接线被改过");

	// 五张图的槽：三张可写图（ray_data / irradiance / distance）走与执行器逐帧装配**同一个**
	// ensure（规格唯一落点 = render_graph:rtslot，两处各写一份 = checkSpec 项数对账报漂移）；
	// 两张历史走 sampled 档（写者是帧末 commit blit，不是 compute）。
	const vk::Extent2D rayExtent{static_cast<uint32_t>(ddgiRayDataTexels(volume).x),
		static_cast<uint32_t>(ddgiRayDataTexels(volume).y)};
	const vk::Extent2D irrExtent{static_cast<uint32_t>(volume.irradianceAtlas.x),
		static_cast<uint32_t>(volume.irradianceAtlas.y)};
	const vk::Extent2D distExtent{static_cast<uint32_t>(volume.distanceAtlas.x),
		static_cast<uint32_t>(volume.distanceAtlas.y)};
	const uint32_t probeSlot = ddgiSlots.probeData;
	const uint32_t raySampled = orThrow(ensureDdgiStorageSlot(rtCache, kDdgiRayDataName,
		kDdgiRayDataName, rayExtent, kDdgiRayDataFormat, /*enabled=*/true),
		"ddgi_ray_data RT 创建失败").sampled;
	const uint32_t rayStorage = orThrow(ensureDdgiStorageSlot(rtCache, kDdgiRayDataName,
		kDdgiRayDataName, rayExtent, kDdgiRayDataFormat, /*enabled=*/true),
		"ddgi_ray_data RT 创建失败").storage;
	const uint32_t irrStorage = orThrow(ensureDdgiStorageSlot(rtCache, kDdgiIrradianceName,
		kDdgiIrradianceFallbackName, irrExtent, kDdgiIrradianceFormat, /*enabled=*/true),
		"ddgi_irradiance RT 创建失败").storage;
	const uint32_t distStorage = orThrow(ensureDdgiStorageSlot(rtCache, kDdgiDistanceName,
		kDdgiDistanceFallbackName, distExtent, kDdgiDistanceFormat, /*enabled=*/true),
		"ddgi_distance RT 创建失败").storage;
	const auto irrHist = orThrow(ensureDdgiHistorySlot(rtCache, kDdgiIrradianceHistName,
		irrExtent, kDdgiIrradianceFormat), "ddgi_irradiance_hist RT 创建失败");
	const auto distHist = orThrow(ensureDdgiHistorySlot(rtCache, kDdgiDistanceHistName,
		distExtent, kDdgiDistanceFormat), "ddgi_distance_hist RT 创建失败");

	// 🔴 **启动期 probe relocation**（M3）。跑在三条 pass 注册之前：它写的那张探针表是三条 pass
	// 与采样面的共同输入，而它自己是一次性同步提交（内部 submit + waitIdle，返回即已完成）。
	//
	// centerRt = 体积中心（渲染相对）+ (渲染原点 − RT 原点)，与每帧 scene data 的 `ddgiShift`
	// **逐字同源**（`render_list_scene_tail.cppm` 那条）。两枚原点用 `find` 取而**不是**缺省按 0：
	// 按 0 算 = 探针整体偏一整枚原点去追射线，症状与债-187 那次 `ddgiShift` 退化完全同形
	// （实测偏 0.15 单位 ≈ 4.5 m 才发现），所以这里当场拒启动，不留一个编译器与 VVL 都不出声的错。
	const auto slots = rtgiBake->traceSlots();
	const auto* renderOrigin = registry.ctx().find<RenderOrigin>();
	const auto* tuning = registry.ctx().find<RtgiGridTuning>();
	if (renderOrigin == nullptr || tuning == nullptr)
		throw std::runtime_error("ddgi: 启动期 relocation 缺原点——RenderOrigin / RtgiGridTuning"
			" 有一枚不在 registry ctx 里（前者由坐标重定基接线写、后者由 buildSceneTlas 写）。"
			"缺省按 0 算会让探针整体偏一整枚原点去追射线，症状与债-187 的 ddgiShift 退化同形，"
			"故拒启动而不是静默继续");
	const auto relocated = orThrow(runDdgiRelocation(device, resources, volume,
		volume.origin + (renderOrigin->position - tuning->rtOrigin), slots->tlas, probeSlot, sync),
		"ddgi: 启动期 probe relocation 失败");
	if (auto* logger = RLLogger::getInstance())
		// 这行是「relocation 到底动了没有」的唯一直接读数：moved 恒 0 = 偏移没生效或椭球上限
		// 把所有移动都拒了；inactive 异常大 = 原点接错（探针全在几何体外打空）。
		logger->info("ddgi: relocation 探针 {} / 偏移非零 {} / INACTIVE {}",
			relocated.probeCount, relocated.movedCount, relocated.inactiveCount);

	// 顺序不敏感（注册表按 state 名查），按图里的先后写，读起来不用回头查图。少注册任何一条 =
	// `Renderer` 构造期 throw 点名缺的那条 state（compute pass 档第一刀立的那条核对）。
	computeRegistry.add(std::make_unique<DdgiTrace>(device, resources, *rtgiBake, rtCache,
		sceneData, rayStorage, probeSlot, irrHist, distHist, volume, /*enabled=*/true),
		std::string{kDdgiTracePassName});
	computeRegistry.add(std::make_unique<DdgiBlendIrradiance>(device, resources, rtCache,
		sceneData, raySampled, probeSlot, irrStorage, irrHist, volume, /*enabled=*/true),
		std::string{kDdgiBlendIrradiancePassName});
	computeRegistry.add(std::make_unique<DdgiBlendDistance>(device, resources, rtCache,
		sceneData, raySampled, probeSlot, distStorage, distHist, volume, /*enabled=*/true),
		std::string{kDdgiBlendDistancePassName});
}

}  // namespace RGL
