module lua_graph_plan:impl;

import lua_graph_plan;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import rlstd;
import render_graph;
import render_graph_features;
import render_graph_feature_compiler;
import lua.embed;
import lua_script_source;  // readLuaScript（IO 从本文件拆出，控 500 行）

// lua_graph_plan 的实现分区：FFI 词汇表 + 宿主上下文 + 累积 RgFeaturePlan 的 builder。
//
// ## 为什么 builder 是 context 的成员而不是 Lua 对象
//
// `State::call` 的实参白名单没有 Borrowed<T>/Owned<T>（见主接口头注释）⟹ 宿主没法把
// builder 句柄当参数传给 Lua 函数。于是 `Extern(name, context, fn)` 的 context 就是桥：
// Lua 侧是自由函数 `plan_append_attachment(...)`，宿主侧 fn 拿到 context 再取
// `current`（一次 plan 调用 = 一个新 builder）。
//
// ## 错误口径
//
// builder 调用永远不 abort：未知 pass/附件/词表串 = 记一条 `invalidEdit` 拒绝（首条生效），
// 后续调用照常执行；`finish()` 把拒绝原样带出，`applyFeaturePlan` 看到 `refusal` 就整份不落。
// 显式 `plan_refuse` 可以覆盖此前的拒绝（作者最知道该报什么码）。

namespace RGL {

/** `plan_color_input` 的失败码（`Result` 的 E；Lua 侧拿到 `(nil, code)` 而不是假串）。 */
enum class PlanLookupError : int32_t { notFound = 1 };

namespace {

/** 单次宿主入口的指令预算（ADR-0008 档位节第三件硬隔离）：死循环脚本被 VM 拦下。 */
constexpr int64_t kPlanInstructionBudget = 2'000'000;

/** 枚举全量（解析字符串时逐项与 C++ 的可读名比较——拼写只有 `rg*Name` 一份真相源）。
 *  ⚠ 这几个 enum 没有 count 哨兵，加一档时编译器抓不到本表漏项：加档必须同步这里
 *  （渲染图词表对账 `rg_enum_vocab_checks` 管的是配置词表，不是本表）。 */
constexpr std::array<RgUsage, 12> kAllUsages{RgUsage::colorWrite, RgUsage::depthWrite,
	RgUsage::sampleRead, RgUsage::transferRead, RgUsage::transferWrite, RgUsage::storageRead,
	RgUsage::storageWrite, RgUsage::storageImageRead, RgUsage::storageImageWrite,
	RgUsage::asRead, RgUsage::asBuildWrite, RgUsage::asCopyWrite};
constexpr std::array<RgLoadOp, 2> kAllLoadOps{RgLoadOp::clear, RgLoadOp::load};
constexpr std::array<RgStoreOp, 2> kAllStoreOps{RgStoreOp::store, RgStoreOp::dontCare};
constexpr std::array<RgPassKind, 4> kAllPassKinds{RgPassKind::drawMesh, RgPassKind::blit,
	RgPassKind::drawLight, RgPassKind::compute};
/** v0 只开放 image 档；buffer / accelerationStructure 的附件要先有注册表，不在本 spike。 */
constexpr std::array<RgAttachmentKind, 4> kImageKinds{RgAttachmentKind::swapchain,
	RgAttachmentKind::depth, RgAttachmentKind::offscreen, RgAttachmentKind::depthOffscreen};

/** 报错里引用一个 Lua 串：`'x'`（不引 fmt：实现分区只加一个格式依赖没有理由）。 */
std::string quoted(std::string_view text) {
	return "'" + std::string(text) + "'";
}

/** usage 串 → 枚举（不认识的返回 nullopt，不猜）。 */
std::optional<RgUsage> usageFromName(std::string_view text) {
	for (const RgUsage usage : kAllUsages)
		if (rgUsageName(usage) == text)
			return usage;
	return std::nullopt;
}

/** load 串 → 枚举；空串 = 默认 clear。 */
std::optional<RgLoadOp> loadOpFromName(std::string_view text) {
	if (text.empty())
		return RgLoadOp::clear;
	for (const RgLoadOp op : kAllLoadOps)
		if (rgLoadOpName(op) == text)
			return op;
	return std::nullopt;
}

/** store 串 → 枚举；空串 = 默认 store。 */
std::optional<RgStoreOp> storeOpFromName(std::string_view text) {
	if (text.empty())
		return RgStoreOp::store;
	for (const RgStoreOp op : kAllStoreOps)
		if (rgStoreOpName(op) == text)
			return op;
	return std::nullopt;
}

/** pass kind 串 → 枚举（拼写 = `kindName(RgPassKind)`）。 */
std::optional<RgPassKind> passKindFromName(std::string_view text) {
	for (const RgPassKind kind : kAllPassKinds)
		if (kindName(kind) == text)
			return kind;
	return std::nullopt;
}

/** 附件 kind 串 → 枚举（v0 只认 image 四档）。 */
std::optional<RgAttachmentKind> attachmentKindFromName(std::string_view text) {
	for (const RgAttachmentKind kind : kImageKinds)
		if (kindName(kind) == text)
			return kind;
	return std::nullopt;
}

/**
 * 格式串是否对该附件 kind 合法——与 compileRenderGraph 的 `validateAttachmentFormat`
 * 同一套口径（颜色词表 / 深度词表 / 其余只认 inherit），不另立第二张表。
 */
bool formatAllowed(RgAttachmentKind kind, std::string_view format) {
	switch (kind) {
		case RgAttachmentKind::offscreen: return isKnownRgFormat(std::string{format});
		case RgAttachmentKind::depthOffscreen:
			return isKnownDepthRgFormat(std::string{format});
		case RgAttachmentKind::swapchain:
		case RgAttachmentKind::depth: return format == "inherit";
		case RgAttachmentKind::buffer:
		case RgAttachmentKind::accelerationStructure: return false;  // v0 不开放
	}
	return false;  // 不可达（穷尽），消 -Wreturn-type
}

}  // namespace

/**
 * 一条还没发出去的 pass：`insertPassBefore/After` 的 op 在 finish 时才成型。
 *
 * 与下面两个类型刻意住 RGL 命名空间而不是匿名命名空间：它们是 `LuaGraphPlanHost::Impl`
 * （导出类的私有成员）的成员类型，内部链接会被 -WTU-local-entity-exposure 判红。
 */
struct PendingPass {
	RgPassDesc desc;
	bool before = true;
	std::string anchor;
};

/**
 * 一次 plan 调用的累积器：base 只读指针 + 已生成的 ops 三组（附件 / pass / 改道）。
 * 生命周期 = 一次 `evaluate`（句柄不跨调用保存）。
 */
struct GraphPlanBuilder {
	const RgGraphDesc* base = nullptr;
	const RgPlanInput* input = nullptr;
	RgFeaturePlan plan;
	std::vector<RgAttachmentDesc> attachments;  ///< 按调用序（finish 时先发）
	std::vector<PendingPass> passes;            ///< 按创建序（finish 时每个一条 insert op）
	std::vector<RgEditOp> redirects;            ///< 按调用序（finish 时最后发）

	/** 首条拒绝生效（后续同类错误不覆盖更早的归因）。 */
	void refuseOnce(RgRefusalCode code, std::string message) {
		if (plan.refusal.refused())
			return;
		plan.refusal.code = code;
		plan.refusal.feature = "lua_graph_plan";
		plan.refusal.message = std::move(message);
	}

	/** 显式 `plan_refuse`：作者指定码，覆盖此前自动拒绝。 */
	void refuseExplicit(RgRefusalCode code, std::string message) {
		plan.refusal.code = code;
		plan.refusal.feature = "lua_graph_plan";
		plan.refusal.message = std::move(message);
	}

	/** 附件名 → 声明（先 base 后本次 append；不存在 = nullptr）。 */
	const RgAttachmentDesc* findAttachment(std::string_view name) const {
		for (const auto& attachment : base->attachments)
			if (attachment.name == name)
				return &attachment;
		for (const auto& attachment : attachments)
			if (attachment.name == name)
				return &attachment;
		return nullptr;
	}

	/** 待完成 pass 名 → 记录。 */
	PendingPass* findPendingPass(std::string_view name) {
		for (auto& pass : passes)
			if (pass.desc.name == name)
				return &pass;
		return nullptr;
	}

	/** 图里有没有这个 pass（base 已有 或 本次将插）。 */
	bool hasPass(std::string_view name) const {
		for (const auto& pass : base->passes)
			if (pass.name == name)
				return true;
		for (const auto& pass : passes)
			if (pass.desc.name == name)
				return true;
		return false;
	}

	/** `activeFeatures` 里有没有 name（W2b：v0 的 TAA/SSR/ao_apply 互斥门在 Lua 侧判）。 */
	bool activeFeature(std::string_view name) const {
		if (input == nullptr)
			return false;
		for (const auto& feature : input->activeFeatures)
			if (feature == name)
				return true;
		return false;
	}

	/**
	 * 把 anchor 之前最近一个 `depthWrite` 输出的 storeOp 补成 store（水面读 depth 的前置）。
	 * 与 C++ `planWater` 的 `priorDepthWriter` + `patchStoreOp` 同形；找不到 = 不动图。
	 * @param anchor 锚点 pass 名（通常 = tonemap）
	 * @return true = 找到了前驱 depth 写者并追加 patch；false = 无锚点/无前驱
	 */
	bool patchDepthStore(std::string_view anchor) {
		size_t anchorIdx = base->passes.size();
		for (size_t i = 0; i < base->passes.size(); ++i)
			if (base->passes[i].name == anchor) {
				anchorIdx = i;
				break;
			}
		if (anchorIdx == base->passes.size())
			return false;
		for (size_t i = anchorIdx; i-- > 0;) {
			for (const auto& out : base->passes[i].outputs) {
				if (out.usage != RgUsage::depthWrite)
					continue;
				plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::patchStoreOp,
					.targetPass = base->passes[i].name,
					.targetAttachment = out.attachment, .usage = RgUsage::depthWrite,
					.storeOp = RgStoreOp::store});
				return true;
			}
		}
		return false;
	}

	/**
	 * 某 pass 的「场景色输入」：第一条 `sampleRead` 且附件是颜色/swapchain 的输入。
	 * 读 **base** desc（不是 builder 的半成品）：与 C++ plan 读同一张图。
	 */
	std::optional<std::string_view> colorInput(std::string_view passName) const {
		for (const auto& pass : base->passes) {
			if (pass.name != passName)
				continue;
			for (const auto& in : pass.inputs) {
				if (in.usage != RgUsage::sampleRead)
					continue;
				const RgAttachmentDesc* attachment = findAttachment(in.attachment);
				if (attachment == nullptr)
					continue;
				if (attachment->kind == RgAttachmentKind::offscreen
					|| attachment->kind == RgAttachmentKind::swapchain)
					return in.attachment;
			}
			return std::nullopt;
		}
		return std::nullopt;
	}

	/** 记一条附件声明（按调用序；finish 时先发）。未知 kind / 格式非法 = 拒绝，不猜。 */
	void appendAttachment(std::string_view name, std::string_view kindText,
		std::string_view formatText, bool storageImage) {
		const auto kind = attachmentKindFromName(kindText);
		if (!kind) {
			refuseOnce(RgRefusalCode::invalidEdit, "plan_append_attachment: unknown kind "
				+ quoted(kindText) + " (v0 knows swapchain/depth/offscreen/depthOffscreen)");
			return;
		}
		if (!formatAllowed(*kind, formatText)) {
			refuseOnce(RgRefusalCode::invalidEdit, "plan_append_attachment: format "
				+ quoted(formatText) + " is not valid for " + quoted(kindName(*kind))
				+ " (no second format table: same vocabulary as compileRenderGraph)");
			return;
		}
		if (storageImage && *kind != RgAttachmentKind::offscreen) {
			refuseOnce(RgRefusalCode::invalidEdit,
				"plan_append_attachment: storage_image only allowed on offscreen attachments");
			return;
		}
		attachments.push_back(RgAttachmentDesc{.name = std::string{name}, .kind = *kind,
			.format = std::string{formatText}, .storageImage = storageImage});
	}

	/** 开一条待完成 pass（锚点/方向先记下，op 在 finish 时成型）。 */
	void insertPass(std::string_view name, std::string_view kindText, std::string_view stateText,
		std::string_view anchor, bool before) {
		const auto kind = passKindFromName(kindText);
		if (!kind) {
			refuseOnce(RgRefusalCode::invalidEdit, "plan_insert_pass: unknown pass kind "
				+ quoted(kindText) + " (v0 knows drawMesh/blit/drawLight/compute)");
			return;
		}
		PendingPass pending;
		pending.desc.name = std::string{name};
		pending.desc.kind = *kind;
		pending.desc.state = std::string{stateText};
		pending.anchor = std::string{anchor};
		pending.before = before;
		passes.push_back(std::move(pending));
	}

	/** 给待完成 pass 追加一条读边（未知 pass/附件/usage = 拒绝）。 */
	void addInput(std::string_view passName, std::string_view attachmentText,
		std::string_view usageText) {
		PendingPass* pass = findPendingPass(passName);
		if (pass == nullptr) {
			refuseOnce(RgRefusalCode::invalidEdit, "plan_add_input: pass " + quoted(passName)
				+ " is not a pending pass created by plan_insert_pass_before/after");
			return;
		}
		if (findAttachment(attachmentText) == nullptr) {
			refuseOnce(RgRefusalCode::invalidEdit, "plan_add_input: attachment "
				+ quoted(attachmentText) + " is not in the base graph or appended by this plan");
			return;
		}
		const auto usage = usageFromName(usageText);
		if (!usage) {
			refuseOnce(RgRefusalCode::invalidEdit, "plan_add_input: unknown usage "
				+ quoted(usageText) + " (spelling = rgUsageName)");
			return;
		}
		pass->desc.inputs.push_back(
			RgPassAttachment{.attachment = std::string{attachmentText}, .usage = *usage});
	}

	/** 给待完成 pass 追加一条写边；load/store 空串 = 默认 clear/store。 */
	void addOutput(std::string_view passName, std::string_view attachmentText,
		std::string_view usageText, std::string_view loadText, std::string_view storeText) {
		PendingPass* pass = findPendingPass(passName);
		if (pass == nullptr) {
			refuseOnce(RgRefusalCode::invalidEdit, "plan_add_output: pass " + quoted(passName)
				+ " is not a pending pass created by plan_insert_pass_before/after");
			return;
		}
		if (findAttachment(attachmentText) == nullptr) {
			refuseOnce(RgRefusalCode::invalidEdit, "plan_add_output: attachment "
				+ quoted(attachmentText) + " is not in the base graph or appended by this plan");
			return;
		}
		const auto usage = usageFromName(usageText);
		if (!usage) {
			refuseOnce(RgRefusalCode::invalidEdit, "plan_add_output: unknown usage "
				+ quoted(usageText) + " (spelling = rgUsageName)");
			return;
		}
		const auto load = loadOpFromName(loadText);
		if (!load) {
			refuseOnce(RgRefusalCode::invalidEdit, "plan_add_output: unknown load op "
				+ quoted(loadText) + " (spelling = rgLoadOpName; empty = clear)");
			return;
		}
		const auto store = storeOpFromName(storeText);
		if (!store) {
			refuseOnce(RgRefusalCode::invalidEdit, "plan_add_output: unknown store op "
				+ quoted(storeText) + " (spelling = rgStoreOpName; empty = store)");
			return;
		}
		pass->desc.outputs.push_back(RgPassAttachment{.attachment = std::string{attachmentText},
			.usage = *usage, .loadOp = *load, .storeOp = *store});
	}

	/** 写 compute 声明块（仅 compute pass；workgroup 三维 ≥1、size_from 非空）。 */
	void setCompute(std::string_view passName, int64_t wx, int64_t wy,
		int64_t wz, std::string_view sizeFrom) {
		PendingPass* pass = findPendingPass(passName);
		if (pass == nullptr) {
			refuseOnce(RgRefusalCode::invalidEdit, "plan_set_compute: pass "
				+ quoted(passName) + " is not a pending pass created by plan_insert_pass_before/after");
			return;
		}
		if (pass->desc.kind != RgPassKind::compute) {
			refuseOnce(RgRefusalCode::invalidEdit, "plan_set_compute: pass "
				+ quoted(passName) + " is not a compute pass");
			return;
		}
		if (wx < 1 || wy < 1 || wz < 1) {
			refuseOnce(RgRefusalCode::invalidEdit,
				"plan_set_compute: workgroup axes must be >= 1");
			return;
		}
		if (sizeFrom.empty()) {
			refuseOnce(RgRefusalCode::invalidEdit,
				"plan_set_compute: size_from must name a storageImageWrite output");
			return;
		}
		pass->desc.compute.workgroup = {static_cast<uint32_t>(wx), static_cast<uint32_t>(wy),
			static_cast<uint32_t>(wz)};
		pass->desc.compute.dispatch = RgComputeDispatch::imageExtent;
		pass->desc.compute.sizeFrom = std::string{sizeFrom};
	}

	/** 直接记一条 redirectInput op（目标/附件是否存在由 applyFeaturePlan 裁决）。 */
	void redirectInput(std::string_view targetPass, std::string_view from,
		std::string_view to, std::string_view usageText) {
		const auto usage = usageFromName(usageText);
		if (!usage) {
			refuseOnce(RgRefusalCode::invalidEdit, "plan_redirect_input: unknown usage "
				+ quoted(usageText) + " (spelling = rgUsageName)");
			return;
		}
		redirects.push_back(RgEditOp{.kind = RgEditOpKind::redirectInput,
			.targetPass = std::string{targetPass}, .fromAttachment = std::string{from},
			.toAttachment = std::string{to}, .usage = *usage});
	}

	/** 出口：ops 固定序 = 附件（调用序）→ pass（创建序）→ 改道（调用序）。 */
	RgFeaturePlan finish() const {
		RgFeaturePlan out;
		out.refusal = plan.refusal;
		// 直接 op（W2b：patchStoreOp 等）先发，再发附件/pass/改道；顺序 = 作者调用序里
		// 「直接 op」先于构造型 op，与 C++ planWater 的 patch → append → insert → redirect 同形。
		out.ops = plan.ops;
		out.ops.reserve(plan.ops.size() + attachments.size() + passes.size() + redirects.size());
		for (const auto& attachment : attachments)
			out.ops.push_back(
				RgEditOp{.kind = RgEditOpKind::appendAttachment, .attachment = attachment});
		for (const auto& pass : passes) {
			RgEditOp op;
			op.kind = pass.before ? RgEditOpKind::insertPassBefore
								  : RgEditOpKind::insertPassAfter;
			op.pass = pass.desc;
			op.anchor = pass.anchor;
			out.ops.push_back(std::move(op));
		}
		for (const auto& redirect : redirects)
			out.ops.push_back(redirect);
		return out;
	}
};

/** extern 的宿主上下文：`current` 只在一次 `evaluate` 内非空。 */
struct PlanHostContext {
	GraphPlanBuilder* current = nullptr;
};

namespace {

// ── FFI 面：每条只收标量/字符串；builder 从 context 取 ─────────────────────────

/** FFI：`plan_append_attachment(name, kind, format, storage_image)`。 */
void ffiAppendAttachment(PlanHostContext& context, std::string_view name,
	std::string_view kind, std::string_view format, bool storageImage) {
	if (context.current != nullptr)
		context.current->appendAttachment(name, kind, format, storageImage);
}

/** FFI：`plan_insert_pass_before(name, kind, state, anchor)`。 */
void ffiInsertPassBefore(PlanHostContext& context, std::string_view name,
	std::string_view kind, std::string_view state, std::string_view anchor) {
	if (context.current != nullptr)
		context.current->insertPass(name, kind, state, anchor, /*before=*/true);
}

/** FFI：`plan_insert_pass_after(name, kind, state, anchor)`。 */
void ffiInsertPassAfter(PlanHostContext& context, std::string_view name,
	std::string_view kind, std::string_view state, std::string_view anchor) {
	if (context.current != nullptr)
		context.current->insertPass(name, kind, state, anchor, /*before=*/false);
}

/** FFI：`plan_add_input(pass, attachment, usage)`。 */
void ffiAddInput(PlanHostContext& context, std::string_view pass,
	std::string_view attachment, std::string_view usage) {
	if (context.current != nullptr)
		context.current->addInput(pass, attachment, usage);
}

/** FFI：`plan_add_output(pass, attachment, usage, load, store)`。 */
void ffiAddOutput(PlanHostContext& context, std::string_view pass,
	std::string_view attachment, std::string_view usage, std::string_view load,
	std::string_view store) {
	if (context.current != nullptr)
		context.current->addOutput(pass, attachment, usage, load, store);
}

/** FFI：`plan_set_compute(pass, wx, wy, wz, size_from)`。 */
void ffiSetCompute(PlanHostContext& context, std::string_view pass, int64_t wx,
	int64_t wy, int64_t wz, std::string_view sizeFrom) {
	if (context.current != nullptr)
		context.current->setCompute(pass, wx, wy, wz, sizeFrom);
}

/** FFI：`plan_redirect_input(target_pass, from_attachment, to_attachment, usage)`。 */
void ffiRedirectInput(PlanHostContext& context, std::string_view targetPass,
	std::string_view from, std::string_view to, std::string_view usage) {
	if (context.current != nullptr)
		context.current->redirectInput(targetPass, from, to, usage);
}

/** FFI：`plan_has_pass(name)` → bool（base 已有或本次将插）。 */
bool ffiHasPass(PlanHostContext& context, std::string_view name) {
	return context.current != nullptr && context.current->hasPass(name);
}

/** FFI：`plan_active_feature(name)` → bool（本计划输入的 activeFeatures 查询）。 */
bool ffiActiveFeature(PlanHostContext& context, std::string_view name) {
	return context.current != nullptr && context.current->activeFeature(name);
}

/** FFI：`plan_patch_depth_store(anchor)` → bool（把前驱 depth 写者的 storeOp 补成 store）。 */
bool ffiPatchDepthStore(PlanHostContext& context, std::string_view anchor) {
	return context.current != nullptr && context.current->patchDepthStore(anchor);
}

/** FFI：`plan_color_input(pass)` → 场景色输入名；找不到给 `(nil, code)`。 */
lua::ffi::Result<std::string_view, PlanLookupError> ffiColorInput(
	PlanHostContext& context, std::string_view pass) {
	using Lookup = lua::ffi::Result<std::string_view, PlanLookupError>;
	if (context.current == nullptr)
		return Lookup::fail(PlanLookupError::notFound);
	const auto found = context.current->colorInput(pass);
	if (!found)
		return Lookup::fail(PlanLookupError::notFound);
	return Lookup::ok(*found);
}

/** FFI：`plan_refuse(code, message)`（v0 只认三个码；未知码映射 invalidEdit 并在消息里点名）。 */
void ffiRefuse(PlanHostContext& context, std::string_view code, std::string_view message) {
	if (context.current == nullptr)
		return;
	RgRefusalCode mapped = RgRefusalCode::invalidEdit;
	std::string text{message};
	if (code == "missingAnchor")
		mapped = RgRefusalCode::missingAnchor;
	else if (code == "missingRole")
		mapped = RgRefusalCode::missingRole;
	else if (code != "invalidEdit")
		text = "unknown refusal code " + quoted(code)
			+ " (v0 knows missingAnchor/missingRole/invalidEdit): " + text;
	context.current->refuseExplicit(mapped, std::move(text));
}

/** FFI：`plan_pass_count()` → base pass 数 + 本次将插的 pass 数。 */
int64_t ffiPassCount(PlanHostContext& context) {
	if (context.current == nullptr)
		return 0;
	return static_cast<int64_t>(
		context.current->base->passes.size() + context.current->passes.size());
}

/** 注册整份 FFI 面（类型先于用到它的 extern；同一台 State 只注册一次）。 */
void registerPlanFfi(lua::embed::State& state, PlanHostContext& context) {
	state.Scalar<PlanLookupError>("PlanLookupError");
	state.Extern("plan_append_attachment", context, &ffiAppendAttachment);
	state.Extern("plan_insert_pass_before", context, &ffiInsertPassBefore);
	state.Extern("plan_insert_pass_after", context, &ffiInsertPassAfter);
	state.Extern("plan_add_input", context, &ffiAddInput);
	state.Extern("plan_add_output", context, &ffiAddOutput);
	state.Extern("plan_set_compute", context, &ffiSetCompute);
	state.Extern("plan_redirect_input", context, &ffiRedirectInput);
	state.Extern("plan_has_pass", context, &ffiHasPass);
	state.Extern("plan_active_feature", context, &ffiActiveFeature);
	state.Extern("plan_patch_depth_store", context, &ffiPatchDepthStore);
	state.Extern("plan_color_input", context, &ffiColorInput);
	state.Extern("plan_refuse", context, &ffiRefuse);
	state.Extern("plan_pass_count", context, &ffiPassCount);
}

}  // namespace

/**
 * 宿主的实现体：State + plan 函数句柄 + extern context。
 *
 * 成员序承重（同 physics_script）：context 只在 State 活着时被读，plan 句柄的根属于
 * State ⟹ 交换时先放句柄再换 State（`load` 里写死，不靠"句柄不会悬垂"的外部保证）。
 */
struct LuaGraphPlanHost::Impl {
	// 成员序承重（同 physics_script）：context 先声明 ⟹ 最后析构，State 的 __gc 终结器
	// 仍能读到宿主指针；plan 句柄排在 state 之后 ⟹ 先于 State 释放。
	PlanHostContext context;
	std::unique_ptr<lua::embed::State> state;
	lua::embed::LuaFunction plan;

	/** 新建一台已注册 plan FFI 的 State（每次 load 一台；重复注册会因短名重复 abort）。 */
	[[nodiscard]] std::unique_ptr<lua::embed::State> makeState() {
		auto fresh = std::make_unique<lua::embed::State>(lua::embed::Lib::External);
		registerPlanFfi(*fresh, context);
		return fresh;
	}
};

LuaGraphPlanHost::LuaGraphPlanHost() : impl(std::make_unique<Impl>()) {}

LuaGraphPlanHost::~LuaGraphPlanHost() = default;

LuaGraphPlanHost::LuaGraphPlanHost(LuaGraphPlanHost&& other) noexcept = default;

LuaGraphPlanHost& LuaGraphPlanHost::operator=(LuaGraphPlanHost&& other) noexcept = default;

bool LuaGraphPlanHost::load(std::string_view path, std::string& error) {
	error.clear();
	if (!impl) {
		error = "lua graph plan host is not initialized";
		return false;
	}
	std::string source;
	if (!readLuaScript(path, source, error))
		return false;
	// 候选 State 先解析（顶层零副作用）⟹ 失败时旧脚本原样保留。
	auto candidate = impl->makeState();
	candidate->set_budget(kPlanInstructionBudget);
	const std::string chunk = "@" + std::string{path};
	auto result = candidate->run_values(source, chunk);
	if (!result.outcome.ok) {
		error = result.outcome.message;
		if (result.outcome.over_budget)
			error += " (instruction budget exhausted)";
		return false;
	}
	if (result.values.empty() || !result.values.front().is_table()) {
		error = "script must `return { plan = function() ... end }`";
		return false;
	}
	const auto entry = *result.values.front().as_table();
	const auto planValue = entry.get("plan");
	const auto planFunction = planValue.as_function();
	if (!planFunction) {
		error = "script entry table is missing function 'plan'";
		return false;
	}
	// 换入：先把旧句柄的根放掉，再销毁旧 State，最后钉住新句柄。
	impl->plan = {};
	impl->state = std::move(candidate);
	impl->plan = *planFunction;
	return true;
}

RgFeaturePlan LuaGraphPlanHost::evaluate(const RgGraphDesc& base, const RgPlanInput& input,
	std::string& error) {
	error.clear();
	if (!impl || !impl->state || !impl->plan.valid()) {
		error = "lua graph plan host is not loaded";
		RgFeaturePlan refused;
		refused.refusal.code = RgRefusalCode::invalidEdit;
		refused.refusal.feature = "lua_graph_plan";
		refused.refusal.message = error;
		return refused;
	}
	GraphPlanBuilder builder;
	builder.base = &base;
	builder.input = &input;
	impl->context.current = &builder;
	impl->state->set_budget(kPlanInstructionBudget);
	const auto result = impl->state->call(impl->plan);
	impl->context.current = nullptr;
	if (!result.outcome.ok) {
		error = result.outcome.message;
		if (result.outcome.over_budget)
			error += " (instruction budget exhausted)";
		builder.plan.refusal.code = RgRefusalCode::invalidEdit;
		builder.plan.refusal.feature = "lua_graph_plan";
		builder.plan.refusal.message = error;
	}
	return builder.finish();
}

}  // namespace RGL
