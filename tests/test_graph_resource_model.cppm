module;
#include <doctest/doctest.h>
#include <array>
#include <string>
#include <string_view>
#include <vector>

/**
 * test_graph_resource_model —— Stage 1a（债-242 前置）正交资源/访问/pass 模型与适配器。
 *
 * ## 被测
 *  · image / buffer / AS 三个独立资源 desc（buffer 没有 format/extent 字段，image 没有
 *    resident 字段；非法字段组合不可构造）；
 *  · access port 为 resource × pass 关系：typed variant 保序，域校验（image 不接 storageRead、
 *    buffer 不接 sampleRead、AS 图内只接 asRead）；
 *  · render / compute pass 分体：render 只带 state/drawSource/viewport，compute 只带 compute 块；
 *  · `rgToLegacyGraphDesc` 适配器保序/保字段/保图哈希（与 `rgGraphDeclFromLegacy` 往返）。
 *
 * ## 变异红线
 *  M1 适配器把 buffer port 误映成 image（或漏掉 resident）→ 域/往返断言红；
 *  M2 `rgUsageAllowedForDomain` 放开 image↔buffer 交叉错配 → 拒绝面断言红；
 *  M3 适配器把 input/output 顺序重排（按域分组而非保留 variant 序）→ 往返 hash/顺序红；
 *  M4 校验不拦非写 usage 放 outputs / 写状态挂 input → 拒绝面断言红。
 */
export module test_graph_resource_model;

import kdxstd;
import kdxvk;
import render_graph;
import render_graph_resource_model;
import render_graph_editor_service;

namespace Knodax {
namespace {

RgGraphDecl validGraph() {
	RgImageResourceDesc image{};
	image.name = "img0";
	image.kind = RgImageResourceKind::offscreen;
	image.format = "rgba8_unorm";
	image.history = true;
	image.storageImage = true;
	image.mipLevels = 2u;
	image.descriptors.push_back(RgAttachmentDescriptorDesc{
		.mipLevel = 0u, .mipCount = 2u, .type = vk::DescriptorType::eStorageImage,
		.layout = vk::ImageLayout::eGeneral});

	RgImageResourceDesc image1{};
	image1.name = "img1";
	image1.kind = RgImageResourceKind::offscreen;
	image1.format = "rgba8_unorm";

	RgBufferResourceDesc buffer{.name = "buf0", .resident = false};
	RgAsResourceDesc as{.name = "as0", .resident = true};

	RgRenderPassDesc render{};
	render.header.name = "p_render";
	render.header.domain = RgPassDomain::render;
	render.kind = RgPassKind::graphics;
	render.state = "graphics_state";
	render.outputs.emplace_back(RgImageAccessPort{
		.resource = "img0", .usage = RgUsage::colorWrite,
		.write = RgAttachmentWriteState{
			.loadOp = RgLoadOp::load, .storeOp = RgStoreOp::store,
			.clear = RgClearValue{.color = {0.25f, 0.5f, 0.75f, 1.0f}, .depth = 1.0f}}});
	render.outputs.emplace_back(
		RgBufferAccessPort{.resource = "buf0", .usage = RgUsage::storageWrite});

	RgComputePassDesc compute{};
	compute.header.name = "p_compute";
	compute.header.domain = RgPassDomain::compute;
	compute.state = "compute_state";
	compute.compute.workgroup = {8u, 4u, 1u};
	compute.compute.dispatch = RgComputeDispatch::explicitGroups;
	compute.compute.groups = {2u, 3u, 1u};
	compute.inputs.emplace_back(
		RgImageAccessPort{.resource = "img0", .usage = RgUsage::sampleRead});
	compute.inputs.emplace_back(
		RgBufferAccessPort{.resource = "buf0", .usage = RgUsage::storageRead});
	compute.inputs.emplace_back(RgAsAccessPort{.resource = "as0", .usage = RgUsage::asRead});
	compute.outputs.emplace_back(
		RgImageAccessPort{.resource = "img1", .usage = RgUsage::storageImageWrite});

	RgGraphDecl graph{};
	graph.resources = {image, buffer, as, image1};
	graph.passes = {render, compute};
	return graph;
}

}  // namespace

TEST_CASE("Stage 1a：分域资源/端口转换保字段、保序、保图哈希") {
	const RgGraphDecl decl = validGraph();
	CHECK(rgValidateGraphDecl(decl).empty());
	std::string error = "sentinel";
	const auto legacy = rgToLegacyGraphDesc(decl, &error);
	REQUIRE(legacy.has_value());
	CHECK(error.empty());
	REQUIRE(legacy->attachments.size() == 4u);
	REQUIRE(legacy->passes.size() == 2u);

	const RgAttachmentDesc& image = legacy->attachments[0];
	CHECK(image.name == "img0");
	CHECK(image.kind == RgAttachmentKind::offscreen);
	CHECK(image.format == "rgba8_unorm");
	CHECK(image.history);
	CHECK(image.storageImage);
	CHECK(image.mipLevels == 2u);
	REQUIRE(image.descriptors.size() == 1u);
	CHECK(image.descriptors[0].type == vk::DescriptorType::eStorageImage);
	CHECK(image.descriptors[0].layout == vk::ImageLayout::eGeneral);

	const RgAttachmentDesc& buffer = legacy->attachments[1];
	CHECK(buffer.name == "buf0");
	CHECK(buffer.kind == RgAttachmentKind::buffer);
	CHECK_FALSE(buffer.resident);
	CHECK(buffer.format == "inherit");
	CHECK(buffer.extent == std::array<uint32_t, 2>{0u, 0u});
	CHECK(buffer.mipLevels == 1u);
	CHECK(buffer.descriptors.empty());

	const RgAttachmentDesc& as = legacy->attachments[2];
	CHECK(as.name == "as0");
	CHECK(as.kind == RgAttachmentKind::accelerationStructure);
	CHECK(as.resident);

	const RgPassDesc& render = legacy->passes[0];
	CHECK(render.name == "p_render");
	CHECK(render.kind == RgPassKind::graphics);
	CHECK(render.state == "graphics_state");
	REQUIRE(render.outputs.size() == 2u);
	// 适配器必须保留 variant 序（image 后 buffer），不能按域重排成两张表。
	CHECK(render.outputs[0].attachment == "img0");
	CHECK(render.outputs[0].usage == RgUsage::colorWrite);
	CHECK(render.outputs[0].loadOp == RgLoadOp::load);
	CHECK(render.outputs[0].clear.color[1] == doctest::Approx(0.5f));
	CHECK(render.outputs[1].attachment == "buf0");
	CHECK(render.outputs[1].usage == RgUsage::storageWrite);

	const RgPassDesc& compute = legacy->passes[1];
	CHECK(compute.name == "p_compute");
	CHECK(compute.kind == RgPassKind::compute);
	CHECK(compute.compute.dispatch == RgComputeDispatch::explicitGroups);
	CHECK(compute.compute.groups == std::array<uint32_t, 3>{2u, 3u, 1u});
	REQUIRE(compute.inputs.size() == 3u);
	CHECK(compute.inputs[0].attachment == "img0");
	CHECK(compute.inputs[0].usage == RgUsage::sampleRead);
	CHECK(compute.inputs[1].attachment == "buf0");
	CHECK(compute.inputs[1].usage == RgUsage::storageRead);
	CHECK(compute.inputs[2].attachment == "as0");
	CHECK(compute.inputs[2].usage == RgUsage::asRead);
	REQUIRE(compute.outputs.size() == 1u);
	CHECK(compute.outputs[0].attachment == "img1");
	CHECK(compute.outputs[0].usage == RgUsage::storageImageWrite);

	// 往返：旧 → 新 → 旧，图哈希与附件表哈希逐位不变（字段序/端口序未漂）。
	const RgGraphDecl round = rgGraphDeclFromLegacy(*legacy);
	CHECK(rgValidateGraphDecl(round).empty());
	const auto again = rgToLegacyGraphDesc(round);
	REQUIRE(again.has_value());
	CHECK(rgActiveGraphHash(*again) == rgActiveGraphHash(*legacy));
	CHECK(rgAttachmentTableHash(*again) == rgAttachmentTableHash(*legacy));

	// 独立见证 port 类型按资源域分派（不是全塞成 RgImageAccessPort）。
	REQUIRE(round.passes.size() == 2u);
	const auto& roundRender = std::get<RgRenderPassDesc>(round.passes[0]);
	REQUIRE(roundRender.outputs.size() == 2u);
	CHECK(std::holds_alternative<RgImageAccessPort>(roundRender.outputs[0]));
	CHECK(std::holds_alternative<RgBufferAccessPort>(roundRender.outputs[1]));
	const auto& roundCompute = std::get<RgComputePassDesc>(round.passes[1]);
	REQUIRE(roundCompute.inputs.size() == 3u);
	CHECK(std::holds_alternative<RgImageAccessPort>(roundCompute.inputs[0]));
	CHECK(std::holds_alternative<RgBufferAccessPort>(roundCompute.inputs[1]));
	CHECK(std::holds_alternative<RgAsAccessPort>(roundCompute.inputs[2]));
}

TEST_CASE("Stage 1a：资源域/访问域/pass 域非法组合逐条拒绝") {
	{
		RgGraphDecl g = validGraph();
		std::get<RgImageResourceDesc>(g.resources[0]) = RgImageResourceDesc{
			.name = "img0", .kind = RgImageResourceKind::swapchain, .history = true};
		CHECK(rgValidateGraphDecl(g).find("history") != std::string::npos);
	}
	{
		RgGraphDecl g = validGraph();
		auto& image = std::get<RgImageResourceDesc>(g.resources[0]);
		image.extentScale = 1.5f;
		CHECK(rgValidateGraphDecl(g).find("extentScale") != std::string::npos);
	}
	{
		RgGraphDecl g = validGraph();
		auto& image = std::get<RgImageResourceDesc>(g.resources[0]);
		image.mipLevels = 0u;
		CHECK(rgValidateGraphDecl(g).find("mipLevels") != std::string::npos);
	}
	{
		RgGraphDecl g = validGraph();
		auto& compute = std::get<RgComputePassDesc>(g.passes[1]);
		compute.inputs[1] = RgBufferAccessPort{.resource = "buf0", .usage = RgUsage::sampleRead};
		CHECK(rgValidateGraphDecl(g).find("sampleRead") != std::string::npos);
	}
	{
		RgGraphDecl g = validGraph();
		auto& render = std::get<RgRenderPassDesc>(g.passes[0]);
		render.outputs[0] = RgImageAccessPort{
			.resource = "img0", .usage = RgUsage::storageWrite,
			.write = RgAttachmentWriteState{}};
		CHECK(rgValidateGraphDecl(g).find("storageWrite") != std::string::npos);
	}
	{
		RgGraphDecl g = validGraph();
		auto& compute = std::get<RgComputePassDesc>(g.passes[1]);
		compute.outputs[0] = RgImageAccessPort{
			.resource = "img1", .usage = RgUsage::colorWrite,
			.write = RgAttachmentWriteState{}};
		CHECK(rgValidateGraphDecl(g).find("colorWrite") != std::string::npos);
	}
	{
		RgGraphDecl g = validGraph();
		auto& render = std::get<RgRenderPassDesc>(g.passes[0]);
		render.inputs.emplace_back(RgAsAccessPort{.resource = "as0", .usage = RgUsage::asRead});
		CHECK(rgValidateGraphDecl(g).find("asRead") != std::string::npos);
	}
	{
		RgGraphDecl g = validGraph();
		auto& compute = std::get<RgComputePassDesc>(g.passes[1]);
		compute.inputs[2] = RgAsAccessPort{.resource = "as0", .usage = RgUsage::asBuildWrite};
		CHECK(rgValidateGraphDecl(g).find("asBuildWrite") != std::string::npos);
	}
	{
		RgGraphDecl g = validGraph();
		auto& compute = std::get<RgComputePassDesc>(g.passes[1]);
		compute.inputs[0] = RgImageAccessPort{
			.resource = "img0", .usage = RgUsage::sampleRead,
			.write = RgAttachmentWriteState{}};
		CHECK(rgValidateGraphDecl(g).find("write state") != std::string::npos);
	}
	{
		RgGraphDecl g = validGraph();
		auto& compute = std::get<RgComputePassDesc>(g.passes[1]);
		compute.inputs[0] = RgImageAccessPort{.resource = "buf0", .usage = RgUsage::sampleRead};
		CHECK(rgValidateGraphDecl(g).find("buffer") != std::string::npos);
	}
	{
		RgGraphDecl g = validGraph();
		auto& compute = std::get<RgComputePassDesc>(g.passes[1]);
		compute.outputs.emplace_back(
			RgBufferAccessPort{.resource = "buf0", .usage = RgUsage::storageWrite});
		CHECK(rgValidateGraphDecl(g).find("both input and output") != std::string::npos);
	}
	{
		RgGraphDecl g = validGraph();
		g.resources.push_back(RgBufferResourceDesc{.name = "img0"});
		CHECK(rgValidateGraphDecl(g).find("duplicate") != std::string::npos);
	}
	{
		RgGraphDecl g = validGraph();
		auto& compute = std::get<RgComputePassDesc>(g.passes[1]);
		compute.inputs[1] = RgBufferAccessPort{.resource = "missing", .usage = RgUsage::storageRead};
		CHECK(rgValidateGraphDecl(g).find("unknown resource") != std::string::npos);
	}
	{
		RgGraphDecl g = validGraph();
		auto& compute = std::get<RgComputePassDesc>(g.passes[1]);
		compute.header.domain = RgPassDomain::render;
		CHECK(rgValidateGraphDecl(g).find("domain=compute") != std::string::npos);
	}
	{
		RgGraphDecl g = validGraph();
		auto& render = std::get<RgRenderPassDesc>(g.passes[0]);
		render.kind = RgPassKind::compute;
		CHECK(rgValidateGraphDecl(g).find("RgPassKind::compute") != std::string::npos);
	}
	// 非法图经适配器返回 nullopt 且带 error，不产出旧 desc。
	{
		RgGraphDecl g = validGraph();
		std::get<RgImageResourceDesc>(g.resources[0]) = RgImageResourceDesc{
			.name = "img0", .kind = RgImageResourceKind::swapchain, .history = true};
		std::string error;
		CHECK_FALSE(rgToLegacyGraphDesc(g, &error).has_value());
		CHECK(error.find("history") != std::string::npos);
	}
}

}  // namespace Knodax
