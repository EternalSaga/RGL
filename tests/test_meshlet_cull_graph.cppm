module;
/**
 * test_meshlet_cull_graph —— S4b-3b 纳图的纯 CPU 判据（不建 VkDevice、不启引擎）
 *
 * ① `planMeshletCull` 产出的图能编译、cull pass 在图首、两张 buffer 附件在、档位 bodyOwned
 *    （groups/sizeSource 都是占位）、`bodyOwnsDispatchFor` 真值对偶、幂等；
 * ② 终图/早图兼容核对：只追加 buffer 通过；改图像 slot / 删图像附件 / 新增图像附件 = 拒；
 * ③ 目录/意图映射：meshlet_cull 是正交图内特性，关档不产生申报。
 *
 * 变异红线（至少一条）：把 `planMeshletCull` 的 `insertPassBefore` 改成 `appendPass`，
 * 「pass 在图首」那条必须红；把 `MeshletCullBody::ownsDispatch` 删掉（或纯判据侧 stub 的
 * override 删掉），ownsDispatch 对偶那条必须红。
 */
#include <doctest/doctest.h>
export module test_meshlet_cull_graph;

import kdxstd;
import kdxvk;
import render_graph;
import render_graph_compiler;  // 编译入口（阶段 4c 独立模块）
import render_graph_features;
import render_graph_feature_compiler;
import render_graph_slot_compat;
import compute_registry;
import pass_vocabulary;
import runtime_config;
import shadow_config;
import meshlet_cull_service;  // 两张 buffer 附件名（从 pass_vocabulary 原位再导出）

namespace Knodax {
namespace {

/** 注册两张 buffer 的字节数（注册表同名替换是尺寸漂移的正常路径，测试里反复注册无妨）。 */
void registerCullBuffers() {
	registerBufferAttachment(kMeshletCullItemsAttachment, [] { return vk::DeviceSize{1024}; });
	registerBufferAttachment(kMeshletVisibleFlagsAttachment, [] { return vk::DeviceSize{4096}; });
}

/** 只有 cull plan 的 base 图（deferred + 无条件 shadow，pass 非空 → 走 insertPassBefore 分支）。 */
RgGraphDesc cullBase() {
	RgGraphDesc desc = deferredRenderGraphDesc();
	buildShadowBasePasses(desc, 4096u);
	return desc;
}

/** ownsDispatch 真/假对偶的 body（不录任何东西，只喂纯判据）。 */
struct OwningBody final : ComputePassBody {
	bool ownsDispatch() const override { return true; }
	void record(vk::raii::CommandBuffer&, const RgPassPlan&, const std::array<uint32_t, 3>&,
		vk::Extent2D, vk::Extent2D) override {}
};
struct NonOwningBody final : ComputePassBody {
	void record(vk::raii::CommandBuffer&, const RgPassPlan&, const std::array<uint32_t, 3>&,
		vk::Extent2D, vk::Extent2D) override {}
};

bool hasNamedAttachment(const RgGraphDesc& desc, std::string_view name, RgAttachmentKind kind) {
	return std::ranges::any_of(desc.attachments, [&](const RgAttachmentDesc& a) {
		return a.name == name && a.kind == kind;
	});
}

}  // namespace

TEST_CASE("S4b-3b：cull plan 落图后可编译，pass 在图首且 bodyOwned（两组数占位）") {
	registerCullBuffers();
	const RgGraphDesc base = cullBase();
	const auto planFn = featurePlanFunction("meshlet_cull");
	REQUIRE(planFn != nullptr);
	const RgFeaturePlan plan = planFn(base, RgPlanInput{});
	REQUIRE_FALSE(plan.refusal.refused());
	REQUIRE(plan.ops.size() == 4);
	CHECK(plan.ops[0].kind == RgEditOpKind::appendAttachment);
	CHECK(plan.ops[1].kind == RgEditOpKind::appendAttachment);
	CHECK(plan.ops[2].kind == RgEditOpKind::insertPassBefore);
	CHECK(plan.ops[2].anchor == base.passes.front().name);  // 变异 M1：改 append 就红
	CHECK(plan.ops[3].kind == RgEditOpKind::appendInput);  // opaque 的 storageRead 随 plan 落图

	RgGraphDesc desc = base;
	REQUIRE_FALSE(applyFeaturePlan(desc, plan).refused());
	CHECK(hasNamedAttachment(desc, kMeshletCullItemsAttachment, RgAttachmentKind::buffer));
	CHECK(hasNamedAttachment(desc, kMeshletVisibleFlagsAttachment, RgAttachmentKind::buffer));
	auto compiled = compileRenderGraph(desc);
	REQUIRE(compiled.has_value());
	REQUIRE_FALSE(compiled->passes.empty());
	const auto& cull = compiled->passes.front();
	CHECK(cull.name == kMeshletCullState);
	CHECK(cull.kind == RgPassKind::compute);
	CHECK(cull.state == kMeshletCullState);
	CHECK(cull.drawSource.empty());
	CHECK(cull.computeDispatch == RgComputeDispatch::bodyOwned);
	CHECK(cull.computeWorkgroup == std::array<uint32_t, 3>{1u, 1u, 1u});
	CHECK(cull.computeSizeSource == kRgNoAttachment);  // 图不存 sizeFrom
	CHECK(cull.computeGroups == std::array<uint32_t, 3>{0u, 0u, 0u});  // 图不存组数
	CHECK(cull.barriers.empty());  // buffer-only：图零图像 barrier
	OwningBody owner;
	NonOwningBody nonOwner;
	CHECK(bodyOwnsDispatchFor(cull, owner));
	CHECK_FALSE(bodyOwnsDispatchFor(cull, nonOwner));  // 变异 M2：恒 true 就红

	// 幂等：已有一条 pass 或两个附件时不再追加（名字判据，不按下标）。
	const RgFeaturePlan again = planFn(desc, RgPlanInput{});
	REQUIRE_FALSE(again.refusal.refused());
	CHECK(again.ops.empty());
}

TEST_CASE("S4b-3b：cull plan 对空图走 appendPass（不越界取 front）") {
	registerCullBuffers();
	const RgGraphDesc empty;
	const RgFeaturePlan plan = featurePlanFunction("meshlet_cull")(empty, RgPlanInput{});
	REQUIRE_FALSE(plan.refusal.refused());
	REQUIRE(plan.ops.size() == 3);  // 空图没有 opaque pass，故没有 appendInput
	CHECK(plan.ops[2].kind == RgEditOpKind::appendPass);
	RgGraphDesc desc = empty;
	// 空图本身编不过（无 swapchain 写者），这里只钉 plan 不越界、op 形态正确。
	REQUIRE_FALSE(applyFeaturePlan(desc, plan).refused());
	CHECK(desc.passes.front().name == kMeshletCullState);
}

TEST_CASE("S4b-3b：终图只追加 buffer 附件时早图图像 slot 逐项不变；改 slot/删图/加图即拒") {
	CompiledRenderGraph early;
	early.attachments.push_back(RgCompiledAttachment{.name = "swapchain",
		.kind = RgAttachmentKind::swapchain, .format = "inherit"});
	early.attachments.push_back(RgCompiledAttachment{.name = "depth",
		.kind = RgAttachmentKind::depth, .format = "inherit"});
	early.attachments.push_back(RgCompiledAttachment{.name = "scene_hdr",
		.kind = RgAttachmentKind::offscreen, .format = "rgba16_sfloat"});

	CompiledRenderGraph ok = early;
	ok.attachments.push_back(RgCompiledAttachment{.name = std::string{kMeshletCullItemsAttachment},
		.kind = RgAttachmentKind::buffer});
	ok.attachments.push_back(RgCompiledAttachment{
		.name = std::string{kMeshletVisibleFlagsAttachment}, .kind = RgAttachmentKind::buffer});
	// AS 与 buffer 同属允许追加的非 image 档（两类各追加一枚，漏一类即红）。
	ok.attachments.push_back(RgCompiledAttachment{
		.name = "as_extra", .kind = RgAttachmentKind::accelerationStructure});
	CHECK(checkImageSlotCompatibility(early, ok).compatible);

	CompiledRenderGraph swapped = early;
	std::swap(swapped.attachments[0], swapped.attachments[1]);
	const auto badSlot = checkImageSlotCompatibility(early, swapped);
	CHECK_FALSE(badSlot.compatible);
	CHECK(badSlot.detail.find("slot") != std::string::npos);

	CompiledRenderGraph missing = early;
	missing.attachments.erase(missing.attachments.begin() + 1);
	const auto gone = checkImageSlotCompatibility(early, missing);
	CHECK_FALSE(gone.compatible);
	CHECK(gone.detail.find("depth") != std::string::npos);

	CompiledRenderGraph extra = early;
	extra.attachments.push_back(RgCompiledAttachment{.name = "new_image",
		.kind = RgAttachmentKind::offscreen, .format = "rgba16_sfloat"});
	CHECK_FALSE(checkImageSlotCompatibility(early, extra).compatible);

	// 同名同 slot 但图像变 buffer：名字对不上就不会被前两路抓到，执行器却会把它当 buffer 取。
	CompiledRenderGraph kindSwap = early;
	kindSwap.attachments[2].kind = RgAttachmentKind::buffer;
	const auto kindBad = checkImageSlotCompatibility(early, kindSwap);
	CHECK_FALSE(kindBad.compatible);
	CHECK(kindBad.detail.find("buffer") != std::string::npos);
}

TEST_CASE("S4b-3b：meshlet_cull 是正交图内特性（无图外申报），关档不请求") {
	const RgFeatureCatalog catalog = builtinFeatureCatalog();
	const auto impl = std::ranges::find_if(catalog.implementations,
		[](const RgImplementationDesc& i) { return i.id == "meshlet_cull"; });
	REQUIRE(impl != catalog.implementations.end());
	CHECK(impl->executionMode == RgExecutionMode::graphPass);
	CHECK(impl->switchCost == RgSwitchCost::graph);
	CHECK_FALSE(impl->runtimeEditable);
	CHECK(impl->offGraphWork.empty());
	CHECK(std::ranges::find(impl->providesPasses, std::string{kMeshletCullState})
		!= impl->providesPasses.end());

	RuntimeConfig runtime;
	runtime.meshletAssets = true;
	runtime.meshletCull = false;
	const RgGraphState off = builtinIntent(runtime, ShadowConfig{});
	CHECK_FALSE(std::ranges::any_of(off.orthogonal, [](const RgFeatureState& f) {
		return f.id == "meshlet_cull" && f.enabled;
	}));
	runtime.meshletCull = true;
	const RgGraphState on = builtinIntent(runtime, ShadowConfig{});
	CHECK(std::ranges::any_of(on.orthogonal, [](const RgFeatureState& f) {
		return f.id == "meshlet_cull" && f.enabled;
	}));
}

}  // namespace Knodax
