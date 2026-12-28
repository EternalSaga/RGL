module;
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
//   · 本单元 = **GI 生产段与探针链**：ReSTIR 生产段（restir_init/temporal/spatial/resolve）
//     与共享去噪尾（à-trous/upsample）的节点体登记。它们回答的是"**GI 这一束 pass 的节点体怎么装、
//     装错要怎么响亮地死**"。
//   · main:scene = 场景实体注册、HDR/AO 后处理链、FSR 可用性判定、剔除候选表、Renderer
//     构造。它回答的是"**渲染后端怎么拼起来**"。
//   ⟹ 判据 = **被测对象是不是 GI 的时域/探针语义**。本单元里每一个 throw 都在判 GI 的装配事实
//     （`rtgi.realtime` 的门、图里有 pass ⇒ 注册表有条目），而 main:scene 里的
//     每一个 throw 都在判后端装配顺序。两类失败没有一条重合。
//
// 顺带一条真实收益：`assembleRtgiTrace` 与 `assembleRtgiDi` 的入参表（各 9~11 项）
// 以前和 `assembleBackEnd` 挤在同一份文件里，改生产段的人要在 1000 行里翻；现在它们
// 与 `registerRestirProduction` 同屏。
//
// 🔴 **纯搬移的无损判据**：搬前后对「非注释非空行」做多重集差，被搬的四条函数体一字未改
// （含全部注释与判据）。跨分区的两条入口（`assembleRtgiTrace` / `assembleRtgiDi`）
// 按 main:assets 的先例在 main.cppm 里加声明，调用点（`assembleBackEnd`）一个字未改。
module main:gi;

import main;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import kdxstd;
import vk_device;
import vk_resources;
import vk_swapchain;
import scene_data;      // SceneDataService
import render_target_cache;  // RenderTargetCache
import compute_registry;     // ComputeRegistry（节点体的登记处）
import rtgi_realtime;        // RtgiAtrous / RtgiUpsample（共享去噪尾节点体）
import rtgi_di;              // RtgiDiInitial/Temporal/Spatial/Final（Stage 4b：DI 四条 pass）
import rtgi_restir;          // RtgiRestirInit / Temporal / Resolve（实验臂生产段节点体）
import rtgi_denoise;             // RtgiDenoisePack / RtgiDenoiseTemporal / RtgiDenoiseUnpack（门 `rtgi.denoise_shape` 的三条节点体）
import rtgi_bake;            // RtgiBake::traceSlots（TLAS / 颜色表 / 天空表的槽位来源）
import render_graph;         // 图事实谓词与 pass 名常量
import diagnostics;          // 诊断门（日志与状态）
import runtime_config;       // RtgiDenoiseLive（`rtgi.denoise` 九枚调参的**活值**载体：本分区
                             // 只把它**原样递给节点体**，不判值域、不挑默认值、不拷值——拷值 =
                             // 热载改不到 ⟹ `RtgiDenoiseTuning` / `RtgiDenoiseLive` 声明处）
import restir_window;        // 债-215：RestirHistoryLive（运动自适应窗活值载体，原样递给节点体）
import kdxlogger;
import sampler_library;      // SamplerLibrary（I2 Phase 3c：EVSSM 采样用的线性 clamp sampler）
import shadow_config;       // activeShadowFormPlan（点光策略档 → EVSSM 采样槽领不领）
import frame_draw_list;      // pointShadowPolicyRuntimeActive（与选灯/条目共用的档位谓词）

namespace Knodax {

/**
 * **实验臂**（门 `rtgi.realtime`）生产段的三条节点体登记：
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
 * ## 为什么去噪尾那三条也登记在这里（而不是住在去噪尾那一组）
 *
 * 去噪尾的注册点在 `assembleRtgiTrace`（à-trous×3 + upsample），而
 * `rtgi_denoise_pack` / `rtgi_denoise_temporal` / `rtgi_denoise_unpack` 的门是 `denoiseShape`——与
 * `appendRtgiDenoiseTail` 里折出来的那个 `denoiseTail` 逐字同形。把它们放在生产段注册旁边，
 * 图侧的同一个合取只有一处折点。
 * @param denoiseShape 门 `rtgi.denoise_shape`（由 `assembleRtgiTrace` 透传，与图侧同一个配置源）。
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
 *        契约表序）。两个消费者都要它，但**问的是两件事**：
 *         · `RtgiDenoisePack`（第二刀起）读全分辨率 G-buffer 算 viewZ / 法向 / roughness 去噪 guide；
 *         · ReSTIR 的四条 pass（2026-11-11 起）读它算 **BRDF**：`.r = metallic`、`.g = roughness`
 *           连同 `albedoSlot` 那条一起喂 target（选择权重）与 final（出射 radiance）。
 *        与 normalSlot 同一条纪律：槽由装配层领（`gBufferSlotsAndLightEntry`），
 *        本函数**不**自己 ensure（第二份规格 = `checkSpec` 项数对账报漂移）。
 * @param velocitySlot `velocity` 的 SAMPLED_IMAGE 堆槽（同为装配层领，`assembleHdrAoChain`
 *        在 RT 建好后 `heapSlot(kVelocityName)` 取）。第四刀起 pack 的 motion 从假 0 换成真
 *        MV；它的门 `velocityField` 由 `deriveVelocityField` 派生（`aa=fsr || rtgi.denoise_shape`），
 *        所以 `denoiseShape` 为真时这张图必在图里——取不到槽 = 派生/装饰/装配三者之一漂了，
 *        `assembleRtgiTrace` 在那之前已响亮 throw，本函数只在 `denoiseShape` 分支里用这个号。
 * @param gridSamplerSlot 共享 LINEAR sampler 在 sampler heap 的槽号（`rtgiGridSampler` binding 45；
 *        由 `assembleRtgiTrace` 从调用方传入，后者取 `SamplerLibrary::ensureShared()`）。
 *        与 `RtgiRestirInit` 构造期的 `ensureRtgiGridSlots`（9 枚 3D 纹理）一起烘进 shader object，
 *        供命中面环境读烘焙体场 F_k。
 * @param denoise 降噪尾可调常数的**活值**载体（`rtgi.denoise`，由 `assembleRtgiTrace` 原样透传，
 *        唯一实例在 `assembleBackEnd` 里创建并 emplace 进 `registry.ctx()`）。本函数只用它的三枚
 *        （帽子两枚 + γ），落点唯一 = `RtgiDenoiseTemporal` 构造 → 它每帧填的那个 push。
 *        🔴 与上面 `candidates` / `historyWindow` 那几枚**不同一条纪律**：那几枚的合法域判点在
 *        各自构造函数（那里还要按值做资源决定），本枚在**解析期**就拒完了（`readRtgiDenoiseBlock`，
 *        热载那条写入路径也经它），所以本函数与节点体都**不**再判一次——写第二个判点 = 两处可以
 *        各自判得不一样。
 *        🔴 **指针而非值**（2026-11-17 热载这一刀）：本函数往下传的是同一份 shared_ptr，中途
 *        一处改成"拷一份 `RtgiDenoiseTuning` 再传"= 那条尾当场退回"改档要重启"。
 */
void registerRestirProduction(ComputeRegistry& computeRegistry, DeviceContext& device,
		Resources& resources, RenderTargetCache& rtCache, SceneDataService& sceneData,
		Swapchain& swapchain, uint32_t gridSamplerSlot, const RtgiTraceSlots& slots,
		uint32_t depthSlot, uint32_t normalSlot,
		uint32_t albedoSlot, uint32_t metalroughSlot, uint32_t positionSlot,
		uint32_t velocitySlot, uint32_t candidates,
		bool spatial, uint32_t spatialSamples, float spatialRadius, uint32_t historyWindow,
		bool denoiseShape, bool denoiseSplitTail,
		std::shared_ptr<RtgiDenoiseLive> denoise,
		std::shared_ptr<RestirHistoryLive> restirWindowLive) {
	// ── 初始 reservoir：K=4 余弦候选 → Make/Combine/Finalize → 三张半分辨率 RGBA32F ──
	// 🔴 2026-11-11 起三条 pass（init/temporal/resolve）**都要**材质：target = `lum(BRDF·L·cos)`
	// 是选择权重，final 的 `BRDF·radiance·weightSum` 是出射 radiance。三处吃的是**同一对**槽
	// （本函数的 `albedoSlot` / `metalroughSlot`，装配层按契约表序 `[0]`/`[3]` 领），
	// 于是"同一帧的 fresh target 在 init 与 temporal 里逐位相同"这条前提有结构保证 ——
	// 各自 ensure 一份就是给同一张图造两个规格（`checkSpec` 项数对账报漂移的那条红线）。
	computeRegistry.add(std::make_unique<RtgiRestirInit>(device, resources, rtCache, sceneData,
		slots, depthSlot, normalSlot, albedoSlot, metalroughSlot, positionSlot, gridSamplerSlot,
		swapchain.getRenderExtent(), /*enabled=*/true, candidates),
		std::string{kRestirInitPassName});
	// ── 时域复用（第 2 段）：本帧 init 四张 + 上一帧 hist 四张 → 合并 → temporal 四张 ──
	// 它**不再**收 slots：Basic 档一根射线都不追，原先那枚 TLAS 绑定 2026-11-14 从 shader 与
	// 节点体一起删掉（接回 ray-traced bias correction 时连参数带绑定一起加回来）。
	// 它也是本臂**唯一**持有跨帧状态的节点体（四枚 generation 判换代）。
	// 窗长（`rtgi.restir_history`）在这里进节点体：它是 shader 侧那个 M 上限的**唯一来源**
	// （shader 里的 `kMaxHistoryLength` 常量已删），合法域 0..20 的判点也在那个构造函数。
	computeRegistry.add(std::make_unique<RtgiRestirTemporal>(device, resources, rtCache,
		sceneData, depthSlot, normalSlot, albedoSlot, metalroughSlot, positionSlot,
		swapchain.getRenderExtent(), /*enabled=*/true, historyWindow, restirWindowLive),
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
			sceneData, slots, depthSlot, normalSlot, albedoSlot, metalroughSlot, positionSlot,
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
		sceneData, slots, depthSlot, normalSlot, albedoSlot, metalroughSlot, positionSlot,
		swapchain.getRenderExtent(), /*enabled=*/true,
		// P1 末位 = 尾的合取（resolve 是否写 `rtgi_hitdist`）。本函数只在 `restir` 为真时被调，
		// 所以这里传 `denoiseShape` 与图侧 `restir && denoiseShape` 等价；节点体内部经 `rtgiHitDistName`
		// 换算成名字（与图侧那条输出边同一个函数）。
		// P1.5 末位 = 活值载体（命中距离米刻度，与下面 pack 传的是**同一个 shared_ptr**）。
		// P2a 的末实参 = 调用方（`assembleRtgiTrace`）**已经折好**的合取 `splitTailArm`
		// （`restir && denoise_shape && denoise_split_tail`）。本函数不再自己判一遍：
		// 与图侧 `planRtgiTrace` 的 `splitTailArm` 同形（那边由 `rtgiSplitTailArm` 折
		// `denoise_shape && denoise_split_tail`；本函数已在 restir 为真时被调，两者等价）。节点体内部经
		// `rtgiFixedVarianceName` 换算成名字，与图侧那条
		// **第四条输出边**同一个函数。
		// `splitSpecular`（首枚 bool）= 让 resolve 把 `rtgi_fixed2` 写成原始 specular 的档位；
		// 它原先只由 vendor 去噪尾（门已于 2026-11-20 删除）驱动，自研尾
		// 恒不用 ⟹ 装配层固定传 false。push 位与 shader 分支保留（layout 不承重的一侧）。
		spatial, slots.skyNee, /*splitSpecular=*/false, denoiseShape, denoiseSplitTail, denoise),
		std::string{kRestirResolvePassName});
	// ── denoise 形状去噪尾（门 `rtgi.denoise_shape`）的三条 pass ──
	// 🔴 注册条件与图侧 `appendRtgiDenoiseTail` 里插 pass 的条件**同一个合取**（本函数已在
	// restir 为真时被调，所以这里只剩 `denoiseShape` 一枚）。少注册 = `Renderer` 构造期 throw 点名
	// 缺的那条 state（响亮）；多注册 = 不红、只是白建三份 shader object（静默）——
	// 所以两边吃同一个 bool，而不是各自判（同上面 `spatial` 那条逐字同一条纪律）。
	// 🔴 **三条一起注册**（第二刀起）：漏 `rtgi_denoise_temporal` 的现场不是"没有时域复用"，而是
	// `Renderer` 构造期 throw「图里有 pass 而 ComputeRegistry 无条目」——那是响亮失败。
	// 三个类**不引用** `RtgiBake`（只借 RT 缓存的槽 + scene data 的头区）⟹ 本臂不新增生命周期红线。
	if (denoiseShape) {
		// pack 是三家里唯一要 G-buffer 的：depth + normal + metalrough + velocity 四枚采样槽
		// + sceneHeader。去噪尾从它开始。
		computeRegistry.add(std::make_unique<RtgiDenoisePack>(device, resources, rtCache, sceneData,
			depthSlot, normalSlot, metalroughSlot, velocitySlot, swapchain.getRenderExtent(),
			// P1.5：与上面 resolve 传的是**同一个** shared_ptr（ctx 里那一份）——两条命中距离
			// 消费路同档的唯一机器保证；nullptr 会被两边构造期当场拒（见各自那条 refuse）。
			denoise, /*enabled=*/true,
			// P2a 第 2 步：分通道档合取（与上面 resolve 那枚**同一个** bool，也与图侧
			// `rtgiDenoisePackPassDesc` 挂不挂 `rtgi_denoise_viewz` 那条边同一个决定）。它在这里只决定
			// "viewz 输出到底写不写"，不决定前四张的任何字节。
			denoiseSplitTail),
			std::string{kRtgiDenoisePackPassName});
		// ── 自研尾三条（temporal ×2 + unpack）──
		// temporal 只要 RT 缓存的槽（五张输入 + 四张历史 + 四张输出），不碰 G-buffer；它的 SPV
		// 里连 sceneHeader 都没有（`rtgi_denoise_temporal.comp.slang` 文件头那条）。给它 sceneData
		// **只为** CPU 侧的历史事件位集 `historyEvents()`（首帧 / resize / 相机跳切；
		// 叠加到 push 的 historyValid 上），不领任何描述符——"接了相机历史作废判据"≠"绑了 scene data"。
		// P2a 第 2 步：这两条节点体吃的档位与上面 resolve 那个是**同一个 bool**
		//   （形参 `denoiseSplitTail` = 调用方 `assembleRtgiTrace` 折好的 `splitTailArm`），
		//   也即与图侧 `appendRtgiDenoiseSelfPasses` 挂边时吃的是同一个决定：temporal 用它换
		//   矩源的名字、unpack 用它决定"重建出射"那一支与那三条读边。本函数**不再自己判**。
		computeRegistry.add(std::make_unique<RtgiDenoiseTemporal>(device, resources, rtCache,
			sceneData, swapchain.getRenderExtent(), denoise, /*enabled=*/true, denoiseSplitTail),
			std::string{kRtgiDenoiseTemporalPassName});
		// unpack 的两枚材质槽与 pack / resolve 吃的是**同一对**（契约表序 [0]/[3]），
		// 各自 ensure 一份 = 给同一张图造两个规格（`checkSpec` 那条红线）。
		computeRegistry.add(std::make_unique<RtgiDenoiseUnpack>(device, resources, rtCache,
			albedoSlot, metalroughSlot, swapchain.getRenderExtent(), /*enabled=*/true,
			denoiseSplitTail),
			std::string{kRtgiDenoiseUnpackPassName});
	}
}

/**
 * ReSTIR DI Stage 4b 的节点体登记（声明与 @throw 见 main.cppm 接口注释）。
 * 门关 / 图里没有 pass = `enabled=false` = 首行早退，不注册、不建 shader object。
 */
void assembleRtgiDi(ComputeRegistry& computeRegistry, DeviceContext& device,
	Resources& resources, RenderTargetCache& rtCache, SceneDataService& sceneData,
	Knodax::RtgiBake& rtgiBake, uint32_t depthSlot, uint32_t normalSlot, uint32_t albedoSlot,
	uint32_t metalroughSlot, uint32_t positionSlot, uint32_t diLightSlot,
	uint32_t pointEvssmSampleSlot,
	uint32_t pointEvssmSamplerSlot, vk::Extent2D renderExtent, bool pairwise,
	bool raytraced, bool enabled) {
	// 门关 / 图里没有这条 pass = 调用方传 false ⟹ 不注册（结构性零改动）。
	if (!enabled)
		return;
	// ── C2b 启动期硬失败：两个 mode 互斥 + previous ring 必须存在 ──
	// 两者都改归一化；同真时"选哪个 mode"只剩装配顺序决定，静默回落 = 画面变了而配置看着没变。
	if (pairwise && raytraced)
		throw std::runtime_error("rtgi.di_pairwise 与 rtgi.di_raytraced 互斥：两者都改 DI "
			"的 bias correction 归一化，请只开一个");
	const auto slotsAll = rtgiBake.traceSlots();
	if (!slotsAll)
		throw std::runtime_error("rtgi.di_raytraced=true 但 RtgiBake 没有 trace 槽（烘焙没跑/失败）");
	// ring 未建（dynamic_tlas=false）时两枚 previous 地址都是 0（烘焙兜底指当前 TLAS）。
	// mode 2 读到的就会是"当前几何"，与阴性对照同源 —— 直接拒启动并点名两个键。
	if (raytraced && (slotsAll->prevTlasAddress0 == 0u || slotsAll->prevTlasAddress1 == 0u))
		throw std::runtime_error("rtgi.di_raytraced=true 蕴含 rtgi.dynamic_tlas=true："
			"C2a 的 previous TLAS ring 只在后者开时建，否则没有合法的历史几何可查");
	// 历史年龄上限 = 规格 §5.1 的默认档 20。本刀不接配置（任务书给的就是这个常量）；
	// 将来要调时**只准**从这里换成配置值 —— shader 里不写默认值（否则是两份真相）。
	constexpr uint32_t kRtgiDiMaxHistoryLength = 20;
	const auto slots = rtgiBake.traceSlots();
	if (!slots)
		throw std::runtime_error(
			"rtgi.di=true 但 RtgiBake 没给出 trace 槽（TLAS）——烘焙没跑 / RtgiBake::run 失败 / "
			"buildSceneTlas 没跑三者之一；DI 不另建第二份 TLAS");
	computeRegistry.add(std::make_unique<RtgiDiInitial>(device, resources, rtCache, sceneData,
		slots->tlas, depthSlot, normalSlot, albedoSlot, metalroughSlot, positionSlot, diLightSlot,
		renderExtent, /*enabled=*/true),
		std::string{kRtgiDiInitialPassName});
	// temporal 吃 TAA 区（`prevViewProj`）与当前材质；C2b mode 2 额外吃两枚 previous TLAS
	// （两枚 AS 描述符槽来自烘焙、地址启动期固定；Basic/Pairwise 也绑合法槽但 shader 不读）。
	computeRegistry.add(std::make_unique<RtgiDiTemporal>(device, resources, rtCache, sceneData,
		depthSlot, normalSlot, albedoSlot, metalroughSlot, positionSlot, diLightSlot,
		renderExtent, kRtgiDiMaxHistoryLength, slots->prevTlas0, slots->prevTlas1, raytraced,
		/*enabled=*/true),
		std::string{kRtgiDiTemporalPassName});
	// spatial 吃当前 TLAS（C2b mode 2 的邻居面可见性）+ 自有邻居偏移表。
	computeRegistry.add(std::make_unique<RtgiDiSpatial>(device, resources, rtCache, sceneData,
		slots->tlas, depthSlot, normalSlot, albedoSlot, metalroughSlot, positionSlot, diLightSlot,
		renderExtent, pairwise, raytraced, /*enabled=*/true),
		std::string{kRtgiDiSpatialPassName});
	// final 吃 TLAS：对最终被选中的样本追**恰好一根** final visibility（论文口径，每帧无条件追，
	// 没有复用窗口 / shortcut）。
	computeRegistry.add(std::make_unique<RtgiDiFinal>(device, resources, rtCache, sceneData,
		slots->tlas, depthSlot, normalSlot, albedoSlot, metalroughSlot, positionSlot, diLightSlot,
		pointEvssmSampleSlot, pointEvssmSamplerSlot, renderExtent, /*enabled=*/true),
		std::string{kRtgiDiFinalPassName});
}

/**
 * 登记三轮 à-trous 的节点体（表 = `render_graph_model.cppm::kRtgiAtrousStages`；债-204 后只剩
 * diffuse 一路）。
 *
 * ## 为什么这是一条缝（判据 = 职责，不是"调用方又长了"）
 *
 * `assembleRtgiTrace` 的职责是「按门决定哪些支线存在、按什么顺序装配」；「一轮 à-trous 到底
 * 怎么登记」（查哪张接线表、round 从哪来、state 名取哪一格）是另一件事。两件事混住时认知
 * 复杂度当场超线（实测 20 > 15，2026-11-18 本刀），而那正是"两件事挤在一个函数里"的机器读数
 * ——拆的判据是数据流方向（这里 = 表→条目 vs 门→支线），不是行数。
 *
 * 🔴 `splitTail` 与图侧 `appendRtgiDenoiseSelfPasses` 插
 *   那三条 pass 的条件是**同一个 bool**（少注册 = `Renderer` 构造期 throw 点名缺的 state，
 *   响亮；多注册 = 白建三份 shader object，静默 —— 所以两边必须同源，不在这里再判一次门）。
 * @param splitTail 装配层折好的分通道档合取（`assembleRtgiTrace` 里那枚局部量）。
 */
void registerAtrousStages(ComputeRegistry& computeRegistry, DeviceContext& device,
	Resources& resources, RenderTargetCache& rtCache, uint32_t depthSlot, uint32_t normalSlot,
	uint32_t metalroughSlot, vk::Extent2D renderExtent, bool denoiseTail, bool splitTail,
	std::shared_ptr<RtgiDenoiseLive> denoise) {
	const auto& stages = rtgiAtrousStages();
	for (uint32_t round = 0u; round < stages.size(); ++round)
		computeRegistry.add(std::make_unique<RtgiAtrous>(device, resources, rtCache,
			depthSlot, normalSlot, metalroughSlot, renderExtent, round, /*enabled=*/true,
			denoiseTail, denoise, splitTail),
			std::string{stages[round].passName});
}

/**
 * 实时链的**全部节点体**：生产段（ReSTIR，唯一）+ 去噪尾（à-trous×3 + upsample）。
 * 所有节点体共用同一扇门（调用方给的 `rtgiBake != nullptr` = 图事实 `rtgiTraceDecorated`），
 * 少注册任何一条 = `Renderer` 构造期 throw 点名缺的 state。
 *
 * ## 生产段 = ReSTIR（门 `rtgi.realtime`，2026-12-08 legacy 臂退役）
 *
 *  `restir_init` → `restir_temporal` →（门开：`restir_spatial`）→ `restir_resolve`，
 *  在 `registerRestirProduction`；它们写共享尾读的 `rtgi_fixed` / `rtgi_fixed2`。
 *
 * ## 为什么抽成函数
 *
 * `assembleBackEnd` 的认知复杂度已压线（`resolveFsrTemporal` 头注释记的"内联加两行即超 15
 * 被 source_checks 点名"就是这条线的实录），而本段有**三条各自独立**的失败判据 + 两条槽号来源
 * ——每多一个节点体只多一行注册（名单 = 图里的 pass 名，注册表按名查）。
 *
 * ## 三条失败判据（全部硬失败，无静默回落）
 *
 *  1. `rtgiBake == nullptr` 而图里有 ReSTIR 生产段 pass —— 装配错（调用方漏传），不是配置错。
 *     判它没意义？不：这条把「图与装配的判据分家」从"Renderer 构造期 throw 一条不点 rtgi 的名"
 *     变成"这里 throw 并点名"。判据 = 图事实（编译产物里有没有这条 pass），不是配置意图。
 *  2. `bake->traceSlots()` 无值 —— 烘焙跑了但失败。这是**装配事实**的判点，回落 = 图看起来
 *     正常而 GI 来源不明。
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
 * ## 门 `rtgi.denoise_shape`（denoise 形状去噪尾）在本函数里折成 `denoiseTail` 一次
 *
 * 图侧把两枚门折成 `restir && denoiseShape` 的地方是 `appendRtgiDenoiseTail` 与
 * `appendRtgiAttachments`（两处同形）。装配侧只准有**一个**同样的折点，于是
 * `RtgiAtrous` / `RtgiUpsample` / `registerRestirProduction` 三处吃的是同一个局部量：
 * 三处各折一次 = 任一处漏 `restir` 就会让描述符指一张图而图边指另一张（VVL 报布局不符），
 * 而门关路径上它还会把两条不在图里的 pass 注册进表（不红，只是白建）。
 * 蕴含判据（`denoise_shape` 而 `restir` 关 = 拒启动）在 `computeFeatureActivation` 已拒过，
 * 本函数不重复判——但也不依赖它没漏判：折点写的是合取，不是 `rtgiDenoiseShape` 单独。
 */
void assembleRtgiTrace(ComputeRegistry& computeRegistry, DeviceContext& device,
	Resources& resources, RenderTargetCache& rtCache, SceneDataService& sceneData,
	Swapchain& swapchain, uint32_t gridSamplerSlot,
	const std::optional<std::array<uint32_t, 5>>& gbSlots,
	Knodax::RtgiBake* rtgiBake,
		uint32_t rtgiRestirCandidates, bool rtgiRestirSpatial,
		uint32_t rtgiRestirSpatialSamples, float rtgiRestirSpatialRadius,
		uint32_t rtgiRestirHistory, bool rtgiDenoiseShape,
		bool rtgiDenoiseSplitTail,
		std::shared_ptr<RtgiDenoiseLive> rtgiDenoise,
		std::shared_ptr<RestirHistoryLive> restirWindowLive) {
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
			"两种来源之一：RtgiBake::run 返回 Error（烘焙失败，看启动日志 rtgi 那几行）；"
			"buildSceneTlas 没跑（TLAS 地址为 0）。"
			"实时 trace 不另建第二份 TLAS/颜色表（那是第二个真相源），所以烘焙不在场就没法接");
	if (!gbSlots)
		throw std::runtime_error(
			"rtgi.realtime=true 但 G-buffer 槽表不在场（gbSlots 无值）——rtgi_trace 采 "
			"gbuffer_normal，而它只在 deferred 装配里领槽。装饰器的 G-buffer 契约表判据与这条"
			"对不上 = 装配接线被改过，查 gBufferSlotsAndLightEntry 的 deferredMode 分支");
	const auto depthSlot = orThrow(resources.ensureDepthSampleSlot(),
		"rtgi.realtime: 深度采样槽分配失败");
	// 🔴 去噪尾的门在本函数里**只折这一次**（= 图侧 `appendRtgiDenoiseTail` 里那个 `denoiseTail`
	// 的装配侧对应物，同一个合取）。下面三处消费它：去噪尾三条 pass 的注册、à-trous 的 `g_m1`、
	// upsample 的 `g_diffuse`。逐字理由见函数头那条「折成 denoiseTail 一次」。
	const bool denoiseTail = rtgiDenoiseShape;
	// 🔴 P2a 分通道档的合取：与图侧 `planRtgiTrace` 里的 `splitTailArm` **同形**（那边
	// 由 `rtgiSplitTailArm` 折 `denoise_shape && denoise_split_tail`，本行的 `denoiseTail` 已含 restir）。
	// 两枚都只喂 `rtgiFixedVarianceName` 一个换算，判据本体不住在这里。
	const bool splitTailArm = denoiseTail && rtgiDenoiseSplitTail;
	// 去噪 pack 的第四张全分辨率输入 velocity：槽由 `assembleHdrAoChain` 领（它在
	// `assembleRtgiTrace` 之前跑），这里按名取号、**不** ensure（第二份规格）。门是
	// `deriveVelocityField` 派生的 `aa=fsr || rtgi.denoise_shape`，走到 `denoiseTail` 时后者必真 ⟹
	// 槽必在；取不到 = 派生 / 图装饰 / 装配三者之一漂了，响亮 throw 而不是烘 0 号槽
	// （0 号槽恰好是别的图时 VVL 不响、motion 只是全错）。
	uint32_t velocitySlot = 0u;
	if (denoiseTail) {
		const auto slot = rtCache.heapSlot(std::string{kVelocityName});
		if (!slot)
			throw std::runtime_error(
				"rtgi.denoise_shape=true 但 velocity RT 采样槽不在场——三条来源之一："
				"deriveVelocityField 没把 rtgi.denoise_shape 纳入（aa=off 时不会有速度场）、"
				"velocity 的 plan 没落图、assembleHdrAoChain 没领槽；pack 的 motion 通道"
				"会读到未初始化描述符");
		velocitySlot = *slot;
	}
	// 🔴 生产段 + 去噪尾全部节点体、**同一个门**（调用方给的 `rtgiBake != nullptr` = 图事实
	// rtgiTraceDecorated）。少注册一条 = `Renderer` 构造期 throw 点名缺的那条 state（那条核对
	// 是 compute pass 档第一刀立的），所以这里不存在"接了一半"的静默形态。
	// ⚠ 这里**不抄 pass 条数**（原来写的"六条 / 五类"随生产段条数可变就已经是错的数）：
	// 名单的唯一主人是图，核对方式是注册表按名查、缺即 throw。
	// 顺序不敏感（注册表按 state 名查），但按图里的先后写，读起来不用回头查图。
	// ── 生产段：ReSTIR（唯一，门 `rtgi.realtime` 已在调用方保证）──
	// 🔴 注册集合必须与图里**实际插了哪些 pass** 逐条对齐：少注册 = `Renderer` 构造期 throw
	// 点名缺的那条 state（compute pass 档第一刀立的核对）；多注册不会红，只是白建 shader object。
	// 🔴 `(*gbSlots)[3]` = `gbuffer_metalrough`（**契约表序**：albedo/normal/position/metalrough/
	// emissive，见 `kGBufferAttachments`）。下标写在这里与上面 `[0]`/`[1]` 同一条已知残余：
	// 契约表改序会静默指错通道（债-118 那个洞的又一处，今天没有机器判据，只有这条注释 +
	// `tests/test_render_graph.cppm` 的按名断言兜着）。
	registerRestirProduction(computeRegistry, device, resources, rtCache, sceneData, swapchain,
		gridSamplerSlot, *slots, depthSlot, (*gbSlots)[1], (*gbSlots)[0], (*gbSlots)[3],
		(*gbSlots)[2], velocitySlot, rtgiRestirCandidates, rtgiRestirSpatial,
		rtgiRestirSpatialSamples,
		rtgiRestirSpatialRadius, rtgiRestirHistory, denoiseTail, splitTailArm, rtgiDenoise,
		restirWindowLive);
	// ── 去噪：à-trous 多轮（同一个类多个实例，round = 表的行号）──
	// 🔴 轮数与每轮的 state 名/接线全部来自 `render_graph.cppm` 的 `kRtgiAtrousStages`——本处
	// **不再抄第二份名字数组或 3 这个数**（加一轮只改表 + 词表；漏词表 = 编译期 static_assert 红）。
	// 注册序不敏感（注册表按 state 名查），按表序写。少注册任何一条 = `Renderer` 构造期 throw
	// 点名缺的那条 state（同上面两条的核对，不存在"接了一半"）。
	// 🔴 末尾那个 `denoiseTail` 与图侧给三轮挂的那条 m1 输入边**同一个局部量**：它决定 `g_m1` 绑
	// `rtgi_fixed` 还是 `rtgi_denoise_accum`（temporal 的输出，第二刀起），两处不同源 = 描述符指一张
	// 图而 barrier 按另一张转。
	// 🔴 三轮注册收进 `registerAtrousStages`（表 = `kRtgiAtrousStages`），本函数只留"这条支线
	//   在不在"这一个决定（拆的判据与逐字理由见那个函数）。
	// 🔴 2026-11-19 噪点批：多传 `(*gbSlots)[3]` = `gbuffer_metalrough`（契约表序，装配层已经在
	//   `registerRestirProduction` 那里吃过同一枚；这里**不**另 ensure，同一条"第二份规格 =
	//   `checkSpec` 报漂移"的纪律）。门关/legacy 档它也被映射但不被读（门在 push 位上）。
	registerAtrousStages(computeRegistry, device, resources, rtCache, depthSlot,
		(*gbSlots)[1], (*gbSlots)[3], swapchain.getRenderExtent(), denoiseTail, splitTailArm,
		rtgiDenoise);
	// ── 全分辨率联合双边上采样（§6 刀 7）：一条 pass，消费者 binding 52 指它写的
	// `rtgi_diffuse_full`。少注册 = `Renderer` 构造期 throw 点名缺的 state（同上一条核对）。
	// 🔴 `denoiseTail` 同上：它决定 `g_diffuse` 绑 `rtgi_diffuse` 还是 `rtgi_denoise_diffuse`。
	computeRegistry.add(std::make_unique<RtgiUpsample>(device, resources, rtCache,
		depthSlot, (*gbSlots)[1], (*gbSlots)[3], swapchain.getRenderExtent(), /*enabled=*/true,
		denoiseTail, splitTailArm),
		std::string{kRtgiUpsamplePassName});
}

/**
 * ReSTIR DI Stage 4b 节点体登记的入口（从 assembleBackEnd 抽出；判据见文件头）。
 * 与实时 GI 链**独立**：它只要求启动期烘焙的 TLAS（由调用方的 `diBake` 指针体现），
 * 门关 = 整段不进 = 注册表里那些条目缺席，而图里也没有那几条 pass（装饰器同吃图事实）
 * ⟹ 执行器构造期那条「图里有 compute pass 而表里无条目即 throw」的核对不会误红。
 */
void registerDiChain(ComputeRegistry& computeRegistry, DeviceContext& device,
	Resources& resources, RenderTargetCache& rtCache, SceneDataService& sceneData,
	Swapchain& swapchain, SamplerLibrary& samplers, RtgiBake* diBake,
	const std::optional<std::array<uint32_t, 5>>& gbSlots, bool diDecorated,
	bool rtgiDiPairwise, bool rtgiDiRaytraced) {
	if (diDecorated) {
		if (!diBake || !gbSlots)
			throw std::runtime_error(
				"rtgi.di=true 但 DI 装配缺依赖：TLAS 烘焙指针或 G-buffer 槽表不在场——"
				"装饰器已通过（deferred 图），因此这是装配接线漂移");
		const uint32_t diDepthSlot = orThrow(resources.ensureDepthSampleSlot(),
			"rtgi.di: 深度采样槽分配失败");
		const uint32_t diLights = resources.diLightSlot();
		if (diLights == 0xFFFFFFFFu)  // = Resources::kNoDiLightSlot（未分配 = 装配漏了 ensureDiLightSlot）
			throw std::runtime_error(
				"rtgi.di=true 但 DI 灯 buffer 槽未领取——assembleBackEnd 的 ensureDiLightSlot 被绕过");
		// I2 Phase 3c：策略变体（rt_ssp/evssm/hybrid）的 SPV 声明 EVSSM 采样面 ⟹ 这里也要有合法槽
		//（off/rt 传 0：原版 SPV 不声明它们，构造也不读）。与 gBufferSlotsAndLightEntry 的领槽
		// 幂等（同一档位谓词）；rt_ssp 不采样 EVSSM，但吃同一份策略 SPV。
		uint32_t pointEvssmSampleSlot = 0;
		uint32_t pointEvssmSamplerSlot = 0;
		if (pointShadowPolicyRuntimeActive(activeShadowFormPlan().pointShadows)) {
			pointEvssmSampleSlot = orThrow(resources.ensurePointEvssmSampleSlot(),
				"rtgi.di: 点光 EVSSM 矩图槽发号失败");
			pointEvssmSamplerSlot = samplers.ensureMaterialClamp();
		}
		assembleRtgiDi(computeRegistry, device, resources, rtCache, sceneData, *diBake,
			diDepthSlot, (*gbSlots)[1], (*gbSlots)[0], (*gbSlots)[3], (*gbSlots)[2], diLights,
			pointEvssmSampleSlot, pointEvssmSamplerSlot,
			swapchain.getRenderExtent(), rtgiDiPairwise, rtgiDiRaytraced, /*enabled=*/true);
	}
}

}  // namespace Knodax
