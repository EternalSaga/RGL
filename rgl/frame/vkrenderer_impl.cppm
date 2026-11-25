module;
#include <vulkan/vulkan.h>  // VK_* 宏/C 函数（rlvk 不含宏；C 头解析 ~0.4s）
#include <vk_mem_alloc.h>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/glm.hpp>
#include <ranges>
#include <fmt/format.h>
module vk_renderer:impl;

import vk_renderer;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import rlstd;
import rlvk;
import rllogger;
import vkerror;
import vk_device;
import vk_swapchain;
import vk_resources;
import scene_data;  // kSceneData* 布局常量 + SceneDataService（架构债务续账步骤 1）
import render_target_cache;  // RenderTargetCache/RtAttachment（架构债务续账步骤 2）
import scene_forward_types_generated;  // 前向头 SceneLight（C API 反射生成，替换原 LightDataGpu）
import shader_registry;
import shader;
import state_kit;
import gpu_cull;
import frame_capture;
import cull_driver;
import frame_session;
import gpu_profiler;  // Phase 9.2：GPU 时间戳钩子（读回归并进 9.1 同报告 gpu 轨）
import profiler;      // 批 9.5：writeSceneStaging 的 drawFrame 子段 zone
import diagnostics;
import vulkan_utils;
import VmaRaii;
import frame_draw_list;  // segmentSpan（段名 → draw 序列）
import pass_vocabulary;  // 词表单一真相源：kMeshPassStates / kFullscreenPassStates / kAllDrawSources
import model_types_generated;
import lights_types_generated;
import material_types_generated;  // DrawArgs（GPU culling 对账经 objectIndex 映射 CPU draw）
import features;
import render_graph;
import compute_registry;  // S4b-3a：bodyOwnsDispatchFor（构造期 bodyOwned 契约核对的单一判据）
import offgraph_contract;  // S4a：RgOffGraphWorkDecl（Renderer 构造参数）
import dynamic_render_graph;  // B2-4③′：DynamicRenderGraph / carryOverPerSlot（recompileGraphIfNeeded）

namespace RGL {

/**
 * 执行器可解析性校验（Phase 6，构造期 fail-fast——录制期零图错误）：
 * 图必须恰好引用 swapchain/depth 各一次；draw pass 的 state/drawSource 名字可解析；
 * blit pass 必须两端齐（compileRenderGraph 已保证拓扑，此处防绕过）；
 * drawLight pass 的 state 必在 fullscreenPass 档；compute pass 的 state 必在
 * kComputePassStates 档（compute pass 档第一刀；条目是否在场由 ctor 另核，不同轴）。
 * @param graph 编译渲染图（Renderer 构造入参）
 * @note 任一违例抛 runtime_error（"Renderer: …" 前缀，带 pass 名/实际值定位）
 */
void validateRenderGraphForExecutor(const RGL::CompiledRenderGraph& graph) {
	auto fail = [](std::string msg) { throw std::runtime_error("Renderer: " + msg); };
	if (graph.passes.empty())
		fail("render graph has no passes");
	uint32_t swapchainRefs = 0, depthRefs = 0;
	for (const auto& att : graph.attachments) {
		if (att.kind == RgAttachmentKind::swapchain) ++swapchainRefs;
		if (att.kind == RgAttachmentKind::depth) ++depthRefs;
	}
	if (swapchainRefs != 1)
		fail(fmt::format("render graph must reference exactly one swapchain attachment (got {})",
			swapchainRefs));
	if (depthRefs != 1)
		fail(fmt::format("render graph must reference exactly one depth attachment (got {})",
			depthRefs));
	// 词表 = 叶子模块 **pass_vocabulary**（单一真相源；本文件此前手抄过一份与
	// isKnownDrawSource 同义的本地 lambda，也自持一份 kKnownStates 字面量——两份真相
	// 并列，改一处漏一处）。state 名按 pass.kind **分档**判：drawMesh → meshPass 档、
	// drawLight → fullscreenPass 档。分档不可并成一张扁平表：并集会让 kind 与 state
	// 串味的 pass（如 drawLight 配 "opaque"）通过校验，而 drawLight 分支随后按 state 名
	// 去 registry 取预建全屏条目 → 放行 = 更深处崩溃或静默不画。
	// izb_mask 属 internal 档（图外硬编码录制路径直接 stateFor），两档都不认它。
	// 段名判 isKnownDrawSource；未知段名若不拦，segmentSpan 兜底分支返回 transparent 段
	// = 静默多画一遍透明体。
	auto listNames = [](const auto& names) {
		std::string out;
		for (const auto n : names) {
			if (!out.empty())
				out += " / ";
			out += n;
		}
		return out;
	};
	auto listSources = [] {
		std::string out;
		for (const auto& p : kAllDrawSources) {
			if (!out.empty())
				out += " / ";
			out += p.name;
			if (p.match == RgDrawSourceMatch::prefix)
				out += '*';  // 前缀档：标出 "shadow" 承 shadow0 / shadow1 / ...
		}
		return out;
	};
	// 单 pass 可解析性校验（三形态：blit 两端齐 / drawLight state 在词表 / draw state+
	// drawSource 名字表）。手术 6：提为 lambda 降宿主认知复杂度——fail 经捕获共用；
	// continue → return（lambda 内提前结束本 pass 校验语义等价）。
	auto validatePass = [&](const RgPassPlan& pass) {
		if (pass.kind == RgPassKind::blit) {
			if (!pass.blitSource || !pass.blitTarget)
				fail(fmt::format("blit pass '{}' missing source/target resolution", pass.name));
			return;
		}
		// Phase 7 D1 / Phase 8 ①泛化：drawLight = 固定全屏 draw（无 drawSource/段），
		// state 必在 fullscreenPass 档（同时是 registry 固定条目名）
		if (pass.kind == RgPassKind::drawLight) {
			if (!isFullscreenPassState(pass.state))
				fail(fmt::format(
					"render graph fullscreen pass '{}' has state '{}' (expected one of: {})",
					pass.name, pass.state, listNames(kFullscreenPassStates)));
			return;
		}
		// compute pass 档第一刀：state 词表 = kComputePassStates（**独立于 StateKit 那张表**，
		// 分表理由见 pass_vocabulary 注释块）。条目在场与否由 ctor / recompileGraphIfNeeded
		// 对着 ComputeRegistry 核对（本函数只认词表——两问不同轴：词表答「这一档将来认什么
		// 名」，注册表答「现在有没有人把节点体装上」）。
		if (pass.kind == RgPassKind::compute) {
			if (!isComputePassState(pass.state))
				fail(fmt::format(
					"render graph compute pass '{}' has state '{}' (expected one of: {})",
					pass.name, pass.state, listNames(kComputePassStates)));
			return;
		}
		// Phase 10 批 10.5/10.7：picking（id pass）/ highlight（高亮 pass）——两者都是
		// 克隆条目重放，StateKit 各有对应动态状态段；成员清单见 kMeshPassStates
		if (!isMeshPassState(pass.state))
			fail(fmt::format("render graph pass '{}' has unknown state '{}' (expected one of: {})",
				pass.name, pass.state, listNames(kMeshPassStates)));
		if (!isKnownDrawSource(pass.drawSource))
			fail(fmt::format(
				"render graph pass '{}' has unknown drawSource '{}' (expected one of: {})",
				pass.name, pass.drawSource, listSources()));
	};
	for (const auto& pass : graph.passes)
		validatePass(pass);
}

/**
 * 构造期 / 安全点重编译共用的「图与条目错配」消息（按 kind 穷尽分派、无 default）。
 * 两处前缀不同（Renderer / dynamic graph），用参数区分；旧两档正文逐字不动，新增 bodyOwned
 * 档消息点名 state 与 ownsDispatch() 契约。
 */
std::string Renderer::entryGapMessage(const GraphEntryGap& gap, bool recompile) {
	switch (gap.kind) {
	case GraphEntryGapKind::drawLightEntry:
		return recompile
			? fmt::format("dynamic graph: 新图含 drawLight pass (state '{}') 但管线表无对应条目",
				gap.state)
			: fmt::format(
				"Renderer: render graph has drawLight pass (state '{}') but no matching "
				"pipeline entry (main must build it: addLightEntry / addAoEntry / "
				"addTonemapEntry, per state)", gap.state);
	case GraphEntryGapKind::computeEntry:
		return recompile
			? fmt::format("dynamic graph: 新图含 compute pass (state '{}') 但 compute 注册表无对应条目",
				gap.state)
			: fmt::format(
				"Renderer: render graph has compute pass (state '{}') but no matching entry "
				"in the compute registry (the owning module must register a ComputePassBody "
				"under that state name before Renderer construction — see rgl/"
				"compute_registry.cppm)", gap.state);
	case GraphEntryGapKind::bodyOwnedDispatch:
		return recompile
			? fmt::format("dynamic graph: 新图含 bodyOwned compute pass (state '{}') 但注册 body "
				"未声明 ownsDispatch()==true", gap.state)
			: fmt::format(
				"Renderer: compute pass (state '{}') is bodyOwned but its registered "
				"ComputePassBody does not override ownsDispatch()==true (graph/body contract "
				"mismatch — the body must own its dispatch and buffer/AS barriers)", gap.state);
	}
	return {};  // 不可达（穷尽），消 -Wreturn-type
}

/**
 * findMissingGraphEntry 定义（接口注释见 vkrenderer.cppm）：drawLight 查
 * fullscreenPipelineIdx（构造期从 ShaderRegistry 按词表名取齐），compute 查 ComputeRegistry
 * 并核档位能力（bodyOwned 的 body 必须 ownsDispatch()==true，与执行器共用 bodyOwnsDispatchFor）。
 * 返回**首条**缺口即停（报错现场点名一条就够归因）。
 */
std::optional<Renderer::GraphEntryGap> Renderer::findMissingGraphEntry(
	const std::vector<RgPassPlan>& passes) const {
	for (const auto& p : passes) {
		if (p.kind == RgPassKind::drawLight && !fullscreenPipelineIdx.contains(p.state))
			return GraphEntryGap{.kind = GraphEntryGapKind::drawLightEntry, .state = p.state};
		if (p.kind == RgPassKind::compute) {
			auto* body = computeRegistry.find(p.state);
			if (body == nullptr)
				return GraphEntryGap{.kind = GraphEntryGapKind::computeEntry, .state = p.state};
			if (!bodyOwnsDispatchFor(p, *body))
				return GraphEntryGap{.kind = GraphEntryGapKind::bodyOwnedDispatch, .state = p.state};
		}
	}
	return std::nullopt;
}


// Renderer 重成员函数定义（2026-09-02 编译提速 A 方案）：ctor/drawFrame/重建路径/
// 同步对象/staging 全部移入本 partition implementation unit——接口 TU
// （vkrenderer.cppm）只留类声明，200+ 成员函数体的 AST 不再序列化进 BMI；
// 本单元是叶子（无人 import），编译完全并行、不上关键路径。
// 各函数语义/步骤注释随体迁自 vkrenderer.cppm。

Renderer::Renderer(RGL::DeviceContext& vkDevice, RGL::Swapchain& vkSwapchain, RGL::Resources& vkResources,
		RGL::SceneDataService& sceneData, RGL::Environment& env, RGL::RenderTargetCache& rtCache,
		RGL::ShaderRegistry& shaderRegistry, RGL::ComputeRegistry& computeRegistry,
		RGL::OffGraphSync& offGraphSync,
		RGL::CompiledRenderGraph renderGraph,
		RGL::RgGraphDesc graphDesc,
		RGL::GpuCull* vkGpuCull, RGL::DgcCommands* vkDgc, RGL::DgcStaticCommands* vkDgcStatic,
		bool fsrEnabled, bool fsrTemporal, RGL::RgHighlightPlan highlightPlan,
		std::vector<RgOffGraphWorkDecl> featureOffGraphWork, bool rtgiDi,
		bool velocityObjectMotion)
	: // B2-5：图外工作在册表 = **引擎-owned 一项 + 特性目录四项**合并申报表（规范序）的
	  // 运行期投影；此刻全部在场，pass 级开关会在安全点撤掉挂在被撤 pass 上的那些。
	  // ⚠ 排最前不是随手：成员**声明序**里 offGraphWorks 在 vkDevice 之前（-Werror=reorder-ctor
	  // 逐字管这件事）；要改这里的顺序，得先挪 vkrenderer.cppm 里的声明。
	  offGraphWorks(offGraphWorkDecls(featureOffGraphWork)),
	  // 本成员从值改成引用（所有权在 `RenderBackEnd::sync`，理由见声明处注释）。
	  // 初始化位置按**声明序**排在 offGraphWorks 之后、vkDevice 之前（-Werror=reorder-ctor 逐字管）。
	  offGraphSync(offGraphSync),
	  vkDevice(vkDevice),
	  swapchain(&vkSwapchain),
	  resources(&vkResources),
	  sceneData(&sceneData),
	  env(&env),
	  rtCache(&rtCache),
	  registry(shaderRegistry),
	  computeRegistry(computeRegistry),
	  renderGraph(std::move(renderGraph)),
	  // B2-4③′：desc move 进派生件（首编译已在 main 完成并校验，这里不重复编译）
	  graph(std::move(graphDesc)),
	  // culling 帧编舞（手术 3）：④c 提交时序 + opaque 段三路（IES/静态 DGC/重放）+ 对账
	  // 全迁 CullDriver，构造期即分配 cull CB（inactive = 不分配，行为中性与摘出前一致）。
	  // 末位实参 = 图外同步发射账：offGraphSync 声明在 cullDriver **之前**（vkrenderer.cppm）
	  // ⟹ 此刻已构造完，传引用安全（B1b 第三刀：cull 的 8 条边由它物化 + 对账）
	  cullDriver(vkDevice, vkGpuCull, vkDgc, vkDgcStatic, FrameSession::kFramesInFlight,
		offGraphSync),
	  attachmentLayouts(this->renderGraph.attachments.size(), vk::ImageLayout::eUndefined),
	  // RT generation 跨帧快照（批 12.6 T4）：初值 0 = 「还没见过任何 RT」，首帧 ensure 后
	  // 记下真实 generation，此后只在重建（+1）那一次才重置布局追踪
	  rtGenerations(this->renderGraph.attachments.size(), 0),
	  // 帧内捕获器（手术 2）：持资源层 + 编译图引用，构造期自图定位 swapchain slot
	  capturer(vkResources, rtCache, this->renderGraph),
	  // edS3 能力门 + 四段状态值（Phase 10 批次 0 手术 1：状态表迁 StateKit，
	  // transparent/light 的差异值语义注释随迁 state_kit.cppm ctor；skybox 随刀②.2 删除）
	  // 双条件门（12.3d 就范于 issue_history 声明）：eds3 && depth_clip_enable base，
	  // 缺 base 时动态调 vkCmdSetDepthClipEnableEXT 违 VUID-07451（见 features.cppm）
	  stateKit(depthClipDynamicSupported(vkDevice.getOptionalFeatures()),
		conservativeModeDynamicSupported(vkDevice.getOptionalFeatures())),
	  // 帧生命周期会话（手术 4）：四套同步对象 + 每帧命令缓冲 + swapchain/depth 重建，
	  // 构造期即建（原 createSyncObjects/allocateCommandBuffers 移入其 ctor）
	  session(vkDevice, vkSwapchain, vkResources, diagnostics().noPresent,
		diagnostics().gpuFrameOverlap),
	  graphicsCommandPool(vkDevice.getGraphicsCommandPool()) {
		// 批 14.5：FSR 门。在体内赋值而非初始化列表——成员声明序在 graphicsCommandPool
		// 之后，塞进列表要赌顺序（-Werror=reorder），体内赋值零风险且只此一次。
		this->fsrEnabled = fsrEnabled;
		this->fsrTemporal = fsrTemporal;
		this->rtgiDi = rtgiDi;
		// 批 14.5：FSR 在**构造期**建，不像 izb/evssm 那样首帧懒构造——tonemap 的色输入
		// 槽号是启动期烘进管线条目的，「槽已烘进条目却还没人写描述符」的窗口必须为零。
		if (fsrEnabled)
			initFsr();
		validateRenderGraphForExecutor(this->renderGraph);
		registerHighlightRecipe(highlightPlan);
		// 批次 B1：图外工作申报面对着**编译图**解析成相位表。失败即 throw（同下面
		// drawLight 缺管线条目的口径：图与模块的错配没有「运行期才知道」的理由——图构造完
		// 就不再变）。项数与 kOffGraphWorkCount 不符也在这里抓：那意味着申报表加了项而
		// 帧末门位数组没跟上，放着不管 = 新增的图外工作静默不参与对账。
		const auto activeWorks = offGraphWorks.activeDecls();
		if (auto schedule = OffGraphSchedule::build(activeWorks, this->renderGraph.passes);
			schedule) {
			this->offGraph = std::move(*schedule);
			if (offGraph.workCount() != kOffGraphWorkCount)
				throw std::runtime_error(fmt::format(
					"Renderer: off-graph work table has {} entries but kOffGraphWorkCount is {}"
					" (offGraphWorkDecls and the frame-end gate rules must stay in lockstep)",
					offGraph.workCount(), kOffGraphWorkCount));
		}
		else
			throw std::runtime_error(fmt::format(
				"Renderer: off-graph work contract rejected: {}", schedule.error().describe()));
		for (const auto& warning : this->renderGraph.warnings) {
			auto logger = RLLogger::getInstance();
			if (logger) logger->warn("RenderGraph: {}", warning);
		}
		// descriptor heap 的 GPU 端地址，每帧传给 vkCmdBindResourceHeapEXT
		heapAddress = vkResources.getDescriptorHeap().getGpuAddress();
		// 四段状态值构造已迁 StateKit（Phase 10 批次 0 手术 1，语义注释随迁 state_kit.cppm）
		// Phase 8 ①泛化：逐词表名（"light"/"tonemap"）从 registry 取固定全屏管线下标；
		// 图含对应 state 的 drawLight pass 而条目缺失 = 配置错误（main 须先建条目）
		for (const auto name : kFullscreenPassStates)
			if (auto idx = shaderRegistry.pipelineIndex(name))
				fullscreenPipelineIdx.emplace(std::string{name}, *idx);
		// 图里有 pass 而条目缺席 / 能力不匹配 = 装配错（drawLight 缺管线条目 / compute 缺
		// ComputeEntry / bodyOwned 的 body 不 own dispatch）——判据函数同款口径：「图与模块
		// 的错配没有『运行期才知道』的理由」。出厂图无 compute pass ⟹ compute 半边恒空转
		// = 逐位不变；rtgi_trace 的 ComputeEntry 随下一刀落地，在那之前用它 = 这里 throw
		// 点名 state（pass_vocabulary 词表注释同口径）。
		if (auto gap = findMissingGraphEntry(this->renderGraph.passes); gap)
			throw std::runtime_error(entryGapMessage(*gap, false));
		// D 批（债-35 ②）：裸指针门必须在 createSceneStaging **之前**立好——staging ring 的分配
		// 读这枚指针。非空 ⟺ 装配层已在 velocity.object_motion 门开时领了历史 buffer 的槽。
		velocityHistory = velocityObjectMotion ? &vkResources : nullptr;
		createSceneStaging(vkResources);  // 同步对象/命令缓冲已随手术 4 迁 FrameSession ctor
	}
// （captureBpp / Renderer::ensureCaptureStaging 已随手术 2 迁 frame_capture_impl.cppm）

namespace {
/** 安全点重编译失败出声（B2-4③′；失败形态 = 编程错，本帧继续用旧图、脏位保留下帧重试）。 */
void reportRecompileFailure(const Error& err) {
	if (auto* lg = RLLogger::getInstance())
		lg->error("DynamicGraph: 安全点重编译失败（本帧继续用旧图，脏位保留下帧重试）：{}",
			err.describe());
}
}  // namespace

// B2-4③′（D5 第一刀）：安全点重编译。时序契约 = 调用点在 beginFrame（围栏）之后、
// gpuProfilerFrameBegin（第一条录制）之前；OffGraphSchedule 相位表随新图重建后
// drawFrame 才继续（offGraph.beginFrame 在重编译之后调，相位从新表起算）。
// 🔴 「全部可失败步骤先跑完才换图」是原子的来源：换图之后任何一步再失败都会留下
// 「新图 + 旧相位表」的半态——那是录制期才炸的形态，比不重编译坏得多。
void Renderer::recompileGraphIfNeeded() {
	if (!graph.isDirty())
		return;
	// 编译图的附件名序列（结转与 slot 核对的键；不存第二份真相源，每次现取）
	const auto namesOf = [](const RGL::CompiledRenderGraph& g) {
		std::vector<std::string> names;
		names.reserve(g.attachments.size());
		for (const auto& a : g.attachments)
			names.push_back(a.name);
		return names;
	};
	const std::vector<std::string> oldNames = namesOf(renderGraph);
	auto oldLayouts = attachmentLayouts;  // 结转源取**副本**：失败路径旧表原样
	auto oldGens = rtGenerations;
	// ① 重编译（失败 = 脏位保留、旧图旧表原样，下帧安全点重试）
	auto fresh = graph.recompile();
	if (!fresh) {
		reportRecompileFailure(fresh.error());
		return;
	}
	// ② slot 稳定核对（「附件只准追加在末尾」的机器守卫）：每个旧名在新图里必须还在
	// 同一 slot。中段插入 = FrameCapturer 的 swapchain slot / PickingService 的
	// object_id slot（构造期缓存）读错附件，且**不会有任何报错**——所以在这里炸。
	for (size_t s = 0; s < oldNames.size(); ++s) {
		const auto it = std::ranges::find(fresh->attachments, oldNames[s],
			[](const RgCompiledAttachment& a) { return a.name; });
		const size_t newSlot = static_cast<size_t>(it - fresh->attachments.begin());
		if (it == fresh->attachments.end() || newSlot != s) {
			reportRecompileFailure(Error{ErrorCode::RenderGraphInvalid,
				fmt::format("dynamic graph: 附件 '{}' 的 slot 从 {} 变成 {}（附件只准追加在末尾——"
				            "FrameCapturer/PickingService 构造期缓存 slot，中段插入不可接受）",
					oldNames[s], s, it == fresh->attachments.end() ? ~size_t{0} : newSlot)});
			return;
		}
	}
	// ③ 相位表对**新图**重建（申报与图不一致 = Error，旧图原样）。
	// 🔴 吃在册表的**在场投影**而不是静态申报表（B2-5）：pass 被撤掉之后，挂在它上面的申报
	// 已经跟着撤回，拿全量表建表会报「命中 0 个 pass」——那是把「事务没做全」伪装成「装配错」。
	// 而重建本身（2+2i 按新序重算）就是「相位表随插拔重推」的落点：highlight 插在 light 之前
	// ⇒ light 下标 +1 ⇒ IZB / EVSSM 的申报相位跟着 +2。
	const auto activeWorks = offGraphWorks.activeDecls();
	auto schedule = OffGraphSchedule::build(activeWorks, fresh->passes);
	if (!schedule) {
		reportRecompileFailure(schedule.error());
		return;
	}
	// ④ 条目在场 / 能力核对（与 ctor 同判据函数：drawLight 缺管线条目 / compute 缺 ComputeEntry /
	// bodyOwned 的 body 不 own dispatch；新图引入任一缺口都是装配错——**不许**换出一张
	// 「有节点没节点体 / 节点体接不住 dispatch」的新图，旧图原样、脏位保留下帧重试）。
	if (auto gap = findMissingGraphEntry(fresh->passes); gap) {
		reportRecompileFailure(Error{ErrorCode::RenderGraphInvalid,
			entryGapMessage(*gap, true)});
		return;
	}
	// —— 从这里起不再有任何可失败步骤：换图 + 按名结转 + 换相位表 ——
	renderGraph = std::move(*fresh);
	// 🔴 结转不是重置：同名保旧值（重置 = 下帧首条 barrier 拿 Undefined 当 oldLayout
	// 转一个有内容的图）；新名拿默认值（新 RT 首帧布局本来就是 Undefined）。
	const std::vector<std::string> newNames = namesOf(renderGraph);
	attachmentLayouts = carryOverPerSlot(oldNames, oldLayouts, newNames,
		vk::ImageLayout::eUndefined);
	rtGenerations = carryOverPerSlot(oldNames, oldGens, newNames, uint64_t{0});
	offGraph = std::move(*schedule);
}

namespace {
/** pass 开关失败出声（B2-5；与 `reportRecompileFailure` 同口径：本帧旧图、不留半态）。 */
void reportPassToggleFailure(std::string_view passName, const Error& err) {
	if (auto* lg = RLLogger::getInstance())
		lg->error("PassToggle: pass '{}' 开关事务失败（本帧继续用旧图）：{}", passName,
			err.describe());
}
}  // namespace

/**
 * B2-5：把 highlight 的装饰申报单登记进动态图。
 *
 * **图里有它**才 `adoptPass`（启动期装饰落过图 = 登记成可撤回）；**没有**（门关档）就只留
 * 配方，收到 on 时按它首插。判据用「图里有没有」而不是再加一个 bool 标志：那正是事实本身，
 * 多一个标志就多一份会漂的真相源。
 */
void Renderer::registerHighlightRecipe(const RgHighlightPlan& highlightPlan) {
	if (!highlightPlan.applicable)
		return;
	if (graph.hasPass(highlightPlan.decl.pass.name)) {
		if (auto r = graph.adoptPass(highlightPlan.decl); !r)
			throw std::runtime_error(fmt::format(
				"Renderer: 启动期 highlight 装饰无法登记为动态 pass：{}", r.error().describe()));
	}
	passRecipes.push_back(highlightPlan.decl);
}

/** 复合事务的撤出半笔（时序契约：锚点必须在 **pass 还在场**时解析）。 */
std::expected<void, Error> Renderer::withdrawPassTransaction(std::string_view passName) {
	// ① 挂在它上面的图外申报先撤（对着**旧编译图**解析锚点）
	if (auto withdrawn = offGraphWorks.withdrawAnchoredTo(renderGraph.passes, passName); !withdrawn)
		return std::unexpected(std::move(withdrawn).error());
	// ② pass 本体离场（试编译 fail-fast 在 graph 里）
	if (auto r = graph.withdrawPass(passName); !r) {
		// 反向补偿：申报恢复原状，整笔事务不留半态（半态 = 图里 pass 还在而申报没了
		// = 帧末「门关必须零命令」查不到它，静默旁路）。补偿本身不可失败（名字一定在册），
		// 但**不许**因此丢掉返回值——真出错时它是最难查的那一条。
		if (auto back = offGraphWorks.redeclareAnchoredTo(passName); !back)
			reportPassToggleFailure(passName, back.error());
		return std::unexpected(std::move(r).error());
	}
	return {};
}

/** 复合事务的进场半笔。 */
std::expected<void, Error> Renderer::restorePassTransaction(std::string_view passName) {
	// 已在册（曾撤回过 / 装配期 adopt 过）→ 重插**在册那份**；不在册 → 用装配期登记的配方首插。
	// 两条路的申报单同出 `planHighlightDecoration` 一个纯函数，字节同源。
	if (graph.isDynamic(passName)) {
		if (auto r = graph.redeclarePass(passName); !r)
			return r;
	}
	else {
		const auto recipe = std::ranges::find_if(passRecipes,
			[&](const RgPassDeclaration& d) { return d.pass.name == passName; });
		if (recipe == passRecipes.end())
			return std::unexpected(Error { ErrorCode::RenderGraphInvalid,
				fmt::format("pass '{}' 既不在册也没有装配期登记的申报单"
				            "（装配层没把它登记成可开关的 pass，RPC 拒得明确）",
				            passName) });
		if (auto r = graph.declarePass(*recipe); !r)
			return r;
	}
	// 挂在它上面的申报跟着恢复（不可失败：当初就是按这个名字撤的；仍不丢返回值）
	if (auto back = offGraphWorks.redeclareAnchoredTo(passName); !back)
		return std::unexpected(std::move(back).error());
	return {};
}

// B2-5 复合事务（时序契约 = 与 recompileGraphIfNeeded 同一个安全点，且**在它之前**：
// 图在这里变，紧随其后的重编译才吃得到新 desc）。三件事的顺序是刻意的：
//   ① 图外申报的锚点必须在 **pass 还在场**时解析（撤掉之后再问「它排第几」问不出来）；
//   ② pass 本体进出是可失败步骤，失败要能把 ① 撤掉的申报**反向补偿**回去；
//   ③ 门位与相位表都是派生件，不在这里动（前者帧末现求，后者由重编译重建）。
void Renderer::applyPassToggles() {
	if (!pendingPassToggle)
		return;
	const std::string passName = pendingPassToggle->passName;
	const bool wantOn = pendingPassToggle->on;
	pendingPassToggle.reset();  // 先摘单：失败也不重放（重放 = 每帧刷同一条 error）
	if (wantOn == graph.hasPass(passName))
		return;  // 幂等：意图已满足（重复收单，或别的请求已经把它带到位）
	// 幂等空转**不写**结果格（能力观测批 4）：探针要的是「事务执行了吗、成没成」，
	// 空转没有事务可报——写了反而让探针把「别人的事务」或「上一帧的陈旧格」读成自己的。
	auto transaction = wantOn ? restorePassTransaction(passName)
	                          : withdrawPassTransaction(passName);
	pendingPassToggleOutcome = PassToggleOutcome {
		.passName = passName, .success = transaction.has_value(),
		.error = transaction ? std::string {} : transaction.error().describe() };
	if (!transaction) {
		reportPassToggleFailure(passName, transaction.error());
		return;
	}
	if (auto* lg = RLLogger::getInstance())
		lg->info("PassToggle: pass '{}' → {}（desc pass 数 = {}，脏位 = {}，下个安全点重编译）",
			passName, wantOn ? "on（插回）" : "off（撤回）", graph.desc().passes.size(),
			graph.isDirty());
}

Renderer::GraphStatus Renderer::graphStatus() const {
	GraphStatus status;
	// ⚠ 本段的 pass 名单读的是 **desc()（声明）**，不是编译产物——既有契约（graph 段五字段
	// 语义不变）。能力观测批 1（git:docs/archive/能力观测_plan.md §1.1）实测两者今天逐条相等
	// （compileRenderGraph 对 pass 1:1 保序；出厂 / ssr / taa / fsr 四档实机全等），但
	// 「恰好相等」不代表来源正确：脏窗口内（申报后、重编译前，或重编译失败重试期间）两者
	// 会分歧。要问「这一帧实际在画什么」读 /state 的 **capabilities** 段（来源 = 编译产物）。
	status.passCount = static_cast<uint32_t>(graph.desc().passes.size());
	status.dynamicPasses = graph.dynamicPassNames();
	status.recompiles = graph.recompileCount();
	status.lastRecompileNs = graph.lastRecompileNs();
	status.presentPasses.reserve(graph.desc().passes.size());
	for (const auto& pass : graph.desc().passes)
		status.presentPasses.push_back(pass.name);
	return status;
}

// （createSyncObjects / allocateCommandBuffers 已随手术 4 迁 frame_session_impl.cppm）

}  // namespace RGL
