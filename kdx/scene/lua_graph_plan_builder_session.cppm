/**
 * lua_graph_plan_builder:session —— `GraphPlan` 一次 plan 调用的**图编辑会话**方法体
 * （op 排队 / 计划视角查询 / finish / 会话句柄表）。
 *
 * ## 为什么是一条独立缝（判据 = 职责边界 + import 闭包预算）
 * 主接口 `lua_graph_plan_builder` 只做声明（不 inline 方法体、不 import
 * `render_graph_feature_compiler`）：闭包预算因此从 43 降到 42，给 P2 新增的 `math_view`
 * （ExtentSpec / ViewSpecId）腾出 1 个名额、仍贴基线 43。本分区只装「plan 会话怎么排队
 * 与查询」（需要 applyFeaturePlan 的计划视角 + 句柄表）；`materialize_*` / `add_*` 住
 * 兄弟分区 `:materialize`（依赖 math_view_catalog，职责 = 从目录单源落图）；两类 builder
 * 的 setter 住 `:pass` / `:attachment`。
 */
module lua_graph_plan_builder:session;

import lua_graph_plan_builder;  // clang 不给分区实现单元隐式 import 主接口——必须显式
import kdxstd;
import render_graph;
import render_graph_features;
import render_graph_feature_compiler;  // applyFeaturePlan（计划视角的唯一权威）
import lua.embed;

namespace Knodax {

GraphPlan::GraphPlan(const RgGraphDesc& baseDesc, const RgPlanInput& planInput)
	: base(&baseDesc), input(&planInput) {}

void GraphPlan::refuseOnce(RgRefusalCode code, std::string message) {
	if (plan.refusal.refused())
		return;
	plan.refusal.code = code;
	plan.refusal.feature = "lua_graph_plan";
	plan.refusal.message = std::move(message);
}

const RgAttachmentDesc* GraphPlan::findAttachment(std::string_view name) const {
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

Borrowed<PassBuilder> GraphPlan::new_pass(std::string_view name, RgPassKind kind) {
	auto builder = std::make_unique<PassBuilder>(*this, std::string{name}, kind);
	auto* raw = builder.get();
	passBuilders.push_back(std::move(builder));
	return Borrowed<PassBuilder>{raw};
}

Borrowed<AttachmentBuilder> GraphPlan::new_attachment(std::string_view name,
	RgAttachmentKind kind) {
	auto builder = std::make_unique<AttachmentBuilder>(*this, std::string{name}, kind);
	auto* raw = builder.get();
	attachmentBuilders.push_back(std::move(builder));
	return Borrowed<AttachmentBuilder>{raw};
}

void GraphPlan::append(Borrowed<AttachmentBuilder> attachment) {
	if (attachment.p == nullptr || attachment.p->is_consumed()) {
		refuseOnce(RgRefusalCode::invalidEdit, "GraphPlan.append: null or already appended attachment");
		return;
	}
	attachments.push_back(attachment.p->take());
}

void GraphPlan::insert_before(Borrowed<PassBuilder> pass, std::string_view anchor) {
	if (pass.p == nullptr || pass.p->is_consumed()) {
		refuseOnce(RgRefusalCode::invalidEdit, "GraphPlan.insert_before: null or already inserted pass");
		return;
	}
	pendingPasses.push_back(
		PendingPass{.desc = pass.p->take(), .anchor = std::string{anchor}, .before = true});
}

void GraphPlan::insert_after(Borrowed<PassBuilder> pass, std::string_view anchor) {
	if (pass.p == nullptr || pass.p->is_consumed()) {
		refuseOnce(RgRefusalCode::invalidEdit, "GraphPlan.insert_after: null or already inserted pass");
		return;
	}
	pendingPasses.push_back(
		PendingPass{.desc = pass.p->take(), .anchor = std::string{anchor}, .before = false});
}

void GraphPlan::append_pass(Borrowed<PassBuilder> pass) {
	if (pass.p == nullptr || pass.p->is_consumed()) {
		refuseOnce(RgRefusalCode::invalidEdit, "GraphPlan.append_pass: null or already inserted pass");
		return;
	}
	pendingPasses.push_back(PendingPass{.desc = pass.p->take(), .append = true});
}

void GraphPlan::redirect_input(std::string_view targetPass, std::string_view from,
	std::string_view to, RgUsage usage) {
	redirects.push_back(RgEditOp{.kind = RgEditOpKind::redirectInput,
		.targetPass = std::string{targetPass}, .fromAttachment = std::string{from},
		.toAttachment = std::string{to}, .usage = usage});
}

void GraphPlan::append_input(std::string_view targetPass, std::string_view attachment,
	RgUsage usage) {
	redirects.push_back(RgEditOp{.kind = RgEditOpKind::appendInput,
		.targetPass = std::string{targetPass},
		.input = RgPassAttachment{.attachment = std::string{attachment}, .usage = usage}});
}

void GraphPlan::patch_store_op(std::string_view targetPass, std::string_view targetAttachment,
	RgUsage usage, RgStoreOp store) {
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::patchStoreOp,
		.targetPass = std::string{targetPass}, .targetAttachment = std::string{targetAttachment},
		.usage = usage, .storeOp = store});
}

bool GraphPlan::patch_depth_store(std::string_view anchor) {
	const RgGraphDesc view = planView();
	size_t anchorIdx = view.passes.size();
	for (size_t i = 0; i < view.passes.size(); ++i)
		if (view.passes[i].name == anchor) {
			anchorIdx = i;
			break;
		}
	if (anchorIdx == view.passes.size())
		return false;
	for (size_t i = anchorIdx; i-- > 0;) {
		for (const auto& out : view.passes[i].outputs) {
			if (out.usage != RgUsage::depthWrite)
				continue;
			plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::patchStoreOp,
				.targetPass = view.passes[i].name, .targetAttachment = out.attachment,
				.usage = RgUsage::depthWrite, .storeOp = RgStoreOp::store});
			return true;
		}
	}
	return false;
}

bool GraphPlan::active_feature(std::string_view feature) const {
	if (input == nullptr)
		return false;
	for (const auto& active : input->activeFeatures)
		if (active == feature)
			return true;
	return false;
}

bool GraphPlan::backprop() const { return input != nullptr && input->backprop; }

bool GraphPlan::has_pass(std::string_view pass) const {
	const RgGraphDesc view = planView();
	return std::ranges::any_of(view.passes,
		[&](const RgPassDesc& candidate) { return candidate.name == pass; });
}

bool GraphPlan::has_attachment(std::string_view attachment) const {
	const RgGraphDesc view = planView();
	return std::ranges::any_of(view.attachments,
		[&](const RgAttachmentDesc& candidate) { return candidate.name == attachment; });
}

Result<std::string_view, PlanLookupError> GraphPlan::color_input(
	std::string_view pass) const {
	using Lookup = Result<std::string_view, PlanLookupError>;
	const RgGraphDesc view = planView();
	for (const auto& candidate : view.passes) {
		if (candidate.name != pass)
			continue;
		for (const auto& in : candidate.inputs) {
			if (in.usage != RgUsage::sampleRead)
				continue;
			const auto attachment = std::ranges::find_if(view.attachments,
				[&](const RgAttachmentDesc& a) { return a.name == in.attachment; });
			if (attachment == view.attachments.end())
				continue;
			if (attachment->kind == RgAttachmentKind::offscreen
				|| attachment->kind == RgAttachmentKind::swapchain) {
				scratchName = in.attachment;  // 别返回局部 view 的成员（见 scratchName）
				return Lookup::ok(scratchName);
			}
		}
		return Lookup::fail(PlanLookupError::notFound);
	}
	return Lookup::fail(PlanLookupError::notFound);
}

/** 在 plan 输入参数里按名字取字段；没有 = notFound（不补 schema 默认值）。
 *  住模块命名空间而不是匿名空间：导出的 inline 方法要调它（TU-local 不许暴露）。 */
template <class T, class Pick>
Result<T, PlanLookupError> lookupParam(const RgPlanInput* input, std::string_view name,
	Pick pick) {
	using Lookup = Result<T, PlanLookupError>;
	if (input != nullptr)
		for (const RgParamValue& value : input->params)
			if (value.name == name)
				return Lookup::ok(pick(value));
	return Lookup::fail(PlanLookupError::notFound);
}

Result<double, PlanLookupError> GraphPlan::param_number(std::string_view name) const {
	return lookupParam<double>(input, name, [](const RgParamValue& v) { return v.number; });
}

Result<bool, PlanLookupError> GraphPlan::param_bool(std::string_view name) const {
	return lookupParam<bool>(input, name, [](const RgParamValue& v) { return v.boolean; });
}

Result<std::string_view, PlanLookupError> GraphPlan::param_text(std::string_view name) const {
	// 显式返回 string_view：按值返回 std::string 会在 ok() 之后悬空（实测读到空串）。
	return lookupParam<std::string_view>(input, name,
		[](const RgParamValue& v) -> std::string_view { return v.text; });
}

int64_t GraphPlan::pass_count() const {
	return static_cast<int64_t>(planView().passes.size());
}

Result<std::string_view, PlanLookupError> GraphPlan::swapchain_color_consumer() const {
	using Lookup = Result<std::string_view, PlanLookupError>;
	const RgGraphDesc view = planView();
	const auto index = swapchainColorConsumerIndex(view);
	if (!index)
		return Lookup::fail(PlanLookupError::notFound);
	scratchName = view.passes[*index].name;
	return Lookup::ok(scratchName);
}

Result<std::string_view, PlanLookupError> GraphPlan::deferred_light() const {
	using Lookup = Result<std::string_view, PlanLookupError>;
	const RgGraphDesc view = planView();
	const auto index = rgDeferredLightIndex(view);
	if (!index)
		return Lookup::fail(PlanLookupError::notFound);
	scratchName = view.passes[*index].name;
	return Lookup::ok(scratchName);
}

bool GraphPlan::has_gbuffer_contract() const {
	return rgGBufferContractHeld(planView());
}

std::string_view GraphPlan::depth_source(std::string_view anchor) const {
	const RgGraphDesc view = planView();
	const auto pass = std::ranges::find_if(
		view.passes, [&](const RgPassDesc& p) { return p.name == anchor; });
	// 找不到 anchor 时从图尾扫（与 anchor 在图末同义）；只回答名字，不发 op。
	for (size_t i = static_cast<size_t>(pass - view.passes.begin()); i-- > 0;)
		for (const RgPassAttachment& out : view.passes[i].outputs)
			if (out.usage == RgUsage::depthWrite) {
				scratchName = out.attachment;
				return scratchName;
			}
	scratchName = kDepthName;
	return scratchName;
}

bool GraphPlan::has_input(std::string_view targetPass, std::string_view attachment,
	RgUsage usage) const {
	const RgGraphDesc view = planView();
	const auto pass = std::ranges::find_if(
		view.passes, [&](const RgPassDesc& p) { return p.name == targetPass; });
	return pass != view.passes.end() && std::ranges::any_of(pass->inputs,
		[&](const RgPassAttachment& in) {
			return in.attachment == attachment && in.usage == usage;
		});
}

void GraphPlan::refuse(RgRefusalCode code, std::string_view message) {
	plan.refusal.code = code;
	plan.refusal.feature = "lua_graph_plan";
	plan.refusal.message = std::string{message};
}

// ── 会话句柄表（懒签发；id = 下标 + 1，0 恒非法）────────────────────────────────

bool GraphPlan::lookupImageName(ImageId id, std::string_view& out) const {
	const auto raw = static_cast<uint32_t>(id);
	if (raw == 0u || raw > imageIdNames.size())
		return false;
	out = imageIdNames[raw - 1u];
	return true;
}

bool GraphPlan::lookupBufferName(BufferId id, std::string_view& out) const {
	const auto raw = static_cast<uint32_t>(id);
	if (raw == 0u || raw > bufferIdNames.size())
		return false;
	out = bufferIdNames[raw - 1u];
	return true;
}

bool GraphPlan::lookupPassName(PassId id, std::string_view& out) const {
	const auto raw = static_cast<uint32_t>(id);
	if (raw == 0u || raw > passIdNames.size())
		return false;
	out = passIdNames[raw - 1u];
	return true;
}

namespace {

/** 句柄表通用签发：同名复用已发号，否则追加一个 id = 下标 + 1 的新号。 */
template <class Id>
Id internHandleName(std::vector<std::string>& names, std::string_view name) {
	for (size_t i = 0; i < names.size(); ++i)
		if (names[i] == name)
			return static_cast<Id>(static_cast<uint32_t>(i) + 1u);
	names.emplace_back(name);
	return static_cast<Id>(static_cast<uint32_t>(names.size()));
}

}  // namespace

ImageId GraphPlan::internImage(std::string_view name) const {
	return internHandleName<ImageId>(imageIdNames, name);
}

BufferId GraphPlan::internBuffer(std::string_view name) const {
	return internHandleName<BufferId>(bufferIdNames, name);
}

PassId GraphPlan::internPass(std::string_view name) const {
	return internHandleName<PassId>(passIdNames, name);
}

Result<ImageId, PlanLookupError> GraphPlan::find_image(std::string_view name) const {
	const RgAttachmentDesc* attachment = findAttachment(name);
	if (attachment == nullptr || attachment->kind == RgAttachmentKind::buffer
		|| attachment->kind == RgAttachmentKind::accelerationStructure)
		return Result<ImageId, PlanLookupError>::fail(PlanLookupError::notFound);
	return Result<ImageId, PlanLookupError>::ok(internImage(name));
}

Result<BufferId, PlanLookupError> GraphPlan::find_buffer(std::string_view name) const {
	const RgAttachmentDesc* attachment = findAttachment(name);
	if (attachment == nullptr || attachment->kind != RgAttachmentKind::buffer)
		return Result<BufferId, PlanLookupError>::fail(PlanLookupError::notFound);
	return Result<BufferId, PlanLookupError>::ok(internBuffer(name));
}

Result<PassId, PlanLookupError> GraphPlan::find_pass(std::string_view name) const {
	const RgGraphDesc view = planView();
	const bool present = std::ranges::any_of(view.passes,
		[&](const RgPassDesc& p) { return p.name == name; });
	if (!present)
		return Result<PassId, PlanLookupError>::fail(PlanLookupError::notFound);
	return Result<PassId, PlanLookupError>::ok(internPass(name));
}

Result<ImageId, PlanLookupError> GraphPlan::color_input_id(PassId pass) const {
	std::string_view passName;
	if (!lookupPassName(pass, passName))
		return Result<ImageId, PlanLookupError>::fail(PlanLookupError::notFound);
	const auto input = color_input(passName);
	if (!input.is_ok())
		return Result<ImageId, PlanLookupError>::fail(PlanLookupError::notFound);
	return Result<ImageId, PlanLookupError>::ok(internImage(input.value()));
}

Result<PassId, PlanLookupError> GraphPlan::swapchain_color_consumer_id() const {
	const auto consumer = swapchain_color_consumer();
	if (!consumer.is_ok())
		return Result<PassId, PlanLookupError>::fail(PlanLookupError::notFound);
	return Result<PassId, PlanLookupError>::ok(internPass(consumer.value()));
}

Result<PassId, PlanLookupError> GraphPlan::deferred_light_id() const {
	const auto light = deferred_light();
	if (!light.is_ok())
		return Result<PassId, PlanLookupError>::fail(PlanLookupError::notFound);
	return Result<PassId, PlanLookupError>::ok(internPass(light.value()));
}

void GraphPlan::appendAttachmentDesc(RgAttachmentDesc desc) {
	attachments.push_back(std::move(desc));
}

std::vector<RgEditOp> GraphPlan::collectOps() const {
	std::vector<RgEditOp> ops;
	ops.reserve(attachments.size() + pendingPasses.size() + plan.ops.size()
		+ redirects.size());
	for (const auto& attachment : attachments)
		ops.push_back(
			RgEditOp{.kind = RgEditOpKind::appendAttachment, .attachment = attachment});
	for (const auto& pass : pendingPasses) {
		RgEditOp op;
		op.kind = pass.append ? RgEditOpKind::appendPass
			: (pass.before ? RgEditOpKind::insertPassBefore
				       : RgEditOpKind::insertPassAfter);
		op.pass = pass.desc;
		op.anchor = pass.anchor;
		ops.push_back(std::move(op));
	}
	// patch 排在 insert 之后：补丁可能指向本 plan 刚插入的 pass（apply 逐条执行）。
	ops.insert(ops.end(), plan.ops.begin(), plan.ops.end());
	ops.insert(ops.end(), redirects.begin(), redirects.end());
	return ops;
}

RgGraphDesc GraphPlan::planView() const {
	RgGraphDesc view = *base;
	RgFeaturePlan ops;
	ops.ops = collectOps();
	// 拒绝 = 这一条及其后没落上，查询看到的是落图前的状态，与最终 apply 的可见结果一致。
	(void)applyFeaturePlan(view, ops);
	return view;
}

RgFeaturePlan GraphPlan::finish() const {
	return RgFeaturePlan{.ops = collectOps(), .refusal = plan.refusal};
}

}  // namespace Knodax
