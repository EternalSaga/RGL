module;
#include <doctest/doctest.h>
#include <array>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

/**
 * test_math_view_catalog —— 数学视图图附件声明目录**内建表 + 扩展注册面**契约（纯 CPU，零设备）。
 *
 * ## 被测契约（内建目录部分；扩展自持表另有子系统测试）
 *  1. 所有 ImageViewDecl 用 `isValidImageViewSpec` 通过、所有 BufferViewDecl 用
 *     `isValidBufferViewSpec` 通过；所有 `viewName` 全局唯一；数量 = G-buffer 5 +
 *     upscale Image 25（23 物理附件 + 2 个双逻辑视图拆分）= 30；Buffer = upscale 1；
 *     全部 viewName 唯一共 31。
 *  2. G-buffer 对账 `kGBufferAttachments`（独立来源）：5 项名字存在且
 *     `formatNameFor(encoding, channels) == desc.format`；extent = render scale 1、mip 1、
 *     history=false；反向无多/漏。
 *  3. Upscale 对账 `upscaleOwnAttachmentDescs()`（独立来源）：每个物理 desc 至少一个声明
 *     命中 `spec.name`，格式/mip/history 一致，extent 按 desc.extent / extentScale /
 *     extentBase 对账；反向每个声明物理名都在 desc 集合里（无多/漏）。
 *  4. 多逻辑视图断言 + 查询正反锚（find* 搜 G-buffer/upscale 内建表）+ 参数缓冲 +
 *     `upscale_out`。
 *  5. adjoint 逐表独立期望（G-buffer 5 项 + upscale nonDiff 8 / same 1 / promoteF32 16）。
 *  6. 扩展注册面正反锚：注册后 find/词表/门牌按「内建表 → 注册序」追加
 *     （Image 第一张扩展 = ViewSpecId 31，Buffer 第一枚扩展 = 1026）；重复 id / 空 id 抛
 *     std::runtime_error；注销后恢复内建表计数。
 *
 * ## 变异红线声明（哪个变异让我红）
 *   M1. 改任一内建 `viewName`（撞名 / 脱离物理名前缀 / 单视图不再等于 spec.name）→ 用例 1
 *       唯一性或前缀断言红；具名行另由 `findImageViewDecl` 正例红；
 *   M2. 改任一内建 `spec.name` 成图里不存在的名字 → G-buffer/upscale 对账的正/反向集合红；
 *   M3. 改 encoding / physicalChannels → 用例 2/3 `formatNameFor == desc.format` 红；
 *   M4. 改 extent（kind/scale/width/height）→ 用例 2（render scale 1）或用例 3 extent 对账红；
 *   M5. 改 mipLevels / history → 用例 2/3 与 desc 对账红；
 *   M6. 改切片使布局非法（有序/覆盖/空槽/强制不可微语义标可微）→ 用例 1 校验器红；改
 *       `upscale_out` 切片内容 → 用例 4 两片断言红；
 *   M7. 改任一 adjoint 值 → 用例 5 逐表期望（具名集合 + 计数）红；
 *   M8. 合并/拆分多逻辑视图（删掉一个 `.shading`/`.luma` 等或改共享物理名）→ 用例 1 计数
 *       （25 / 23 物理名）或用例 4 共享断言红；
 *   M9. 改 `upscale_param_buffer` 的 kind/reflectSchema/resident/adjoint → 用例 4 断言红
 *       （或校验器红）；
 *   M10. 扩展注册面退化（不按注册序追加 / 门牌不从 31 或 1026 续 / 重复 id 不抛 / 注销不
 *        恢复）→ 用例 6 红。
 */
export module test_math_view_catalog;

import kdxstd;
import math_view;
import math_view_catalog;
import gbuffer_contract;
import render_graph;  // upscaleOwnAttachmentDescs() / RgAttachmentDesc / k* 契约名
import render_graph_features;  // clearGraphExtensionsForTests（清残留扩展）

namespace Knodax {
namespace {

/** 逻辑视图是否属于多逻辑视图拆分（共享物理附件）。 */
bool isMultiViewKey(std::string_view viewName) {
	return viewName == "upscale_spd_mips.shading" || viewName == "upscale_spd_mips.luma"
		|| viewName == "upscale_intermediate_fp16x1.farthestDepth"
		|| viewName == "upscale_intermediate_fp16x1.lumaInstability";
}

/** 断言一条 catalog extent 与图附件 desc 的 extent 规则一致（独立口径，不从被测表反推）。 */
void checkExtentMatches(const ExtentSpec& extent, const RgAttachmentDesc& desc) {
	if (desc.extent[0] > 0u && desc.extent[1] > 0u) {
		CHECK(extent.kind == ExtentKind::fixed);
		CHECK(extent.width == desc.extent[0]);
		CHECK(extent.height == desc.extent[1]);
		CHECK(extent.scale == 1.0f);
		return;
	}
	if (desc.extentScale > 0.0f) {
		CHECK(extent.kind == ExtentKind::render);
		CHECK(extent.scale == desc.extentScale);
		CHECK(extent.width == 0u);
		CHECK(extent.height == 0u);
		return;
	}
	if (desc.extentBase == RgAttachmentExtentBase::swapchain) {
		CHECK(extent.kind == ExtentKind::swapchain);
		CHECK(extent.scale == 1.0f);
		CHECK(extent.width == 0u);
		CHECK(extent.height == 0u);
		return;
	}
	CHECK(extent.kind == ExtentKind::render);
	CHECK(extent.scale == 1.0f);
	CHECK(extent.width == 0u);
	CHECK(extent.height == 0u);
}

/** 独立期望：G-buffer 各视图的 adjoint 策略（不从被测表反推）。 */
constexpr std::array<std::string_view, 4> kExpectedGBufferPromoteF32{{
	"gbuffer_albedo", "gbuffer_normal", "gbuffer_metalrough", "gbuffer_emissive"}};

/** 独立期望：upscale 逻辑视图中 nonDiff 的 8 项。 */
constexpr std::array<std::string_view, 8> kExpectedUpscaleNonDiff{{
	"upscale_new_locks", "upscale_lanczos_lut", "upscale_spd_atomic",
	"upscale_default_reactivity_mask", "upscale_spd_mips.luma", "upscale_default_exposure",
	"upscale_frame_info", "upscale_reconstructed_prev_nearest_depth"}};

/** 构造一条合法假扩展 Image 视图声明（只测注册面机制，不参与内建对账）。 */
ImageViewDecl makeFakeExtensionImage() {
	ImageViewSpec spec{};
	spec.name = "fake_ext_view";
	spec.extent = ExtentSpec{.scale = 1.0f, .kind = ExtentKind::render};
	spec.mipLevels = 1u;
	spec.history = false;
	spec.encoding = StorageEncoding::f16;
	spec.physicalChannels = 4u;
	spec.slices = std::array<ChannelSlice, 4>{{
		ChannelSlice{.laneOffset = 0u, .laneCount = 1u,
			.semantic = ChannelSemantic::scalarUnit, .differentiable = true}}};
	spec.adjoint = AdjointPolicy::promoteF32;
	return ImageViewDecl{.viewName = "fake_ext_view", .spec = spec};
}

/** 构造一条合法假扩展 Buffer 视图声明。 */
BufferViewDecl makeFakeExtensionBuffer() {
	return BufferViewDecl{.viewName = "fake_ext_buffer",
		.spec = BufferViewSpec{.name = "fake_ext_buffer",
			.kind = BufferViewKind::reflectStruct, .reflectSchema = "FakeExt",
			.adjoint = AdjointPolicy::same}};
}

}  // namespace

TEST_CASE("math_view_catalog：内建全表校验器通过 + viewName 全局唯一 + 数量锚") {
	clearGraphExtensionsForTests();
	const auto gbuffer = gbufferImageViewDecls();
	const auto upscaleImages = upscaleImageViewDecls();
	const auto upscaleBuffers = upscaleBufferViewDecls();
	CHECK(gbuffer.size() == 5u);
	CHECK(upscaleImages.size() == 25u);
	CHECK(upscaleBuffers.size() == 1u);

	for (const auto& decl : gbuffer) {
		CHECK(isValidImageViewSpec(decl.spec));
		CHECK_FALSE(decl.viewName.empty());
		CHECK(decl.viewName == decl.spec.name);  // G-buffer 单视图 = 物理名
		CHECK(decl.spec.extent.kind == ExtentKind::render);
		CHECK(decl.spec.extent.scale == 1.0f);
		CHECK(decl.spec.mipLevels == 1u);
		CHECK_FALSE(decl.spec.history);
	}
	for (const auto& decl : upscaleImages) {
		CHECK(isValidImageViewSpec(decl.spec));
		CHECK_FALSE(decl.viewName.empty());
		// 单视图键 = 物理名；多逻辑视图键 = 物理名 + ".角色" 前缀。
		if (isMultiViewKey(decl.viewName)) {
			CHECK(decl.viewName != decl.spec.name);
			CHECK(decl.viewName.size() > decl.spec.name.size());
			CHECK(decl.viewName.substr(0, decl.spec.name.size()) == decl.spec.name);
		} else {
			CHECK(decl.viewName == decl.spec.name);
		}
	}
	for (const auto& decl : upscaleBuffers) {
		CHECK(isValidBufferViewSpec(decl.spec));
		CHECK_FALSE(decl.viewName.empty());
		CHECK(decl.viewName == decl.spec.name);
	}

	// 23 个物理附件名（25 逻辑视图 − 2 个拆分 = 23）。
	{
		std::vector<std::string_view> physicalNames;
		for (const auto& decl : upscaleImages) {
			bool seen = false;
			for (auto n : physicalNames)
				if (n == decl.spec.name)
					seen = true;
			if (!seen)
				physicalNames.push_back(decl.spec.name);
		}
		CHECK(physicalNames.size() == 23u);
	}

	// 所有 viewName 全局唯一（Image 两表 + Buffer 一表合并看）：5+25+1 = 31。
	{
		std::vector<std::string_view> allNames;
		for (const auto& d : gbuffer)
			allNames.push_back(d.viewName);
		for (const auto& d : upscaleImages)
			allNames.push_back(d.viewName);
		for (const auto& d : upscaleBuffers)
			allNames.push_back(d.viewName);
		CHECK(allNames.size() == 31u);
		for (size_t i = 0; i < allNames.size(); ++i)
			for (size_t j = i + 1u; j < allNames.size(); ++j)
				CHECK_MESSAGE(allNames[i] != allNames[j],
					"viewName 重复: " << allNames[i]);
	}
}

TEST_CASE("math_view_catalog：G-buffer 与 kGBufferAttachments 逐字段对账") {
	clearGraphExtensionsForTests();
	const auto decls = gbufferImageViewDecls();
	CHECK(kGBufferAttachments.size() == decls.size());
	for (const auto& gb : kGBufferAttachments) {
		int matches = 0;
		for (const auto& decl : decls) {
			if (decl.spec.name != gb.name)
				continue;
			++matches;
			CHECK(formatNameFor(decl.spec.encoding, decl.spec.physicalChannels) == gb.format);
			CHECK(decl.spec.extent.kind == ExtentKind::render);
			CHECK(decl.spec.extent.scale == 1.0f);
			CHECK(decl.spec.extent.width == 0u);
			CHECK(decl.spec.extent.height == 0u);
			CHECK(decl.spec.mipLevels == 1u);
			CHECK_FALSE(decl.spec.history);
		}
		CHECK_MESSAGE(matches == 1, "G-buffer 物理附件应有且仅有一个声明: " << gb.name);
	}
	// 反向：catalog 里每个 G-buffer 物理名都在 kGBufferAttachments（无多）。
	for (const auto& decl : decls) {
		bool found = false;
		for (const auto& gb : kGBufferAttachments)
			if (gb.name == decl.spec.name)
				found = true;
		CHECK_MESSAGE(found, "catalog 多出 G-buffer 名: " << decl.spec.name);
	}
}

TEST_CASE("math_view_catalog：Upscale 与 upscaleOwnAttachmentDescs 逐字段对账") {
	clearGraphExtensionsForTests();
	const auto descs = upscaleOwnAttachmentDescs();
	const auto decls = upscaleImageViewDecls();
	CHECK(descs.size() == 23u);

	for (const auto& item : descs) {
		const RgAttachmentDesc& desc = item.desc;
		int matches = 0;
		for (const auto& decl : decls) {
			if (decl.spec.name != std::string_view{desc.name})
				continue;
			++matches;
			CHECK_MESSAGE(formatNameFor(decl.spec.encoding, decl.spec.physicalChannels)
					== std::string_view{desc.format},
				"格式不符: " << desc.name);
			CHECK_MESSAGE(static_cast<uint32_t>(decl.spec.mipLevels) == desc.mipLevels,
				"mip 不符: " << desc.name);
			CHECK_MESSAGE(decl.spec.history == desc.history, "history 不符: " << desc.name);
			checkExtentMatches(decl.spec.extent, desc);
		}
		CHECK_MESSAGE(matches >= 1, "desc 没有对应声明: " << desc.name);
	}

	// 反向：catalog 里每个物理名都在 desc 集合（无多/漏）。
	for (const auto& decl : decls) {
		bool found = false;
		for (const auto& item : descs)
			if (item.desc.name == decl.spec.name)
				found = true;
		CHECK_MESSAGE(found, "catalog 多出 upscale 物理名: " << decl.spec.name);
	}
	// 物理名覆盖与 desc 集合大小一致（无漏、无重造）。
	{
		std::vector<std::string_view> names;
		for (const auto& decl : decls) {
			bool seen = false;
			for (auto n : names)
				if (n == decl.spec.name)
					seen = true;
			if (!seen)
				names.push_back(decl.spec.name);
		}
		CHECK(names.size() == descs.size());
	}
}

TEST_CASE("math_view_catalog：多逻辑视图 + 查询正反锚 + 参数缓冲 + upscale_out") {
	clearGraphExtensionsForTests();
	// 同一物理附件的两个逻辑视图。
	{
		const ImageViewDecl* shading = findImageViewDecl("upscale_spd_mips.shading");
		const ImageViewDecl* luma = findImageViewDecl("upscale_spd_mips.luma");
		REQUIRE(shading != nullptr);
		REQUIRE(luma != nullptr);
		CHECK(shading->spec.name == kUpscaleSpdMipsName);
		CHECK(luma->spec.name == kUpscaleSpdMipsName);
		CHECK(shading->viewName != luma->viewName);
		CHECK(shading->spec.mipLevels == 8u);
		CHECK(luma->spec.mipLevels == 8u);
	}
	{
		const ImageViewDecl* fd =
			findImageViewDecl("upscale_intermediate_fp16x1.farthestDepth");
		const ImageViewDecl* li =
			findImageViewDecl("upscale_intermediate_fp16x1.lumaInstability");
		REQUIRE(fd != nullptr);
		REQUIRE(li != nullptr);
		CHECK(fd->spec.name == kUpscaleIntermediateFp16x1Name);
		CHECK(li->spec.name == kUpscaleIntermediateFp16x1Name);
		CHECK(fd->viewName != li->viewName);
	}

	// findImageViewDecl 正反例（内建表）。
	CHECK(findImageViewDecl("gbuffer_albedo") != nullptr);
	CHECK(findImageViewDecl("upscale_out") != nullptr);
	CHECK(findImageViewDecl("no_such_view") == nullptr);
	CHECK(findImageViewDecl("upscale_param_buffer") == nullptr);  // Buffer 不在 Image 表
	CHECK(findBufferViewDecl("upscale_param_buffer") != nullptr);
	CHECK(findBufferViewDecl("no_such_buffer") == nullptr);
	CHECK(findBufferViewDecl("gbuffer_albedo") == nullptr);  // Image 不在 Buffer 表

	// Buffer 声明字段（独立期望）。
	{
		const BufferViewDecl* param = findBufferViewDecl("upscale_param_buffer");
		REQUIRE(param != nullptr);
		CHECK(param->spec.name == kUpscaleParamBufferName);
		CHECK(param->spec.kind == BufferViewKind::reflectStruct);
		CHECK(param->spec.reflectSchema == "UpscaleTrainableParams");
		CHECK(param->spec.resident);
		CHECK(param->spec.fixedPoint == FixedPointMode::none);
		CHECK(param->spec.adjoint == AdjointPolicy::same);
	}

	// upscale_out：adjoint == promoteF32、slices 恰 2 片（radianceRgb 3 通道可微 + unused 1）。
	{
		const ImageViewDecl* out = findImageViewDecl("upscale_out");
		REQUIRE(out != nullptr);
		CHECK(out->spec.adjoint == AdjointPolicy::promoteF32);
		CHECK(out->spec.encoding == StorageEncoding::f16);
		CHECK(out->spec.physicalChannels == 4u);
		CHECK(out->spec.slices[0].laneOffset == 0u);
		CHECK(out->spec.slices[0].laneCount == 3u);
		CHECK(out->spec.slices[0].semantic == ChannelSemantic::radianceRgb);
		CHECK(out->spec.slices[0].differentiable);
		CHECK(out->spec.slices[1].laneOffset == 3u);
		CHECK(out->spec.slices[1].laneCount == 1u);
		CHECK(out->spec.slices[1].semantic == ChannelSemantic::unused);
		CHECK_FALSE(out->spec.slices[1].differentiable);
		CHECK(out->spec.slices[2].laneCount == 0u);
		CHECK(out->spec.slices[3].laneCount == 0u);
	}
}

TEST_CASE("math_view_catalog：adjoint 策略逐表独立期望") {
	clearGraphExtensionsForTests();
	int gbufSame = 0;
	int gbufPromote = 0;
	for (const auto& decl : gbufferImageViewDecls()) {
		if (decl.spec.adjoint == AdjointPolicy::same)
			++gbufSame;
		if (decl.spec.adjoint == AdjointPolicy::promoteF32)
			++gbufPromote;
	}
	CHECK(gbufSame == 1);
	CHECK(gbufPromote == 4);
	{
		const ImageViewDecl* pos = findImageViewDecl(kGBufferPositionName);
		REQUIRE(pos != nullptr);
		CHECK(pos->spec.adjoint == AdjointPolicy::same);
	}
	for (std::string_view name : kExpectedGBufferPromoteF32) {
		const ImageViewDecl* decl = findImageViewDecl(name);
		REQUIRE(decl != nullptr);
		CHECK_MESSAGE(decl->spec.adjoint == AdjointPolicy::promoteF32, "期望 promoteF32: " << name);
	}

	int upNonDiff = 0;
	int upSame = 0;
	int upPromote = 0;
	for (const auto& decl : upscaleImageViewDecls()) {
		if (decl.spec.adjoint == AdjointPolicy::nonDiff)
			++upNonDiff;
		if (decl.spec.adjoint == AdjointPolicy::same)
			++upSame;
		if (decl.spec.adjoint == AdjointPolicy::promoteF32)
			++upPromote;
	}
	CHECK(upNonDiff == 8);
	CHECK(upSame == 1);
	CHECK(upPromote == 16);
	for (std::string_view name : kExpectedUpscaleNonDiff) {
		const ImageViewDecl* decl = findImageViewDecl(name);
		REQUIRE(decl != nullptr);
		CHECK_MESSAGE(decl->spec.adjoint == AdjointPolicy::nonDiff, "期望 nonDiff: " << name);
	}
	{
		const ImageViewDecl* dilatedDepth = findImageViewDecl(kUpscaleDilatedDepthName);
		REQUIRE(dilatedDepth != nullptr);
		CHECK(dilatedDepth->spec.adjoint == AdjointPolicy::same);
	}
}

TEST_CASE("math_view_catalog：扩展注册面正反锚（注册序/门牌追加/重复与空 id 拒绝/注销恢复）") {
	clearGraphExtensionsForTests();
	const ImageViewDecl fakeImage = makeFakeExtensionImage();
	const BufferViewDecl fakeBuffer = makeFakeExtensionBuffer();
	CHECK(imageViewSpecVocabulary().size() == 30u);
	CHECK(bufferViewSpecVocabulary().size() == 1u);
	CHECK(findImageViewDecl("fake_ext_view") == nullptr);
	CHECK(findBufferViewDecl("fake_ext_buffer") == nullptr);
	CHECK(imageViewDeclById(ViewSpecId{31}) == nullptr);
	CHECK(bufferViewDeclById(ViewSpecId{1026}) == nullptr);

	registerMathViewCatalogExtension(MathViewCatalogExtensionDesc{.id = "fake",
		.imageDecls = std::span<const ImageViewDecl>{&fakeImage, 1u},
		.bufferDecls = std::span<const BufferViewDecl>{&fakeBuffer, 1u}});
	CHECK(findImageViewDecl("fake_ext_view") == &fakeImage);
	CHECK(findBufferViewDecl("fake_ext_buffer") == &fakeBuffer);
	const auto imageVocab = imageViewSpecVocabulary();
	const auto bufferVocab = bufferViewSpecVocabulary();
	REQUIRE(imageVocab.size() == 31u);
	REQUIRE(bufferVocab.size() == 2u);
	CHECK(imageVocab.back().first == "fake_ext_view");
	CHECK(static_cast<uint32_t>(imageVocab.back().second) == 31u);
	CHECK(bufferVocab.back().first == "fake_ext_buffer");
	CHECK(static_cast<uint32_t>(bufferVocab.back().second) == 1026u);
	CHECK(imageViewDeclById(ViewSpecId{31}) == &fakeImage);
	CHECK(bufferViewDeclById(ViewSpecId{1026}) == &fakeBuffer);
	CHECK(bufferViewDeclById(ViewSpecId{1025}) != nullptr);  // 内建 upscale 参缓冲在 1025

	// 重复 id / 空 id → 响亮失败；未登记 id 注销 = 无操作。
	CHECK_THROWS_AS(registerMathViewCatalogExtension(MathViewCatalogExtensionDesc{
		.id = "fake", .imageDecls = std::span<const ImageViewDecl>{&fakeImage, 1u}}),
		std::runtime_error);
	CHECK_THROWS_AS(registerMathViewCatalogExtension(MathViewCatalogExtensionDesc{
		.id = "", .imageDecls = std::span<const ImageViewDecl>{&fakeImage, 1u}}),
		std::runtime_error);
	unregisterMathViewCatalogExtension("not_registered");

	unregisterMathViewCatalogExtension("fake");
	CHECK(findImageViewDecl("fake_ext_view") == nullptr);
	CHECK(findBufferViewDecl("fake_ext_buffer") == nullptr);
	CHECK(imageViewSpecVocabulary().size() == 30u);
	CHECK(bufferViewSpecVocabulary().size() == 1u);
	CHECK(imageViewDeclById(ViewSpecId{31}) == nullptr);
	CHECK(bufferViewDeclById(ViewSpecId{1026}) == nullptr);
}

}  // namespace Knodax
