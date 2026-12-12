/**
 * lua_graph_plan_builder —— Lua 图 plan 的**对象模型**（W2b-2，2026-12-10）。
 *
 * 为什么重写：S1 的字符串自由函数 API（`plan_append_attachment("water_out", "offscreen", ...)`）
 * 虽然能跑，但把图编辑写成了字符串命令流，既没有利用 lua_cpp 的 Borrowed/Method，也不比
 * 直接写 C++ 好读。本模块把它换成：
 *   - `graph_new()` → `Borrowed<GraphPlan>`；
 *   - `g:new_pass("water", rg.pass.compute)` → `Borrowed<PassBuilder>`；
 *   - `pass:state("water"):input(...):output(...)` → 链式类型化 setter；
 *   - `g:new_attachment(...)` → `Borrowed<AttachmentBuilder>`；
 *   - `g:insert_before(pass, "tonemap")` 消费 pass；
 *   - 枚举走 `Scalar<Enum>` + prelude 常量（`rg.usage.sampleRead`），不再传裸字符串。
 *
 * 生命周期：`GraphPlan` 由宿主在**一次 evaluate** 内持有；`Borrowed` 句柄只活这次调用
 * （lua_cpp 的 epoch 兜底）。Pass/Attachment builder 由 GraphPlan 用 `unique_ptr` 持有，
 * 指针稳定；`insert/append` 消费后置 consumed，再调用 setter 静默 no-op（图已落地）。
 */

export module lua_graph_plan_builder;

import rlstd;
import render_graph;                   // RgGraphDesc / desc / op 类型
import render_graph_features;          // RgRefusalCode
import render_graph_feature_compiler;  // RgFeaturePlan / RgPlanInput
import lua.embed;                      // Borrowed / Result

namespace RGL {

using lua::ffi::Borrowed;

/** `color_input` 的失败码（`Result` 的 E；Lua 侧拿到 `(nil, code)`）。 */
export enum class PlanLookupError : int32_t { notFound = 1 };

export class GraphPlan;

/**
 * 一条待完成 pass 的类型化 builder。方法返回自身借用句柄，可链式调用：
 * `pass:state("water"):input("scene_hdr", rg.usage.sampleRead)`。
 * `insert_before/after` 消费它；消费后 setter 不再改变图（避免"改了但没落地"的假象）。
 */
export class PassBuilder {
  public:
	/** 设 RenderState 名（draw/light 必填；compute 用 state 名）。 */
	Borrowed<PassBuilder> state(std::string_view name);
	/** 设条目变体名（空 = 用 state）。 */
	Borrowed<PassBuilder> entry_state(std::string_view name);
	/** 设 FrameDrawList 段名（drawMesh 必填）。 */
	Borrowed<PassBuilder> draw_source(std::string_view name);
	/** compute 工作组尺寸（三轴 ≥1）。 */
	Borrowed<PassBuilder> workgroup(int64_t x, int64_t y, int64_t z);
	/** compute dispatch 尺寸来源（必须命中本 pass 的 storageImageWrite 输出）。 */
	Borrowed<PassBuilder> size_from(std::string_view attachment);
	/** 追加一条读边（附件必须已在 base 或本 plan 的 new_attachment 里）。 */
	Borrowed<PassBuilder> input(std::string_view attachment, RgUsage usage);
	/** 追加一条写边（load/store 是类型化枚举；compute 输出用 storageImageWrite）。 */
	Borrowed<PassBuilder> output(std::string_view attachment, RgUsage usage, RgLoadOp load,
		RgStoreOp store);
	/** 设 pass 的 viewport/renderArea 子矩形（{0,0,0,0} = 跟随渲染区域）。 */
	Borrowed<PassBuilder> viewport(int64_t x, int64_t y, int64_t w, int64_t h);

	/**
	 * 构造一条 pass builder（GraphPlan 调用；脚本不直接构造）。
	 * @param planOwner 拥有本 builder 的 GraphPlan
	 * @param name pass 名
	 * @param kind pass 种类
	 */
	PassBuilder(GraphPlan& planOwner, std::string name, RgPassKind kind);
	/** 取走 desc 并标记已消费（GraphPlan 的 insert 调用；二次取走 = 空 desc）。 */
	[[nodiscard]] RgPassDesc take();
	/** @return 是否已被 insert 消费 */
	[[nodiscard]] bool is_consumed() const { return consumed; }

  private:
	GraphPlan* owner = nullptr;
	RgPassDesc desc;
	bool consumed = false;
};

/** 一条待 append 附件的类型化 builder。 */
export class AttachmentBuilder {
  public:
	/** storageImage=true（compute 输出必须置真；仅 offscreen）。 */
	Borrowed<AttachmentBuilder> storage_image(bool on);
	/** 跟随窗口的缩放档（0 = 关闭；仅 offscreen）。 */
	Borrowed<AttachmentBuilder> extent_scale(double scale);
	/** 跨帧历史附件（TAA 类）。 */
	Borrowed<AttachmentBuilder> history(bool on);
	/** 预规划占位附件（reserved）。 */
	Borrowed<AttachmentBuilder> reserved(bool on);

	/**
	 * 构造一条附件 builder（GraphPlan 调用；脚本不直接构造）。
	 * @param name 附件名
	 * @param kind 附件种类
	 * @param format 格式名（词表同 compileRenderGraph）
	 */
	AttachmentBuilder(std::string name, RgAttachmentKind kind, std::string_view format);
	/** 取走 desc 并标记已消费（GraphPlan 的 append 调用）。 */
	[[nodiscard]] RgAttachmentDesc take();
	/** @return 是否已被 append 消费 */
	[[nodiscard]] bool is_consumed() const { return consumed; }
	/** @return 附件名（GraphPlan 做输入/输出引用校验用） */
	[[nodiscard]] std::string_view name() const { return desc.name; }
	/** @return 只读 desc（GraphPlan 校验 kind/format 用） */
	[[nodiscard]] const RgAttachmentDesc& desc_view() const { return desc; }

  private:
	RgAttachmentDesc desc;
	bool consumed = false;
};

/**
 * 一次 plan 调用的宿主侧累积器。由 `graph_new()` 以 `Borrowed<GraphPlan>` 交给脚本；
 * 宿主在 `evaluate` 结束后调 `finish()` 取 `RgFeaturePlan`。
 */
export class GraphPlan {
  public:
	/**
	 * @param base 当前工作图（只读；查询/前驱 depth 写者从这里读）
	 * @param input 计划输入（activeFeatures 查询）
	 */
	GraphPlan(const RgGraphDesc& base, const RgPlanInput& input);

	/** 新建一条 pass builder（未落地；`insert_before/after` 才落地）。 */
	Borrowed<PassBuilder> new_pass(std::string_view name, RgPassKind kind);
	/** 新建一条附件 builder（未落地；`append` 才落地）。 */
	Borrowed<AttachmentBuilder> new_attachment(std::string_view name, RgAttachmentKind kind,
		std::string_view format);
	/** 把附件追加到图末（消费 builder）。 */
	void append(Borrowed<AttachmentBuilder> attachment);
	/** 在 anchor 前插入 pass（消费 builder）。 */
	void insert_before(Borrowed<PassBuilder> pass, std::string_view anchor);
	/** 在 anchor 后插入 pass（消费 builder）。 */
	void insert_after(Borrowed<PassBuilder> pass, std::string_view anchor);
	/** 把 targetPass 的一条输入从 from 改到 to。 */
	void redirect_input(std::string_view targetPass, std::string_view from,
		std::string_view to, RgUsage usage);
	/** 给 targetPass 追加一条输入边。 */
	void append_input(std::string_view targetPass, std::string_view attachment, RgUsage usage);
	/** 改别的 pass 的 storeOp（直接 op；applyFeaturePlan 裁决目标是否存在）。 */
	void patch_store_op(std::string_view targetPass, std::string_view targetAttachment,
		RgUsage usage, RgStoreOp store);
	/**
	 * 把 anchor 之前最近一个 depthWrite 的 storeOp 补成 store（plan 视角，含本 plan 将插的
	 * pass）；返回 false = 没找到。
	 */
	bool patch_depth_store(std::string_view anchor);
	/** activeFeatures 里有没有该 id（v0 互斥门在 Lua 侧判）。 */
	[[nodiscard]] bool active_feature(std::string_view feature) const;
	/** 图里有没有该 pass（base 已有或本 plan 将插）。 */
	[[nodiscard]] bool has_pass(std::string_view pass) const;
	/** 图里有没有该附件（base、已 append、或本 plan 建过的 builder）。 */
	[[nodiscard]] bool has_attachment(std::string_view attachment) const;
	/**
	 * 某 pass 的场景色输入（plan 视角：base + 本 plan 将插的 pass + 已排队的改道）；
	 * 找不到 = `(nil, notFound)`。
	 */
	[[nodiscard]] lua::ffi::Result<std::string_view, PlanLookupError> color_input(
		std::string_view pass) const;
	/** base pass 数 + 本 plan 将插的 pass 数。 */
	[[nodiscard]] int64_t pass_count() const;
	/** 显式拒绝（覆盖此前自动拒绝）。 */
	void refuse(RgRefusalCode code, std::string_view message);
	/**
	 * 宿主出口：附件（调用序）→ pass（创建序）→ 直接 op（patch）→ redirect。
	 * patch 排在 pass 之后：补丁可能指向本 plan 刚插入的 pass。
	 */
	[[nodiscard]] RgFeaturePlan finish() const;

	/** 首条自动拒绝生效；后续自动拒绝不覆盖更早的归因（显式 refuse 可覆盖）。 */
	void refuseOnce(RgRefusalCode code, std::string message);
	/** 附件名 → 声明（base + 已 append + 本 plan 建过的 builder；不存在 = nullptr）。 */
	[[nodiscard]] const RgAttachmentDesc* findAttachment(std::string_view name) const;

  private:
	/** 一条待落地 pass（insert op 在 finish 时成型）。 */
	struct PendingPass {
		RgPassDesc desc;       ///< pass 声明
		std::string anchor;    ///< 锚点 pass 名
		bool before = true;    ///< true = insert before
	};

	/**
	 * plan 视角下的 pass 顺序：base 顺序 + 按调用序模拟 insert（与 applyFeaturePlan
	 * 的「逐条插在锚点前/后」一致）。查询（color_input / patch_depth_store）用它，
	 * 避免「has_pass 说有、别的查询说没有」。
	 */
	[[nodiscard]] std::vector<const RgPassDesc*> orderedPasses() const;
	/** 一条 pass 的第一条场景色输入（找不到 = 空）。 */
	[[nodiscard]] std::string_view firstColorInput(const RgPassDesc& pass) const;
	/** 把已排队的改道 / 追加输入按调用序重放到 current 上。 */
	[[nodiscard]] std::string_view replayInputEdits(std::string_view pass,
		std::string_view current) const;

	const RgGraphDesc* base = nullptr;
	const RgPlanInput* input = nullptr;
	RgFeaturePlan plan;
	std::vector<std::unique_ptr<PassBuilder>> passBuilders;
	std::vector<std::unique_ptr<AttachmentBuilder>> attachmentBuilders;
	std::vector<RgAttachmentDesc> attachments;
	std::vector<PendingPass> pendingPasses;
	std::vector<RgEditOp> redirects;
};

// ── 方法定义（GraphPlan 完整类型之后；PassBuilder 的 setter 需要调 owner 的校验）──

inline PassBuilder::PassBuilder(GraphPlan& planOwner, std::string name, RgPassKind kind)
	: owner(&planOwner) {
	desc.name = std::move(name);
	desc.kind = kind;
}

inline RgPassDesc PassBuilder::take() {
	consumed = true;
	return std::move(desc);
}

inline Borrowed<PassBuilder> PassBuilder::state(std::string_view name) {
	if (!consumed)
		desc.state = std::string{name};
	return Borrowed<PassBuilder>{this};
}

inline Borrowed<PassBuilder> PassBuilder::entry_state(std::string_view name) {
	if (!consumed)
		desc.entryState = std::string{name};
	return Borrowed<PassBuilder>{this};
}

inline Borrowed<PassBuilder> PassBuilder::draw_source(std::string_view name) {
	if (!consumed)
		desc.drawSource = std::string{name};
	return Borrowed<PassBuilder>{this};
}

inline Borrowed<PassBuilder> PassBuilder::workgroup(int64_t x, int64_t y, int64_t z) {
	if (!consumed) {
		if (desc.kind != RgPassKind::compute) {
			owner->refuseOnce(RgRefusalCode::invalidEdit,
				"PassBuilder.workgroup: pass '" + desc.name + "' is not compute");
		} else if (x < 1 || y < 1 || z < 1) {
			owner->refuseOnce(RgRefusalCode::invalidEdit,
				"PassBuilder.workgroup: axes must be >= 1");
		} else {
			desc.compute.workgroup = {static_cast<uint32_t>(x), static_cast<uint32_t>(y),
				static_cast<uint32_t>(z)};
		}
	}
	return Borrowed<PassBuilder>{this};
}

inline Borrowed<PassBuilder> PassBuilder::size_from(std::string_view attachment) {
	if (!consumed) {
		if (desc.kind != RgPassKind::compute)
			owner->refuseOnce(RgRefusalCode::invalidEdit,
				"PassBuilder.size_from: pass '" + desc.name + "' is not compute");
		else if (attachment.empty())
			owner->refuseOnce(RgRefusalCode::invalidEdit,
				"PassBuilder.size_from: attachment name must be non-empty");
		else {
			desc.compute.dispatch = RgComputeDispatch::imageExtent;
			desc.compute.sizeFrom = std::string{attachment};
		}
	}
	return Borrowed<PassBuilder>{this};
}

inline Borrowed<PassBuilder> PassBuilder::input(std::string_view attachment, RgUsage usage) {
	if (!consumed) {
		if (owner->findAttachment(attachment) == nullptr)
			owner->refuseOnce(RgRefusalCode::invalidEdit,
				"PassBuilder.input: attachment '" + std::string{attachment}
					+ "' is not in the base graph or created by this plan");
		else
			desc.inputs.push_back(
				RgPassAttachment{.attachment = std::string{attachment}, .usage = usage});
	}
	return Borrowed<PassBuilder>{this};
}

inline Borrowed<PassBuilder> PassBuilder::output(std::string_view attachment, RgUsage usage,
	RgLoadOp load, RgStoreOp store) {
	if (!consumed) {
		if (owner->findAttachment(attachment) == nullptr)
			owner->refuseOnce(RgRefusalCode::invalidEdit,
				"PassBuilder.output: attachment '" + std::string{attachment}
					+ "' is not in the base graph or created by this plan");
		else
			desc.outputs.push_back(RgPassAttachment{.attachment = std::string{attachment},
				.usage = usage, .loadOp = load, .storeOp = store});
	}
	return Borrowed<PassBuilder>{this};
}

inline Borrowed<PassBuilder> PassBuilder::viewport(int64_t x, int64_t y, int64_t w, int64_t h) {
	if (!consumed) {
		if (x < 0 || y < 0 || w < 0 || h < 0)
			owner->refuseOnce(RgRefusalCode::invalidEdit,
				"PassBuilder.viewport: negative values are invalid");
		else
			desc.viewport = {static_cast<uint32_t>(x), static_cast<uint32_t>(y),
				static_cast<uint32_t>(w), static_cast<uint32_t>(h)};
	}
	return Borrowed<PassBuilder>{this};
}

inline AttachmentBuilder::AttachmentBuilder(std::string name, RgAttachmentKind kind,
	std::string_view format) {
	desc.name = std::move(name);
	desc.kind = kind;
	desc.format = std::string{format};
}

inline RgAttachmentDesc AttachmentBuilder::take() {
	consumed = true;
	return std::move(desc);
}

inline Borrowed<AttachmentBuilder> AttachmentBuilder::storage_image(bool on) {
	if (!consumed)
		desc.storageImage = on;
	return Borrowed<AttachmentBuilder>{this};
}

inline Borrowed<AttachmentBuilder> AttachmentBuilder::extent_scale(double scale) {
	if (!consumed)
		desc.extentScale = static_cast<float>(scale);
	return Borrowed<AttachmentBuilder>{this};
}

inline Borrowed<AttachmentBuilder> AttachmentBuilder::history(bool on) {
	if (!consumed)
		desc.history = on;
	return Borrowed<AttachmentBuilder>{this};
}

inline Borrowed<AttachmentBuilder> AttachmentBuilder::reserved(bool on) {
	if (!consumed)
		desc.reserved = on;
	return Borrowed<AttachmentBuilder>{this};
}

inline GraphPlan::GraphPlan(const RgGraphDesc& baseDesc, const RgPlanInput& planInput)
	: base(&baseDesc), input(&planInput) {}

inline void GraphPlan::refuseOnce(RgRefusalCode code, std::string message) {
	if (plan.refusal.refused())
		return;
	plan.refusal.code = code;
	plan.refusal.feature = "lua_graph_plan";
	plan.refusal.message = std::move(message);
}

inline const RgAttachmentDesc* GraphPlan::findAttachment(std::string_view name) const {
	for (const auto& attachment : base->attachments)
		if (attachment.name == name)
			return &attachment;
	for (const auto& attachment : attachments)
		if (attachment.name == name)
			return &attachment;
	for (const auto& builder : attachmentBuilders)
		if (!builder->is_consumed() && builder->name() == name)
			return &builder->desc_view();
	return nullptr;
}

inline Borrowed<PassBuilder> GraphPlan::new_pass(std::string_view name, RgPassKind kind) {
	auto builder = std::make_unique<PassBuilder>(*this, std::string{name}, kind);
	auto* raw = builder.get();
	passBuilders.push_back(std::move(builder));
	return Borrowed<PassBuilder>{raw};
}

inline Borrowed<AttachmentBuilder> GraphPlan::new_attachment(std::string_view name,
	RgAttachmentKind kind, std::string_view format) {
	auto builder = std::make_unique<AttachmentBuilder>(std::string{name}, kind, format);
	auto* raw = builder.get();
	attachmentBuilders.push_back(std::move(builder));
	return Borrowed<AttachmentBuilder>{raw};
}

inline void GraphPlan::append(Borrowed<AttachmentBuilder> attachment) {
	if (attachment.p == nullptr || attachment.p->is_consumed()) {
		refuseOnce(RgRefusalCode::invalidEdit, "GraphPlan.append: null or already appended attachment");
		return;
	}
	attachments.push_back(attachment.p->take());
}

inline void GraphPlan::insert_before(Borrowed<PassBuilder> pass, std::string_view anchor) {
	if (pass.p == nullptr || pass.p->is_consumed()) {
		refuseOnce(RgRefusalCode::invalidEdit, "GraphPlan.insert_before: null or already inserted pass");
		return;
	}
	pendingPasses.push_back(
		PendingPass{.desc = pass.p->take(), .anchor = std::string{anchor}, .before = true});
}

inline void GraphPlan::insert_after(Borrowed<PassBuilder> pass, std::string_view anchor) {
	if (pass.p == nullptr || pass.p->is_consumed()) {
		refuseOnce(RgRefusalCode::invalidEdit, "GraphPlan.insert_after: null or already inserted pass");
		return;
	}
	pendingPasses.push_back(
		PendingPass{.desc = pass.p->take(), .anchor = std::string{anchor}, .before = false});
}

inline void GraphPlan::redirect_input(std::string_view targetPass, std::string_view from,
	std::string_view to, RgUsage usage) {
	redirects.push_back(RgEditOp{.kind = RgEditOpKind::redirectInput,
		.targetPass = std::string{targetPass}, .fromAttachment = std::string{from},
		.toAttachment = std::string{to}, .usage = usage});
}

inline void GraphPlan::append_input(std::string_view targetPass, std::string_view attachment,
	RgUsage usage) {
	redirects.push_back(RgEditOp{.kind = RgEditOpKind::appendInput,
		.targetPass = std::string{targetPass},
		.input = RgPassAttachment{.attachment = std::string{attachment}, .usage = usage}});
}

inline void GraphPlan::patch_store_op(std::string_view targetPass, std::string_view targetAttachment,
	RgUsage usage, RgStoreOp store) {
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::patchStoreOp,
		.targetPass = std::string{targetPass}, .targetAttachment = std::string{targetAttachment},
		.usage = usage, .storeOp = store});
}

inline bool GraphPlan::patch_depth_store(std::string_view anchor) {
	const std::vector<const RgPassDesc*> order = orderedPasses();
	const auto anchorIt = std::ranges::find_if(order,
		[&](const RgPassDesc* pass) { return pass->name == anchor; });
	if (anchorIt == order.end())
		return false;
	const size_t anchorIdx = static_cast<size_t>(anchorIt - order.begin());
	for (size_t i = anchorIdx; i-- > 0;) {
		for (const auto& out : order[i]->outputs) {
			if (out.usage != RgUsage::depthWrite)
				continue;
			plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::patchStoreOp,
				.targetPass = order[i]->name, .targetAttachment = out.attachment,
				.usage = RgUsage::depthWrite, .storeOp = RgStoreOp::store});
			return true;
		}
	}
	return false;
}

inline bool GraphPlan::active_feature(std::string_view feature) const {
	if (input == nullptr)
		return false;
	for (const auto& active : input->activeFeatures)
		if (active == feature)
			return true;
	return false;
}

inline bool GraphPlan::has_pass(std::string_view pass) const {
	for (const auto& basePass : base->passes)
		if (basePass.name == pass)
			return true;
	for (const auto& pending : pendingPasses)
		if (pending.desc.name == pass)
			return true;
	return false;
}

inline bool GraphPlan::has_attachment(std::string_view attachment) const {
	return findAttachment(attachment) != nullptr;
}

inline std::vector<const RgPassDesc*> GraphPlan::orderedPasses() const {
	std::vector<const RgPassDesc*> order;
	order.reserve(base->passes.size() + pendingPasses.size());
	for (const auto& pass : base->passes)
		order.push_back(&pass);
	for (const auto& pending : pendingPasses) {
		const auto anchor = std::ranges::find_if(order,
			[&](const RgPassDesc* pass) { return pass->name == pending.anchor; });
		if (anchor == order.end()) {
			// 锚点不存在：apply 会 missingAnchor；查询先放末尾，不让它凭空消失。
			order.push_back(&pending.desc);
			continue;
		}
		const auto at = anchor - order.begin() + (pending.before ? 0 : 1);
		order.insert(order.begin() + at, &pending.desc);
	}
	return order;
}

inline std::string_view GraphPlan::firstColorInput(const RgPassDesc& pass) const {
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
	return {};
}

inline std::string_view GraphPlan::replayInputEdits(std::string_view pass,
	std::string_view current) const {
	// 已排队的改道按调用序重放：查询看到的是 plan 落图后的输入。
	for (const RgEditOp& op : redirects) {
		if (op.targetPass != pass || op.usage != RgUsage::sampleRead)
			continue;
		if (op.kind == RgEditOpKind::redirectInput && op.fromAttachment == current) {
			current = op.toAttachment;
		} else if (op.kind == RgEditOpKind::appendInput && current.empty()) {
			const RgAttachmentDesc* attachment = findAttachment(op.input.attachment);
			if (attachment != nullptr
				&& (attachment->kind == RgAttachmentKind::offscreen
					|| attachment->kind == RgAttachmentKind::swapchain))
				current = op.input.attachment;
		}
	}
	return current;
}

inline lua::ffi::Result<std::string_view, PlanLookupError> GraphPlan::color_input(
	std::string_view pass) const {
	using Lookup = lua::ffi::Result<std::string_view, PlanLookupError>;
	const RgPassDesc* found = nullptr;
	for (const RgPassDesc* candidate : orderedPasses())
		if (candidate->name == pass) {
			found = candidate;
			break;
		}
	if (found == nullptr)
		return Lookup::fail(PlanLookupError::notFound);
	const std::string_view current = replayInputEdits(pass, firstColorInput(*found));
	if (current.empty())
		return Lookup::fail(PlanLookupError::notFound);
	return Lookup::ok(current);
}

inline int64_t GraphPlan::pass_count() const {
	return static_cast<int64_t>(base->passes.size() + pendingPasses.size());
}

inline void GraphPlan::refuse(RgRefusalCode code, std::string_view message) {
	plan.refusal.code = code;
	plan.refusal.feature = "lua_graph_plan";
	plan.refusal.message = std::string{message};
}

inline RgFeaturePlan GraphPlan::finish() const {
	RgFeaturePlan out;
	out.refusal = plan.refusal;
	out.ops.reserve(attachments.size() + pendingPasses.size() + plan.ops.size()
		+ redirects.size());
	for (const auto& attachment : attachments)
		out.ops.push_back(
			RgEditOp{.kind = RgEditOpKind::appendAttachment, .attachment = attachment});
	for (const auto& pass : pendingPasses) {
		RgEditOp op;
		op.kind = pass.before ? RgEditOpKind::insertPassBefore : RgEditOpKind::insertPassAfter;
		op.pass = pass.desc;
		op.anchor = pass.anchor;
		out.ops.push_back(std::move(op));
	}
	// patch 排在 insert 之后：补丁可能指向本 plan 刚插入的 pass（apply 逐条执行）。
	out.ops.insert(out.ops.end(), plan.ops.begin(), plan.ops.end());
	for (const auto& redirect : redirects)
		out.ops.push_back(redirect);
	return out;
}

}  // namespace RGL
