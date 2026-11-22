module;
#include <fmt/format.h>
module render_graph:impl;

import render_graph;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import rlstd;
import rlvk;
import vkerror;
import vulkan_utils;  // createImageBarrier（物化用）
import pass_vocabulary;  // kDeferredLightState
import :usage;  // usageInfo / isWriteUsage / isReadUsage + 四个 kind 谓词（兄弟分区，B2-3 拆出）
import :compute;  // precheckComputePass / validateStorageUsageMatch（兄弟分区，compute pass 档第一刀拆出）

namespace RGL {

// compileRenderGraph 实现（接口只留类型与声明；2026-09-11 Phase 8 批次 ①拆债：
// 内建图描述 + renderGraphSelfCheck 迁 render_graph_builtin.cppm，compileRenderGraph
// 按步骤拆 registerAttachments/precheckPass/planPassUses/advanceCursors 四 helper，
// 各 <120 行——函数 >120 与嵌套 >5 阈值双消）。
// 算法：①名字解析与去重 ②逐 pass 预检（角色合法、引用解析、同 pass 读写冲突）
// ③布局链推导 = 每 attachment 一个"上次 usage"游标，跨 pass 生成 RgBarrierPlan
// ④storeOp 完整性（后续还被使用的写必须 store）⑤帧末 present 转换。

namespace {

/** 统一错误构造：ErrorCode::RenderGraphInvalid + message。 */
Error rgError(std::string message) {
	return Error{ErrorCode::RenderGraphInvalid, std::move(message)};
}

/** 单个 slot 的帧内游标状态（compile 跨 pass 推进，驱动 barrier 推导与校验）。 */
struct SlotState {
	std::optional<RgUsage> lastUse;  // 帧内上次 usage；nullopt = 本帧尚未被引用
	bool everWritten = false;        // 本帧是否已有写（读角色前置校验；跨帧历史复用留后续）
	uint32_t useCount = 0;
	uint32_t lastWritePass = kRgNoAttachment;  // 最后一条"写"所在 pass（store 完整性检查）
};

/** RgLoadOp → vk::AttachmentLoadOp（clear→eClear，load→eLoad）。 */
vk::AttachmentLoadOp toVkLoad(RgLoadOp op) {
	return op == RgLoadOp::clear ? vk::AttachmentLoadOp::eClear : vk::AttachmentLoadOp::eLoad;
}
/** RgStoreOp → vk::AttachmentStoreOp（store→eStore，dontCare→eDontCare）。 */
vk::AttachmentStoreOp toVkStore(RgStoreOp op) {
	return op == RgStoreOp::store ? vk::AttachmentStoreOp::eStore : vk::AttachmentStoreOp::eDontCare;
}

/** 本 pass 引用了某 attachment 几次（角色重复检查）：outputs+inputs 合计。 */
uint32_t countRole(const RgPassDesc& pass, const std::string& name) {
	uint32_t n = 0;
	for (const auto& att : pass.outputs)
		if (att.attachment == name) ++n;
	for (const auto& att : pass.inputs)
		if (att.attachment == name) ++n;
	return n;
}

/** 编译共享状态：attachment 注册表 + 游标（compileRenderGraph 栈上构造，helper 间传递）。 */
struct CompileCtx {
	CompiledRenderGraph graph;
	std::map<std::string, RgAttachmentSlot> nameToSlot;
	std::vector<SlotState> slots;
	uint32_t swapchainCount = 0;

	/** attachment 名 → slot（未注册 = kRgNoAttachment，调用方报错定位）。 */
	RgAttachmentSlot resolve(const std::string& name) const {
		auto it = nameToSlot.find(name);
		return it == nameToSlot.end() ? kRgNoAttachment : it->second;
	}
};

/**
 * ① 附件格式按 kind 校验：**两表分立**——offscreen 查颜色词表、depthOffscreen 查深度词表
 * （不合并的原因见 render_graph.cppm::isKnownDepthRgFormat 注释）；swapchain/depth 的格式
 * 由执行器固定，只认 "inherit"。@return 失败带定位 Error
 */
std::expected<void, Error> validateAttachmentFormat(const RgAttachmentDesc& att) {
	if (att.kind == RgAttachmentKind::offscreen) {
		if (!isKnownRgFormat(att.format))
			return std::unexpected(rgError(fmt::format(
				"render graph: attachment '{}' has unknown format '{}'", att.name, att.format)));
		return {};
	}
	if (att.kind == RgAttachmentKind::depthOffscreen) {
		if (!isKnownDepthRgFormat(att.format))
			return std::unexpected(rgError(fmt::format(
				"render graph: depth attachment '{}' needs a depth format "
				"(d32_sfloat / d16_unorm), got '{}'",
				att.name, att.format)));
		return {};
	}
	if (att.format != "inherit")
		return std::unexpected(rgError(fmt::format(
			"render graph: {} attachment '{}' must use format 'inherit' (got '{}')",
			kindName(att.kind), att.name, att.format)));
	return {};
}

/**
 * ① 独立 extent 按 kind 校验：只对图属 RT（offscreen / depthOffscreen）开放——swapchain
 * 尺寸由 surface 定、主深度图随 swapchain 重建（Resources 持有），给它们填尺寸 = 声明一个
 * 执行器不会遵守的意图。@return 失败带定位 Error
 */
std::expected<void, Error> validateAttachmentExtent(const RgAttachmentDesc& att) {
	if (isRtBackedKind(att.kind) || (att.extent[0] == 0u && att.extent[1] == 0u))
		return {};
	return std::unexpected(rgError(fmt::format(
		"render graph: {} attachment '{}' must leave extent {{0,0}} (follows swapchain)",
		kindName(att.kind), att.name)));
}

/**
 * ① 跟随缩放档（extentScale，批 15.3 子步 B）按 kind 与区间校验：只对图属**颜色** RT
 * （offscreen）开放——depthOffscreen 走静态 extent（阴影图与窗口解耦是本字段的反面），
 * swapchain/depth 同 extent 那条纪律。区间 = (0,1]：>1 = RT 大于渲染网格（无消费者、白占
 * 显存），≤0 的负值会被 scaleRtExtent 静默读成「跟随」= 笔误吞掉。
 * @return 失败带定位 Error
 */
std::expected<void, Error> validateAttachmentExtentScale(const RgAttachmentDesc& att) {
	if (att.extentScale == 0.0f)
		return {};
	if (att.kind != RgAttachmentKind::offscreen)
		return std::unexpected(rgError(fmt::format(
			"render graph: extentScale is only allowed on offscreen attachments, but '{}' is {}",
			att.name, kindName(att.kind))));
	if (!(att.extentScale > 0.0f && att.extentScale <= 1.0f))
		return std::unexpected(rgError(fmt::format(
			"render graph: attachment '{}' extentScale must be in (0,1], got {}",
			att.name, att.extentScale)));
	return {};
}

/** ① 历史附件按 kind 校验：跨帧历史只对图属颜色 RT（offscreen）开放——swapchain/depth
 *  内容由执行器按帧重建（present 后缓冲未定义、深度图每帧 clear），"上一帧内容"这个
 *  概念对它们不成立；depthOffscreen（阴影图）同理每帧整幅 clear。@return 失败带定位 Error */
std::expected<void, Error> validateAttachmentHistory(const RgAttachmentDesc& att) {
	if (!att.history)
		return {};
	if (att.kind != RgAttachmentKind::offscreen)
		return std::unexpected(rgError(fmt::format(
			"render_graph: history=true requires kind=offscreen, but attachment '{}' is {}",
			att.name, kindName(att.kind))));
	return {};
}

/**
 * ① storage image 输出按 kind 与格式校验（compute pass 档第二刀）：只对图属颜色 RT
 * （offscreen）开放——swapchain/depth 的资源由执行器/Resources 持有，加 STORAGE usage 是
 * 声明一个不会兑现的意图；depthOffscreen 走阴影图路径，同样不开放。
 *
 * 另要求**具名格式**（不许 "inherit"）：storage image 的格式必须支持 STORAGE usage，而
 * "inherit" = 后缓冲格式（常见 B8G8R8A8_SRGB，是否支持 STORAGE 随驱动/格式而异）——让
 * 调用点显式写出格式，比在运行期让 `vkCreateImageView` 报错可归因。
 * @return 失败带定位 Error
 */
std::expected<void, Error> validateAttachmentStorageImage(const RgAttachmentDesc& att) {
	if (!att.storageImage)
		return {};
	if (att.kind != RgAttachmentKind::offscreen)
		return std::unexpected(rgError(fmt::format(
			"render graph: storageImage=true requires kind=offscreen, but attachment '{}' is {}",
			att.name, kindName(att.kind))));
	if (att.format == "inherit")
		return std::unexpected(rgError(fmt::format(
			"render graph: storageImage attachment '{}' must declare an explicit format (storage "
			"image usage depends on the format; 'inherit' is the swapchain format and may not "
			"support STORAGE)", att.name)));
	return {};
}

/**
 * ① **buffer 档的按名注册对账**（批次 B2-3 本体的拒绝面，落点就在附件级校验链上）。
 *
 * 🔴 为什么落 `registerAttachment` 而不是 `precheckPass`：本判据问的是"这个**资源**能不能被
 * 声明成附件"，与任何 pass 无关。`precheckPass` 是 pass 级、根本不查 kind 词表，落在那里的话
 * "声明了一个非法附件但还没有 pass 引用它"就逃过了（`docs/compute_调研.md` §6 D1 第 4 条点名
 * 的就是这个落点）。
 *
 * 判据是**双向规则**的一条边：buffer 附件名必须在 C++ 注册表里。未注册即拒 ⟹ scene data
 * staging / heap host-write / pushData / 信号量 / fence 那五类一律声明不出来，不需要黑名单。
 * @return 失败带定位 Error（消息点名注册表与注册入口）
 */
std::expected<void, Error> validateAttachmentBufferName(const RgAttachmentDesc& att) {
	if (att.kind != RgAttachmentKind::buffer)
		return {};  // 非 buffer 档与注册表无关
	if (!isBufferAttachmentRegistered(att.name))
		return std::unexpected(rgError(fmt::format(
			"render graph: buffer attachment '{}' is not registered in the C++ buffer registry "
			"(register it with registerBufferAttachment before compiling the graph; the registry is "
			"the only place a buffer's byte size may come from — see rgl/render_graph_buffers.cppm)",
			att.name)));
	// B2-4③′ 拒绝面扩展：注册字节必须 **>0**。0 字节 = 资源还没建就来声明附件（或尺寸公式
	// 算漏了），编译期即拒——图对 buffer 档的全部产物就是校验，校验吃 0 等于没校验。
	// 重编译日志（DynamicRenderGraph::recompile）逐名打印这里的注册字节，机器可观测。
	if (const auto bytes = bufferAttachmentBytes(att.name); !bytes || *bytes == 0)
		return std::unexpected(rgError(fmt::format(
			"render graph: buffer attachment '{}' is registered with {} bytes — a buffer "
			"attachment whose byte size is unknown or zero means the owning module registered "
			"before its resource existed (register the real size from registerBufferAttachment; "
			"the >0 check is the rejection face added by B2-4③′)",
			att.name, bytes ? "0" : "no")));
	return {};
}

/** ① 单 attachment 校验与落图：空名 / 重名 / swapchain 计数 / 格式（validateAttachmentFormat）/ 尺寸（validateAttachmentExtent）/ 缩放（validateAttachmentExtentScale）/ 历史（validateAttachmentHistory）/ buffer 注册（validateAttachmentBufferName）→ 名字→slot + 图记录 + 游标。@return 失败带定位 Error */
std::expected<void, Error> registerAttachment(const RgAttachmentDesc& att, CompileCtx& ctx) {
	if (att.name.empty())
		return std::unexpected(rgError("render_graph: attachment with empty name"));
	if (auto [it, ok] = ctx.nameToSlot.emplace(att.name,
		    static_cast<RgAttachmentSlot>(ctx.slots.size()));
		!ok)
		return std::unexpected(
			rgError(fmt::format("render_graph: duplicate attachment name '{}'", att.name)));
	if (att.kind == RgAttachmentKind::swapchain && ++ctx.swapchainCount > 1)
		return std::unexpected(rgError("render_graph: more than one swapchain attachment"));
	if (auto r = validateAttachmentFormat(att); !r)
		return std::unexpected(std::move(r).error());
	if (auto r = validateAttachmentExtent(att); !r)
		return std::unexpected(std::move(r).error());
	if (auto r = validateAttachmentExtentScale(att); !r)
		return std::unexpected(std::move(r).error());
	if (auto r = validateAttachmentHistory(att); !r)
		return std::unexpected(std::move(r).error());
	if (auto r = validateAttachmentStorageImage(att); !r)
		return std::unexpected(std::move(r).error());
	if (auto r = validateAttachmentBufferName(att); !r)
		return std::unexpected(std::move(r).error());
	ctx.graph.attachments.push_back(RgCompiledAttachment{
		.name = att.name,
		.kind = att.kind,
		.format = att.format,
		.extent = att.extent,  // 独立 RT 尺寸透传（执行器装配消费；非图属 RT 恒 {0,0}）
		.extentScale = att.extentScale,  // 跟随缩放档透传（批 15.3B；非图属 RT 恒 0）
		.aspect = aspectOf(att.kind),
		// 帧首丢弃规则见 frameStartDiscards（穷尽 switch 谓词，理由写在那儿）
		.frameStartDiscard = frameStartDiscards(att.kind),
		.history = att.history,  // 跨帧历史（planBarrier 帧首 src 提档的依据）
		.storageImage = att.storageImage,  // compute 输出（执行器 RT 装配走 STORAGE 规格）
	});
	ctx.slots.emplace_back();
	return {};
}

/** ① attachment 注册总入口：逐个交 registerAttachment（校验 + 落图），任一失败即中断（保首个报错顺序）。 */
std::expected<void, Error> registerAttachments(const RgGraphDesc& desc, CompileCtx& ctx) {
	for (const auto& att : desc.attachments)
		if (auto r = registerAttachment(att, ctx); !r)
			return std::unexpected(std::move(r).error());
	return {};
}

/**
 * pass 输入侧的 usage 白名单（drawMesh 与 drawLight 两档**同一条**规则：只准采样读或
 * storage 读）。批次 B2-3 给两边各加了一个 `|| storageRead`，加完两处的认知复杂度都过线；
 * 抽成共享函数既降复杂度，也堵住"以后只改一边"的漂移面（两个 pass 形态的输入规则本来
 * 就是同一句话，写两遍才是问题）。
 * @param pass  所属 pass（错误信息用）
 * @param kindLabel 错误信息里的 pass 形态名（"draw" / "light"，逐字沿用原两条文案）
 * @return 失败带 Error（首个非法输入）
 */
std::expected<void, Error> precheckReadUsages(
	const RgPassDesc& pass, std::string_view kindLabel) {
	for (const auto& a : pass.inputs)
		if (a.usage != RgUsage::sampleRead && a.usage != RgUsage::storageRead)
			return std::unexpected(rgError(fmt::format(
				"render_graph: {} pass '{}' input '{}' must be sampleRead or storageRead",
				kindLabel, pass.name, a.attachment)));
	return {};
}

/** drawMesh pass 预检：state/drawSource 必填、至少一个写附件（color 或 depth）、depthWrite ≤1、读只 sampleRead、写只渲染类。 */
std::expected<void, Error> precheckDrawPass(const RgPassDesc& pass) {
	if (pass.state.empty() || pass.drawSource.empty())
		return std::unexpected(rgError(fmt::format(
			"render_graph: draw pass '{}' requires non-empty state and drawSource", pass.name)));
	const bool hasColor = std::ranges::any_of(
		pass.outputs, [](const auto& a) { return a.usage == RgUsage::colorWrite; });
	uint32_t depthWrites = 0;
	for (const auto& a : pass.outputs)
		if (a.usage == RgUsage::depthWrite) ++depthWrites;
	// 原规则是"必须有 colorWrite"，把 **depth-only pass 整个挡在门外**（阴影深度 pass
	// 只写深度、不写色，批 11.2 硬阻塞 B1，见 git:docs/archive/phase11_plan.md §10.1）。放宽为
	// "至少一个写附件"，并保留对偶校验：一个写都没有 = 空 pass，没有可渲染对象，
	// 让它在这里报错而不是到 GPU 上静默跑一趟 begin/endRendering。
	if (!hasColor && depthWrites == 0)
		return std::unexpected(rgError(fmt::format(
			"render_graph: draw pass '{}' has no write output (need colorWrite or depthWrite)",
			pass.name)));
	if (depthWrites > 1)
		return std::unexpected(rgError(fmt::format(
			"render_graph: draw pass '{}' has {} depthWrite outputs (max 1)", pass.name,
			depthWrites)));
	if (auto r = precheckReadUsages(pass, "draw"); !r)
		return std::unexpected(std::move(r).error());
	for (const auto& a : pass.outputs)
		if (!isWriteUsage(a.usage))
			return std::unexpected(rgError(fmt::format(
				"render_graph: draw pass '{}' output '{}' must be a write usage", pass.name,
				a.attachment)));
	if (std::ranges::any_of(pass.outputs,
		    [](const auto& a) { return a.usage == RgUsage::transferWrite; }))
		return std::unexpected(rgError(fmt::format(
			"render_graph: draw pass '{}' cannot declare transferWrite outputs (blit pass only)",
			pass.name)));
	return {};
}

/** drawLight pass 预检（Phase 8 ①泛化：state ∈ kFullscreenPassStates）：恰一 colorWrite、无 depth、读只 sampleRead。 */
std::expected<void, Error> precheckFullscreenPass(const RgPassDesc& pass) {
	if (pass.state.empty())
		return std::unexpected(rgError(fmt::format(
			"render_graph: light pass '{}' requires non-empty state", pass.name)));
	uint32_t colorWrites = 0, depthWrites = 0;
	for (const auto& a : pass.outputs) {
		if (a.usage == RgUsage::colorWrite)
			++colorWrites;
		else if (a.usage == RgUsage::depthWrite)
			++depthWrites;
		else if (a.usage == RgUsage::storageWrite)
			;  // buffer 附件的写（批次 B2-3）：不占 color/depth 名额，"恰一 colorWrite"那条判据
			   // 因此仍然只数真正的颜色附件——storageWrite 混进来不会把它挤掉
		else
			return std::unexpected(rgError(fmt::format(
				"render_graph: light pass '{}' output '{}' must be colorWrite", pass.name,
				a.attachment)));
	}
	if (colorWrites != 1)
		return std::unexpected(rgError(fmt::format(
			"render_graph: light pass '{}' must have exactly one colorWrite output (got {})",
			pass.name, colorWrites)));
	if (depthWrites != 0)
		return std::unexpected(rgError(fmt::format(
			"render_graph: light pass '{}' must have no depth output", pass.name)));
	return precheckReadUsages(pass, "light");
}

/**
 * ② 逐 pass 预检分派。🔴 **穷尽 switch、不写 default**（AGENTS 红线四「让错的东西编不过」）：
 * 加一个 RgPassKind 而这里没回答「它怎么预检」= 编译不过。此前 blit 是隐式兜底档（if 链的
 * else），compute pass 档一加进去，兜底就会把 compute 当 blit 拒——正是"新档静默走错链"
 * 的形态，随本次改造一并拆掉。
 */
std::expected<void, Error> precheckPass(const RgPassDesc& pass, uint32_t passIdx) {
	if (pass.name.empty())
		return std::unexpected(rgError(fmt::format(
			"render_graph: pass #{} has empty name", passIdx)));
	switch (pass.kind) {
		case RgPassKind::drawMesh: return precheckDrawPass(pass);
		case RgPassKind::drawLight: return precheckFullscreenPass(pass);
		// compute 预检本体住兄弟分区 :compute（拆分区理由与三条规则逐条见该文件头）
		case RgPassKind::compute: return precheckComputePass(pass);
		case RgPassKind::blit:
			if (pass.outputs.size() != 1 || pass.inputs.size() != 1
			    || pass.outputs[0].usage != RgUsage::transferWrite
			    || pass.inputs[0].usage != RgUsage::transferRead)
				return std::unexpected(rgError(fmt::format(
					"render_graph: blit pass '{}' must have exactly one transferWrite output and "
					"one transferRead input", pass.name)));
			return {};
	}
	return {};  // 不可达（穷尽），消 -Wreturn-type
}

/** ③ 单引用解析与合法性校验：未注册 / 同 pass 多角色（feedback 一并拒）/ usage-kind 匹配（depth↔depthWrite 双向）/ 读前置（本帧未写不可读）/ blit 两端不得 depth。检查顺序即原循环体相对顺序（保首个报错定位）。@return 解析出的 slot，失败带 Error */
std::expected<RgAttachmentSlot, Error> validatePassRef(const RgPassDesc& pass,
	const RgPassAttachment& a, CompileCtx& ctx) {
	const auto slot = ctx.resolve(a.attachment);
	if (slot == kRgNoAttachment)
		return std::unexpected(rgError(fmt::format(
			"render_graph: pass '{}' references unknown attachment '{}'", pass.name,
			a.attachment)));
	if (countRole(pass, a.attachment) > 1)
		return std::unexpected(rgError(fmt::format(
			"render_graph: pass '{}' references attachment '{}' more than once (read/write "
			"feedback or duplicate role)",
			pass.name, a.attachment)));
	const auto& compiled = ctx.graph.attachments[slot];
	// usage 与 kind 匹配：**写**角色上 depth 附件（主深度图或图属深度 RT）只能 depthWrite、
	// 非深度附件不能 depthWrite；**读**角色（sampleRead）不受此约束——depth 作被采样源是
	// 合法形态（Phase 11 批 11.4：ao pass 采深度；批 11.2：阴影图亦由光照 pass 采）。
	// 非 depth 附件读 sampleRead 仍由 precheckFullscreenPass / precheckBlitPass 各自限定。
	if (a.usage == RgUsage::depthWrite && !isDepthKind(compiled.kind))
		return std::unexpected(rgError(fmt::format(
			"render_graph: pass '{}' depthWrites non-depth attachment '{}'", pass.name,
			a.attachment)));
	// usage 与 kind 匹配（**双向**规则 + compute pass 档第一刀的三方扩展）已收进兄弟分区
	// `validateStorageUsageMatch`（:compute）——四条规则的逐条理由、判错优先级与「为什么搬」
	// 写在那一侧；此处只留调用点。搬走的直接触发 = 加 storageImage 两档后本函数三层判据
	// 混排，认知复杂度顶线；根因 = 「storage 家族怎么配附件 kind」本来就是一件独立的事。
	if (auto r = validateStorageUsageMatch(pass, a, compiled); !r)
		return std::unexpected(std::move(r).error());
	// 读前置：本帧尚无写入的 attachment 不可读。**跨帧历史附件豁免**——"本帧未写先读"
	// 正是 history 的语义（读的是上一帧留下的内容；论证与红线见
	// RgAttachmentDesc::history 注释与 git:docs/archive/taa_plan.md §2 gap ①）。非 history 附件
	// 的规则逐字不变（既有 "read before write" 负例继续有效）。
	if (isReadUsage(a.usage) && !ctx.slots[slot].everWritten && !compiled.history)
		return std::unexpected(rgError(fmt::format(
			"render_graph: pass '{}' reads '{}' before any write in the frame", pass.name,
			a.attachment)));
	// blit 两端不得是深度类附件（transfer 与深度面 layout/aspect 语义不兼容）
	if (pass.kind == RgPassKind::blit && isDepthKind(compiled.kind))
		return std::unexpected(rgError(fmt::format(
			"render_graph: blit pass '{}' cannot touch depth attachment '{}'", pass.name,
			a.attachment)));
	return slot;
}

/** ③ barrier 计划生成：**同布局**读→读无需同步；其余（帧首 / 写后读 / 读后写 / 写后写 /
 *  跨布局读→读）生成一条转换（同布局的写→写跨 pass 实例也发——identity barrier 合法，
 *  为 dynamic rendering 跨实例 LOAD 提供执行依赖）。
 *  跨布局读→读（T0 前不存在、TAA 的 taa_out 首例：tonemap sampleRead(SRO) →
 *  taa_commit transferRead(TsrcOptimal)）虽无数据 hazard，但**布局必须转换**——跳过
 *  会让执行器按追踪布局 SRO 记 blit，VVL 报 layout mismatch（实测踩中）。 */
void planBarrier(const RgPassAttachment& a, RgAttachmentSlot slot,
	const RgCompiledAttachment& compiled, const UsageInfo& target, const SlotState& state,
	RgPassPlan& plan) {
	// 🔴 **plan-only 的结构性护栏**（本函数第一行不是偶然）：storage 档的 target.layout 是
	// nullopt（buffer 没有布局）⟹ 这里直接不产计划。于是"buffer 附件出现在 barrier 计划里"
	// 在代码路径上写不出来，而 `RgBarrierPlan::newLayout` 是非 optional 的 image 布局——想绕过
	// 本早退就得去改 `usageInfo` 的类型，那会撞遍全仓。判据 =
	// tests/test_attachment_buffer.cppm「buffer 档不进 barrier 计划」那条（阳性锚点：同图里
	// 必须同时有一个 image 附件产生 barrier，否则"零 barrier"会因为图本身非法而恒真）。
	if (!target.layout)
		return;
	const bool sameLayoutRead = state.lastUse && isReadUsage(*state.lastUse)
		&& isReadUsage(a.usage) && usageInfo(*state.lastUse).layout == target.layout;
	if (!sameLayoutRead) {
		RgBarrierPlan barrier{};
		barrier.attachment = slot;
		barrier.aspect = compiled.aspect;
		barrier.newLayout = *target.layout;
		barrier.dstStage = target.stage;
		barrier.dstAccess = target.access;
		if (state.lastUse) {
			const auto prev = usageInfo(*state.lastUse);
			barrier.oldLayoutDiscard = false;
			barrier.srcStage = prev.stage;
			barrier.srcAccess = prev.access;
		} else {
			barrier.oldLayoutDiscard = compiled.frameStartDiscard;
			// **帧间分析（TAA 历史图的关键一条）**：普通 offscreen 帧首用 TopOfPipe/eNone
			// 够用（本帧必先写后读，无跨 submission 依赖）。history 附件的帧首用是**读**，
			// 读的内容由**上一帧的 submission** 写入：kFramesInFlight=2 下两帧可重叠，
			// 而 spec 明确 submission order 本身不建执行/内存依赖、同队列 batch
			// "begin in submission order but may complete out of order"。
			// pipeline barrier 的 first scope = "submitted to the same queue before it"
			// 的命令（跨 submission），故 AllCommands/MemoryWrite 足以建立跨帧 RAW 依赖；
			// TopOfPipe/eNone 则一条都不建立。
			barrier.srcStage =
				compiled.history ? vk::PipelineStageFlagBits2::eAllCommands
				                 : vk::PipelineStageFlagBits2::eTopOfPipe;
			barrier.srcAccess = compiled.history ? vk::AccessFlagBits2::eMemoryWrite
			                                     : vk::AccessFlagBits2::eNone;
		}
		plan.barriers.push_back(barrier);
	}
}

/** ③ beginRendering 写条目生成：写角色按 depth / color / blitTarget 落 plan；blit 的 transferRead 记 blitSource。 */
void planBeginRenderingEntry(const RgPassDesc& pass, const RgPassAttachment& a,
	RgAttachmentSlot slot, const RgCompiledAttachment& compiled, const UsageInfo& target,
	RgPassPlan& plan) {
	// storage 档不进 beginRendering（buffer 不是 dynamic rendering 附件；与 planBarrier 同一条
	// plan-only 护栏的另一半）。注意**游标照常推进**——调用方 planPassUses 之后统一 advanceCursors,
	// storageWrite 计为写、storageRead 计为读，所以"读前置"与"store 完整性"两条校验对 buffer
	// 依然生效。图对 buffer 的全部产物就是这两条校验，一行命令都不产。
	if (!target.layout)
		return;
	if (isWriteUsage(a.usage)) {
		RgAttachmentPlan ap{};
		ap.slot = slot;
		ap.layout = *target.layout;
		ap.loadOp = toVkLoad(a.loadOp);
		ap.storeOp = toVkStore(a.storeOp);
		ap.clearValue = isDepthKind(compiled.kind)
			? vk::ClearValue{vk::ClearDepthStencilValue{a.clear.depth, 0u}}
			: vk::ClearValue{std::array<float, 4>{a.clear.color}};
		if (a.usage == RgUsage::depthWrite)
			plan.depth = ap;
		else if (a.usage == RgUsage::colorWrite)
			plan.colors.push_back(ap);
		else if (a.usage == RgUsage::transferWrite)
			plan.blitTarget = slot;  // transferWrite（blit pass）
		// storageImageWrite（compute pass 的输出）：**不进任何 beginRendering 条目**——compute
		// 不调 beginRendering，图对它的产物只有上面 push 进 plan.barriers 的那条 →eGeneral 转换。
		// 🔴 这里曾经是一条 `else plan.blitTarget = slot;` 兜底：加图像 storageWrite 之前它恰好
		// 只对 transferWrite 成立，加进来之后 compute 的输出会被**误记成 blit 目标**（执行器
		// blit 分支解引用 blitSource 时对着一个不是 transfer 端的附件发 vkCmdBlitImage）。
		// 判据 = tests/test_compute_pass.cppm「compute plan 不产渲染条目」那条（变异 M-blit）。
	} else if (a.usage == RgUsage::transferRead && pass.kind == RgPassKind::blit) {
		plan.blitSource = slot;
	}
}

/** ③④ 单 pass 全部引用：逐条 validatePassRef（解析/校验）→ planBarrier（barrier 计划）→ planBeginRenderingEntry（beginRendering 条目）；本帧使用对回传（游标延后统一推进）。 */
std::expected<void, Error> planPassUses(const RgPassDesc& pass, CompileCtx& ctx,
	RgPassPlan& plan, std::vector<std::pair<RgAttachmentSlot, RgUsage>>& thisPassUses) {
	// 本 pass 引用集合（outputs 后 inputs 的发射序；同 attachment 多角色 = 冲突，
	// 同 pass 读写同 attachment = feedback loop，两者一并拒绝）
	std::vector<const RgPassAttachment*> refs;
	refs.reserve(pass.outputs.size() + pass.inputs.size());
	for (const auto& a : pass.outputs)
		refs.push_back(&a);
	for (const auto& a : pass.inputs)
		refs.push_back(&a);

	for (const auto* a : refs) {
		auto slot = validatePassRef(pass, *a, ctx);
		if (!slot)
			return std::unexpected(std::move(slot).error());
		const auto& compiled = ctx.graph.attachments[*slot];
		const auto target = usageInfo(a->usage);
		planBarrier(*a, *slot, compiled, target, ctx.slots[*slot], plan);
		planBeginRenderingEntry(pass, *a, *slot, compiled, target, plan);
		thisPassUses.emplace_back(*slot, a->usage);
	}
	return {};
}

/** ④ 在 pass 的 beginRendering 条目里找引用该 slot 的 plan（colors 优先、depth 次之）。同 pass 内每 slot 至多一条（countRole 已拒重复引用），故 find 首命中即唯一命中，与原"末命中"手写循环等价。@return 命中条目指针，无则 nullptr */
const RgAttachmentPlan* findPlanEntry(const RgPassPlan& pass, RgAttachmentSlot slot) {
	const auto it = std::ranges::find(pass.colors, slot, &RgAttachmentPlan::slot);
	if (it != pass.colors.end())
		return &*it;
	if (pass.depth && pass.depth->slot == slot)
		return &*pass.depth;
	return nullptr;
}

/** ④ store 完整性校验：该 attachment 上次写的 pass（异于当前 pass）若 storeOp=DontCare 但后续仍被使用 → 报错（内容会丢）。 */
std::expected<void, Error> checkPriorWriteStore(const CompiledRenderGraph& graph,
	const SlotState& state, uint32_t passIdx, RgAttachmentSlot slot) {
	if (state.lastWritePass == kRgNoAttachment || state.lastWritePass == passIdx)
		return {};
	const auto& prevPass = graph.passes[state.lastWritePass];
	const auto* prevPlan = findPlanEntry(prevPass, slot);
	if (prevPlan && prevPlan->storeOp == vk::AttachmentStoreOp::eDontCare)
		return std::unexpected(rgError(fmt::format(
			"render_graph: attachment '{}' written in pass '{}' with DontCare store but used "
			"later (contents would be lost)",
			graph.attachments[slot].name, prevPass.name)));
	return {};
}

/** 游标推进 + store 完整性延后校验（先 checkPriorWriteStore 后推进游标，保原检查顺序：报错先于写更新）。 */
std::expected<void, Error> advanceCursors(const CompiledRenderGraph& graph,
	std::vector<SlotState>& slots, uint32_t passIdx,
	const std::vector<std::pair<RgAttachmentSlot, RgUsage>>& thisPassUses) {
	for (const auto& [slot, usage] : thisPassUses) {
		if (auto r = checkPriorWriteStore(graph, slots[slot], passIdx, slot); !r)
			return std::unexpected(std::move(r).error());
		auto& state = slots[slot];
		if (isWriteUsage(usage)) {
			state.lastWritePass = passIdx;
			state.everWritten = true;
		}
		state.lastUse = usage;
		++state.useCount;
	}
	return {};
}

/**
 * ⑤ 历史附件完整性：声明 history=true 的附件**必须被某个 pass 写过**，否则它永远
 * 读的是未初始化内存（"跨帧历史"名不存 — 每帧读同一份垃圾）。这条只能编译期抓
 * （运行期读未初始化 VA 不报错，只是画面是噪声/黑）。
 * @return 失败带定位 Error（首个未写历史附件点名）
 */
std::expected<void, Error> checkHistoryAttachmentsWritten(const CompileCtx& ctx) {
	for (size_t slot = 0; slot < ctx.graph.attachments.size(); ++slot)
		if (ctx.graph.attachments[slot].history && !ctx.slots[slot].everWritten)
			return std::unexpected(rgError(fmt::format(
				"render_graph: history attachment '{}' is never written by any pass "
				"(cross-frame history needs a writer to carry into the next frame)",
				ctx.graph.attachments[slot].name)));
	return {};
}

/** ⑤ 帧末 present 转换 + swapchainWaitStage 派生（swapchain 最后 usage 必须是写）。 */
std::expected<void, Error> finishPresent(CompileCtx& ctx) {
	if (ctx.swapchainCount != 1)
		return {};  // 无 swapchain 的纯离屏图：presentTransition 留 nullopt
	const auto swapSlot = static_cast<RgAttachmentSlot>(std::ranges::find(
	                          ctx.graph.attachments, RgAttachmentKind::swapchain,
	                          &RgCompiledAttachment::kind) -
	                      ctx.graph.attachments.begin());
	const auto& state = ctx.slots[swapSlot];
	if (!state.lastUse || !isWriteUsage(*state.lastUse))
		return std::unexpected(rgError(
			"render_graph: swapchain attachment is never written (nothing to present)"));
	const auto prev = usageInfo(*state.lastUse);
	ctx.graph.presentTransition = RgBarrierPlan{
		.attachment = swapSlot,
		.aspect = vk::ImageAspectFlagBits::eColor,
		.oldLayoutDiscard = false,
		.newLayout = vk::ImageLayout::ePresentSrcKHR,
		.srcStage = prev.stage,
		.dstStage = vk::PipelineStageFlagBits2::eBottomOfPipe,
		.srcAccess = prev.access,
		.dstAccess = vk::AccessFlagBits2::eNone,
	};
	// submit wait stage：命令流中首个触碰 swapchain 的 barrier 的 dstStage
	//（= swapchain 首次实际使用阶段；直渲三段 = ColorAttachmentOutput、
	// blit 上屏图 = Transfer——旧手工 offscreen 分支的 waitStage 选段等价）
	for (const auto& pass : ctx.graph.passes) {
		auto it = std::ranges::find(pass.barriers, swapSlot, &RgBarrierPlan::attachment);
		if (it != pass.barriers.end()) {
			ctx.graph.swapchainWaitStage = it->dstStage;
			break;
		}
	}
	return {};
}

}  // namespace

/** compileRenderGraph 定义（接口注释见 render_graph.cppm）：五步 = ①registerAttachments ②precheckPass ③④planPassUses（barrier + beginRendering 条目）+ advanceCursors（游标/store 完整性）⑤finishPresent。 */
std::expected<CompiledRenderGraph, Error> compileRenderGraph(const RgGraphDesc& desc) {
	CompileCtx ctx;
	if (auto r = registerAttachments(desc, ctx); !r)
		return std::unexpected(std::move(r).error());

	for (uint32_t passIdx = 0; passIdx < desc.passes.size(); ++passIdx) {
		const auto& pass = desc.passes[passIdx];
		if (auto r = precheckPass(pass, passIdx); !r)
			return std::unexpected(std::move(r).error());

		RgPassPlan plan;
		plan.name = pass.name;
		plan.kind = pass.kind;
		plan.state = pass.state;
		plan.drawSource = pass.drawSource;
		plan.viewport = pass.viewport;  // Phase 11 批 11.2：图集分块子矩形（默认全零 = 跟随）
		if (pass.kind == RgPassKind::compute) {
			// compute 声明块透传（第一刀）：workgroup 原样带进编译产物；sizeFrom 解析成 slot。
			// 解析**不会**在这里失败：precheckComputePass 已要求 sizeFrom 命中本 pass 的一个
			// storageImageWrite 输出，而该输出若不在附件表里，planPassUses 的
			// "references unknown attachment" 先一步拒（本行在其后跑）。
			plan.computeWorkgroup = pass.compute.workgroup;
			plan.computeSizeSource = ctx.resolve(pass.compute.sizeFrom);
		}

		std::vector<std::pair<RgAttachmentSlot, RgUsage>> thisPassUses;
		if (auto r = planPassUses(pass, ctx, plan, thisPassUses); !r)
			return std::unexpected(std::move(r).error());
		ctx.graph.passes.push_back(std::move(plan));

		if (auto r = advanceCursors(ctx.graph, ctx.slots, passIdx, thisPassUses); !r)
			return std::unexpected(std::move(r).error());
	}

	if (auto r = checkHistoryAttachmentsWritten(ctx); !r)
		return std::unexpected(std::move(r).error());

	if (auto r = finishPresent(ctx); !r)
		return std::unexpected(std::move(r).error());

	for (uint32_t i = 0; i < ctx.slots.size(); ++i)
		if (ctx.slots[i].useCount == 0)
			ctx.graph.warnings.push_back(fmt::format(
				"render_graph: attachment '{}' is never used by any pass",
				ctx.graph.attachments[i].name));

	return std::move(ctx.graph);
}

/** materializeBarrier 定义（接口注释见 render_graph.cppm）：经 createImageBarrier 物化（queue family 均 IGNORED）。 */
vk::ImageMemoryBarrier2 materializeBarrier(const RgBarrierPlan& plan, VkImage image,
	vk::ImageLayout oldLayout) {
	return RGL::createImageBarrier(image, oldLayout, plan.newLayout, plan.aspect,
		plan.srcStage, plan.dstStage, plan.srcAccess, plan.dstAccess);
}

// 图事实查询面（graphHasDeferredLight / graphAttachmentSlot* / graphFsr*）在
// render_graph_facts.cppm（:facts 分区，债-129 S1a 拆出解本文件 500 代码行红线）。

}  // namespace RGL
