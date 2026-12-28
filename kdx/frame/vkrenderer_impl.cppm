module;
#include <vulkan/vulkan.h>  // VK_* 宏/C 函数（kdxvk 不含宏；C 头解析 ~0.4s）
#include <vk_mem_alloc.h>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/glm.hpp>
#include <ranges>
#include <fmt/format.h>
module vk_renderer:impl;

import vk_renderer;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import kdxstd;
import kdxvk;
import kdxlogger;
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

namespace Knodax {

namespace {

/** 名字表 → "a / b / c"（错误消息用）。 */
template <class Names>
std::string joinNames(const Names& names) {
	std::string out;
	for (const auto n : names) {
		if (!out.empty())
			out += " / ";
		out += n;
	}
	return out;
}

/** 段名词表 → "opaque / transparent / shadow*"（前缀档带 *）。 */
std::string drawSourceList() {
	std::string out;
	for (const auto& p : kAllDrawSources) {
		if (!out.empty())
			out += " / ";
		out += p.name;
		if (p.match == RgDrawSourceMatch::prefix)
			out += '*';  // 前缀档：标出 "shadow" 承 shadow0 / shadow1 / ...
	}
	return out;
}

/** drawLight 分支：state 必在 fullscreenPass 档（同时是 registry 固定条目名）。 */
void validateFullscreenPassState(const RgPassPlan& pass, const ShaderRegistry& registry) {
	// S4.5：`state` 是基础 RenderState；`entryState`（可空）是条目变体名。
	const std::string_view entry =
		pass.entryState.empty() ? std::string_view{pass.state} : std::string_view{pass.entryState};
	if (isFullscreenPassState(pass.state) && registry.pipelineIndex(entry).has_value())
		return;
	throw std::runtime_error(fmt::format(
		"Renderer: render graph fullscreen pass '{}' has state '{}' / entry '{}' (expected state "
		"one of: {}, and a registered fullscreen entry)", pass.name, pass.state, entry,
		joinNames(kFullscreenPassStates)));
}

/** compute 分支：state 词表 = kComputePassStates（条目在场由 ctor 另核，不同轴）。 */
void validateComputePassState(const RgPassPlan& pass) {
	if (isComputePassState(pass.state))
		return;
	throw std::runtime_error(fmt::format(
		"Renderer: render graph compute pass '{}' has state '{}' (expected one of: {})",
		pass.name, pass.state, joinNames(kComputePassStates)));
}

/** graphics 分支：state 词表 = graphicsPass 档（= GraphicsRegistry 条目名 = StateKit 状态名）。 */
void validateGraphicsPassState(const RgPassPlan& pass) {
	if (isGraphicsPassState(pass.state))
		return;
	throw std::runtime_error(fmt::format(
		"Renderer: render graph graphics pass '{}' has state '{}' (expected one of: {})",
		pass.name, pass.state, joinNames(kGraphicsPassStates)));
}

/** drawMesh 分支：state 在 meshPass 档、drawSource 在段名词表。 */
void validateDrawMeshPass(const RgPassPlan& pass) {
	if (!isMeshPassState(pass.state))
		throw std::runtime_error(fmt::format(
			"Renderer: render graph pass '{}' has unknown state '{}' (expected one of: {})",
			pass.name, pass.state, joinNames(kMeshPassStates)));
	if (!isKnownDrawSource(pass.drawSource))
		throw std::runtime_error(fmt::format(
			"Renderer: render graph pass '{}' has unknown drawSource '{}' (expected one of: {})",
			pass.name, pass.drawSource, drawSourceList()));
}

}  // namespace

/**
 * 执行器可解析性校验（Phase 6，构造期 fail-fast——录制期零图错误）：
 * 图必须恰好引用 swapchain/depth 各一次；draw pass 的 state/drawSource 名字可解析；
 * blit pass 必须两端齐（compileRenderGraph 已保证拓扑，此处防绕过）；
 * drawLight pass 的 state 必在 fullscreenPass 档；compute pass 的 state 必在
 * kComputePassStates 档（compute pass 档第一刀；条目是否在场由 ctor 另核，不同轴）。
 * @param graph 编译渲染图（Renderer 构造入参）
 * @note 任一违例抛 runtime_error（"Renderer: …" 前缀，带 pass 名/实际值定位）
 */
void validateRenderGraphForExecutor(const Knodax::CompiledRenderGraph& graph,
	const Knodax::ShaderRegistry& registry) {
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
	// drawLight → fullscreenPass 档、graphics → graphicsPass 档。分档不可并成一张扁平表：
	// 并集会让 kind 与 state 串味的 pass（如 drawLight 配 "opaque"）通过校验，而 drawLight
	// 分支随后按 state 名去 registry 取预建全屏条目 → 放行 = 更深处崩溃或静默不画。
	// 段名判 isKnownDrawSource；未知段名若不拦，segmentSpan 兜底分支返回 transparent 段
	// = 静默多画一遍透明体。
	// 单 pass 可解析性校验（五形态：blit 两端齐 / drawLight / compute / graphics / drawMesh）。
	// 每档的判据本体在文件内的自由函数里（见上方 anonymous namespace），lambda 只做分派：
	// 分支一多认知复杂度就顶线，而 assist 的阈值不是"压行数"能解决的。
	auto validatePass = [&](const RgPassPlan& pass) {
		switch (pass.kind) {
		case RgPassKind::blit:
			if (!pass.blitSource || !pass.blitTarget)
				fail(fmt::format("blit pass '{}' missing source/target resolution", pass.name));
			return;
		case RgPassKind::drawLight:
			return validateFullscreenPassState(pass, registry);
		case RgPassKind::compute:
			return validateComputePassState(pass);
		case RgPassKind::graphics:
			return validateGraphicsPassState(pass);
		case RgPassKind::drawMesh:
			return validateDrawMeshPass(pass);
		}
	};
	for (const auto& pass : graph.passes)
		validatePass(pass);
}

/**
 * S4.5：把基础 fullscreen state + 注册表里已建出的变体 state 填进条目下标表。
 * 变体名单来自 ShaderRegistry 自己（建条目时记下），Renderer 不 import scene 的资源表。
 */
void fillFullscreenPipelineIndex(std::map<std::string, uint32_t>& out,
	const Knodax::ShaderRegistry& registry) {
	for (const auto name : kFullscreenPassStates)
		if (auto idx = registry.pipelineIndex(name))
			out.emplace(std::string{name}, *idx);
	for (const auto& name : registry.fullscreenStateNames())
		if (auto idx = registry.pipelineIndex(name))
			out.emplace(name, *idx);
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
				"pipeline entry (main must build it: addLightEntry / addRtaoEntry / "
				"addTonemapEntry, per state)", gap.state);
	case GraphEntryGapKind::computeEntry:
		return recompile
			? fmt::format("dynamic graph: 新图含 compute pass (state '{}') 但 compute 注册表无对应条目",
				gap.state)
			: fmt::format(
				"Renderer: render graph has compute pass (state '{}') but no matching entry "
				"in the compute registry (the owning module must register a ComputePassBody "
				"under that state name before Renderer construction — see kdx/"
				"compute_registry.cppm)", gap.state);
	case GraphEntryGapKind::bodyOwnedDispatch:
		return recompile
			? fmt::format("dynamic graph: 新图含 bodyOwned compute pass (state '{}') 但注册 body "
				"未声明 ownsDispatch()==true", gap.state)
			: fmt::format(
				"Renderer: compute pass (state '{}') is bodyOwned but its registered "
				"ComputePassBody does not override ownsDispatch()==true (graph/body contract "
				"mismatch — the body must own its dispatch and buffer/AS barriers)", gap.state);
	case GraphEntryGapKind::graphicsEntry:
		return recompile
			? fmt::format("dynamic graph: 新图含 graphics pass (state '{}') 但 graphics 注册表无对应条目",
				gap.state)
			: fmt::format(
				"Renderer: render graph has graphics pass (state '{}') but no matching entry "
				"in the graphics registry (the owning module must register a GraphicsPassBody "
				"under that state name before Renderer construction — see kdx/"
				"graphics_registry.cppm)", gap.state);
	}
	return {};  // 不可达（穷尽），消 -Wreturn-type
}

/**
 * findMissingGraphEntry 定义（接口注释见 vkrenderer.cppm）：drawLight 查
 * fullscreenPipelineIdx（构造期从 ShaderRegistry 按词表名取齐），compute 查 ComputeRegistry
 * 并核档位能力（bodyOwned 的 body 必须 ownsDispatch()==true，与执行器共用 bodyOwnsDispatchFor）。
 * 返回**首条**缺口即停（报错现场点名一条就够归因）。
 */
std::optional<Renderer::GraphEntryGap> Renderer::missingEntryForPass(
	const RgPassPlan& p) const {
	if (p.kind == RgPassKind::drawLight) {
		const std::string& entry = p.entryState.empty() ? p.state : p.entryState;
		if (!fullscreenPipelineIdx.contains(entry))
			return GraphEntryGap{.kind = GraphEntryGapKind::drawLightEntry, .state = entry};
		return std::nullopt;
	}
	if (p.kind == RgPassKind::compute) {
		auto* body = computeRegistry.find(p.state);
		if (body == nullptr)
			return GraphEntryGap{.kind = GraphEntryGapKind::computeEntry, .state = p.state};
		if (!bodyOwnsDispatchFor(p, *body))
			return GraphEntryGap{.kind = GraphEntryGapKind::bodyOwnedDispatch, .state = p.state};
	}
	if (p.kind == RgPassKind::graphics) {
		if (graphicsRegistry.find(p.state) == nullptr)
			return GraphEntryGap{.kind = GraphEntryGapKind::graphicsEntry, .state = p.state};
	}
	return std::nullopt;
}

std::optional<Renderer::GraphEntryGap> Renderer::findMissingGraphEntry(
	const std::vector<RgPassPlan>& passes) const {
	for (const auto& p : passes)
		if (auto gap = missingEntryForPass(p))
			return gap;
	return std::nullopt;
}


// Renderer 重成员函数定义（2026-09-02 编译提速 A 方案）：ctor/drawFrame/重建路径/
// 同步对象/staging 全部移入本 partition implementation unit——接口 TU
// （vkrenderer.cppm）只留类声明，200+ 成员函数体的 AST 不再序列化进 BMI；
// 本单元是叶子（无人 import），编译完全并行、不上关键路径。
// 各函数语义/步骤注释随体迁自 vkrenderer.cppm。

Renderer::Renderer(Knodax::DeviceContext& vkDevice, Knodax::Swapchain& vkSwapchain, Knodax::Resources& vkResources,
		Knodax::SceneDataService& sceneData, Knodax::Environment& env, Knodax::RenderTargetCache& rtCache,
		Knodax::ShaderRegistry& shaderRegistry, Knodax::ComputeRegistry& computeRegistry,
		Knodax::GraphicsRegistry& graphicsRegistry, Knodax::IzbService& izbService,
		Knodax::OffGraphSync& offGraphSync,
		Knodax::CompiledRenderGraph renderGraph,
		Knodax::RgGraphDesc graphDesc,
		Knodax::GpuCull* vkGpuCull, Knodax::DgcCommands* vkDgc, Knodax::DgcStaticCommands* vkDgcStatic,
		bool fsrEnabled, bool fsrTemporal, Knodax::RgHighlightPlan highlightPlan,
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
	  graphicsRegistry(graphicsRegistry),
	  izbService(izbService),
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
		validateRenderGraphForExecutor(this->renderGraph, shaderRegistry);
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
			auto logger = KDXLogger::getInstance();
			if (logger) logger->warn("RenderGraph: {}", warning);
		}
		// descriptor heap 的 GPU 端地址，每帧传给 vkCmdBindResourceHeapEXT
		heapAddress = vkResources.getDescriptorHeap().getGpuAddress();
		// 四段状态值构造已迁 StateKit（Phase 10 批次 0 手术 1，语义注释随迁 state_kit.cppm）
		// Phase 8 ①泛化：逐词表名（"light"/"tonemap"）从 registry 取固定全屏管线下标；
		// 图含对应 state 的 drawLight pass 而条目缺失 = 配置错误（main 须先建条目）
		fillFullscreenPipelineIndex(fullscreenPipelineIdx, shaderRegistry);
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
	if (auto* lg = KDXLogger::getInstance())
		lg->error("DynamicGraph: 安全点重编译失败（本帧继续用旧图，脏位保留下帧重试）：{}",
			err.describe());
}

/** 编译图的附件名序列（结转与 slot 核对的键；不存第二份真相源，每次现取）。 */
std::vector<std::string> graphAttachmentNames(const Knodax::CompiledRenderGraph& g) {
	std::vector<std::string> names;
	names.reserve(g.attachments.size());
	for (const auto& a : g.attachments)
		names.push_back(a.name);
	return names;
}

/**
 * commit 路径的**第④道检查**：调用方给的 desc 与编译图必须同源（同一份图的两侧表示）。
 * 附件按 slot、pass 按执行序逐个同名；任一侧多/少/错位都是装配错，零成员改动地退回。
 * recompile 路径不需要它——那张图就是 desc 编出来的，不存在「两份图」。
 */
std::optional<Error> checkDescGraphNames(const RgGraphDesc& desc,
	const Knodax::CompiledRenderGraph& graph) {
	if (desc.attachments.size() != graph.attachments.size())
		return Error{ErrorCode::RenderGraphInvalid,
			fmt::format("renderer commit: desc 附件数 {} != 编译图 {}（不是同一份图）",
				desc.attachments.size(), graph.attachments.size())};
	for (size_t i = 0; i < desc.attachments.size(); ++i)
		if (desc.attachments[i].name != graph.attachments[i].name)
			return Error{ErrorCode::RenderGraphInvalid,
				fmt::format("renderer commit: desc 附件[{}]='{}' != 编译图 '{}'（slot 漂移）",
					i, desc.attachments[i].name, graph.attachments[i].name)};
	if (desc.passes.size() != graph.passes.size())
		return Error{ErrorCode::RenderGraphInvalid,
			fmt::format("renderer commit: desc pass 数 {} != 编译图 {}（不是同一份图）",
				desc.passes.size(), graph.passes.size())};
	for (size_t i = 0; i < desc.passes.size(); ++i)
		if (desc.passes[i].name != graph.passes[i].name)
			return Error{ErrorCode::RenderGraphInvalid,
				fmt::format("renderer commit: desc pass[{}]='{}' != 编译图 '{}'（执行序漂移）",
					i, desc.passes[i].name, graph.passes[i].name)};
	return std::nullopt;
}
}  // namespace

// 换图的可失败半笔（契约见接口）。三道检查与旧的 recompileGraphIfNeeded 逐条同口径，
// 只是不再就地改成员：任何一步失败都把旧图/旧表/旧相位原样留给调用方。
std::expected<Renderer::GraphSwapPlan, Error> Renderer::planGraphSwap(
	Knodax::CompiledRenderGraph fresh) const {
	GraphSwapPlan plan;
	plan.oldNames = graphAttachmentNames(renderGraph);
	auto oldLayouts = attachmentLayouts;  // 结转源取**副本**：失败路径旧表原样
	auto oldGens = rtGenerations;
	// ① slot 稳定核对（「附件只准追加在末尾」的机器守卫）：每个旧名在新图里必须还在
	// 同一 slot。中段插入 = FrameCapturer 的 swapchain slot / PickingService 的
	// object_id slot（构造期缓存）读错附件，且**不会有任何报错**——所以在这里炸。
	for (size_t s = 0; s < plan.oldNames.size(); ++s) {
		const auto it = std::ranges::find(fresh.attachments, plan.oldNames[s],
			[](const RgCompiledAttachment& a) { return a.name; });
		const size_t newSlot = static_cast<size_t>(it - fresh.attachments.begin());
		if (it == fresh.attachments.end() || newSlot != s)
			return std::unexpected(Error{ErrorCode::RenderGraphInvalid,
				fmt::format("dynamic graph: 附件 '{}' 的 slot 从 {} 变成 {}（附件只准追加在末尾——"
				            "FrameCapturer/PickingService 构造期缓存 slot，中段插入不可接受）",
					plan.oldNames[s], s, it == fresh.attachments.end() ? ~size_t{0} : newSlot)});
	}
	// ② 相位表对**新图**重建（申报与图不一致 = Error，旧图原样）。
	// 🔴 吃在册表的**在场投影**而不是静态申报表（B2-5）：pass 被撤掉之后，挂在它上面的申报
	// 已经跟着撤回，拿全量表建表会报「命中 0 个 pass」——那是把「事务没做全」伪装成「装配错」。
	const auto activeWorks = offGraphWorks.activeDecls();
	auto schedule = OffGraphSchedule::build(activeWorks, fresh.passes);
	if (!schedule)
		return std::unexpected(std::move(schedule).error());
	// ③ 条目在场 / 能力核对（与 ctor 同判据函数；新图引入任一缺口都是装配错）。
	if (auto gap = findMissingGraphEntry(fresh.passes); gap)
		return std::unexpected(Error{ErrorCode::RenderGraphInvalid,
			entryGapMessage(*gap, true)});
	// —— 从这里起不再有任何可失败步骤 ——
	plan.newNames = graphAttachmentNames(fresh);
	plan.oldLayouts = std::move(oldLayouts);
	plan.oldGens = std::move(oldGens);
	plan.schedule = std::move(*schedule);
	plan.graph = std::move(fresh);
	return plan;
}

// 换图的不可失败半笔（契约见接口）。🔴 结转不是重置：同名保旧值（重置 = 下帧首条 barrier
// 拿 Undefined 当 oldLayout 转一个有内容的图）；新名拿默认值（新 RT 首帧布局本就 Undefined）。
void Renderer::applyGraphSwap(GraphSwapPlan&& plan) {
	renderGraph = std::move(plan.graph);
	attachmentLayouts = carryOverPerSlot(plan.oldNames, plan.oldLayouts, plan.newNames,
		vk::ImageLayout::eUndefined);
	rtGenerations = carryOverPerSlot(plan.oldNames, plan.oldGens, plan.newNames, uint64_t{0});
	offGraph = std::move(plan.schedule);
}

// S5b-2 commit 的唯一写者入口（契约见接口）：④ 同源核对 → ①②③ plan → 不可失败 apply。
std::expected<void, Error> Renderer::commitGraph(Knodax::RgGraphDesc desc,
	Knodax::CompiledRenderGraph graph) {
	if (auto mismatch = checkDescGraphNames(desc, graph); mismatch)
		return std::unexpected(std::move(*mismatch));
	auto plan = planGraphSwap(std::move(graph));
	if (!plan)
		return std::unexpected(std::move(plan.error()));
	// 到这里已经没有可失败步骤：声明面追上执行面（不置脏、不重编译）。
	this->graph.replaceDesc(std::move(desc));
	applyGraphSwap(std::move(*plan));
	return {};
}

// B2-4③′（D5 第一刀）：安全点重编译。时序契约 = 调用点在 beginFrame（围栏）之后、
// gpuProfilerFrameBegin（第一条录制）之前；OffGraphSchedule 相位表随新图重建后
// drawFrame 才继续。与 commitGraph 共用 plan/apply：一条检查路径，不是两份。
void Renderer::recompileGraphIfNeeded() {
	if (!graph.isDirty())
		return;
	// ① 重编译（失败 = 脏位保留、旧图旧表原样，下帧安全点重试）
	auto fresh = graph.recompile();
	if (!fresh) {
		reportRecompileFailure(fresh.error());
		return;
	}
	auto plan = planGraphSwap(std::move(*fresh));
	if (!plan) {
		reportRecompileFailure(plan.error());
		return;
	}
	applyGraphSwap(std::move(*plan));
}

namespace {
/** pass 开关失败出声（B2-5；与 `reportRecompileFailure` 同口径：本帧旧图、不留半态）。 */
void reportPassToggleFailure(std::string_view passName, const Error& err) {
	if (auto* lg = KDXLogger::getInstance())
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
	// 两条路的申报单同出装配期那份 `RgHighlightPlan`（T9b 起由 compileFeatures 的 highlight
	// plan 派生，运行期与启动期字节同源）。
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
	if (auto* lg = KDXLogger::getInstance())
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

}  // namespace Knodax
