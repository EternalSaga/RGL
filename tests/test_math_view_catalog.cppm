module;
#include <doctest/doctest.h>
#include <filesystem>
#include <initializer_list>
#include <string>
#include <utility>

/**
 * test_math_view_catalog —— 阶段 1 第 2/3 小步数学视图图附件声明目录契约（纯 CPU，零设备）。
 *
 * ## 被测契约
 *  1. 所有 ImageViewDecl 用 `isValidImageViewSpec` 通过、所有 BufferViewDecl 用
 *     `isValidBufferViewSpec` 通过；所有 `viewName` 全局唯一；数量 = G-buffer 5 +
 *     upscale Image 25（23 物理附件 + 2 个双逻辑视图拆分）+ training Image 19（基础 14 +
 *     temporal 5）= 49；Buffer = upscale 1 + training 6（基础 3 + temporal 3）= 7；
 *     全部 viewName 唯一共 56；`trainingImageViewDecls(false)==14` / `(true)==19`、
 *     `trainingBufferViewDecls(false)==3` / `(true)==6`。
 *  2. G-buffer 对账 `kGBufferAttachments`（独立来源）：5 项名字存在且
 *     `formatNameFor(encoding, channels) == desc.format`；extent = render scale 1、mip 1、
 *     history=false；反向无多/漏。
 *  3. Upscale 对账 `upscaleOwnAttachmentDescs()`（独立来源）：每个物理 desc 至少一个声明
 *     命中 `spec.name`，格式/mip/history 一致，extent 按 desc.extent / extentScale /
 *     extentBase 对账；反向每个声明物理名都在 desc 集合里（无多/漏）。
 *  4. Training 对账 `trainingImageAttachmentDescs(false/true)`（独立来源）：每个 desc 恰有
 *     一个对应 spec.name 声明，`formatNameFor == desc.format`、mip/history 一致、extent 用
 *     `checkExtentMatches` 对账；反向无多/漏；temporal=false 子集无 history=true 声明、
 *     temporal=true 中 `kTrainingPrevOutName` history==true；19 个名字顺序与常量表一致。
 *  5. 多逻辑视图断言 + 查询正反锚（find* 搜全部 G-buffer/upscale/training 表）+ 参数缓冲 +
 *     `upscale_out`；training Image 全 nonDiff。
 *  6. adjoint 逐表独立期望（G-buffer 5 项 + upscale nonDiff 8 / same 1 / promoteF32 16 +
 *     training 19 项全 nonDiff）。
 *  7. Training Buffer 字段独立期望表（6 项逐字段）：全部过校验器、名字集合 = 6 常量、
 *     `training_prev_out_dgrad_accum` 的 elementEncoding==s32 / fixedPoint==perFrameDynamic /
 *     fixedPointScale==0.0 / adjoint==fixedPointBuffer / resident==false；gt/velocity buffer
 *     gridExtent 分别 swapchain/render；dparams reflectStruct schema 名
 *     `UpscaleTrainableParamGrads`；`fixedPointAnchor` 源码锚正例（读
 *     `kdx/shaders/training_math_temporal.slang` 断言包含 anchor 串）。
 *
 * ## 变异红线声明（哪个变异让我红）
 *   M1. 改任一 `viewName`（撞名 / 脱离物理名前缀 / 单视图不再等于 spec.name）→ 用例 1 唯一性
 *       或前缀断言红；具名行另由 `findImageViewDecl` 正例红；
 *   M2. 改任一 `spec.name` 成图里不存在的名字 → G-buffer/upscale/training 对账的正/反向集合红；
 *   M3. 改 encoding / physicalChannels → 用例 2/3/4 `formatNameFor == desc.format` 红；
 *   M4. 改 extent（kind/scale/width/height）→ 用例 2（render scale 1）或用例 3/4 extent 对账红；
 *   M5. 改 mipLevels / history → 用例 2/3/4 与 desc 对账红（含 temporal=false 的 history 断言）；
 *   M6. 改切片使布局非法（有序/覆盖/空槽/强制不可微语义标可微）→ 用例 1 校验器红；改
 *       `upscale_out` 切片内容 → 用例 5 两片断言红；
 *   M7. 改任一 adjoint 值 → 用例 6 逐表期望（具名集合 + 计数）红；
 *   M8. 合并/拆分多逻辑视图（删掉一个 `.shading`/`.luma` 等或改共享物理名）→ 用例 1 计数
 *       （25 / 23 物理名）或用例 5 共享断言红；
 *   M9. 改 `upscale_param_buffer` 的 kind/reflectSchema/resident/adjoint → 用例 5 断言红
 *       （或校验器红）；
 *   M10. 改 training 6 个 buffer 的任一字段（含 `training_prev_out_dgrad_accum` 的 s32 /
 *        perFrameDynamic / scale 0 / adjoint fixedPointBuffer / resident false，或
 *        `fixedPointAnchor` 串）或删改 shader 里的 `temporalAccumScale` 签名 →
 *        用例 7 字段期望或源码锚正例红；training 两态表多/漏项 → 用例 1/4 计数与对账红。
 */
export module test_math_view_catalog;

import kdxstd;
import math_view;
import math_view_catalog;
import gbuffer_contract;
import render_graph;  // upscaleOwnAttachmentDescs() / trainingImageAttachmentDescs() / RgAttachmentDesc / k* 契约名
import file_io;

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

/** 独立期望：training 19 个 Image 名（顺序 = 基础 14 + temporal 追加 5，对账图附件工厂顺序）。 */
constexpr std::array<std::string_view, 19> kExpectedTrainingImageNames{{
	kTrainingGtName, kTrainingDlossName, kTrainingLossPartialName, kTrainingLossReadoutName,
	kTrainingRcasDinputName, kTrainingDparamsPartialName, kTrainingDparamsReadoutName,
	kTrainingAccumPartialName, kTrainingAccumDmaskLocalName, kTrainingAccumDlumaLocalName,
	kTrainingAccumDmaskName, kTrainingAccumDlumaName, kTrainingReactivityPartialName,
	kTrainingInstabilityDmaskName, kTrainingPrevOutName, kTrainingPrevGtName,
	kTrainingVelocityName, kTrainingTemporalDiffName, kTrainingPrevOutDgradName}};

/** 独立期望：training 6 个 Buffer 的逐字段值（不从被测表反推）。 */
struct ExpectedTrainingBuffer {
	std::string_view name;
	BufferViewKind kind;
	std::string_view reflectSchema;
	StorageEncoding elementEncoding;
	ExtentKind gridKind;
	float gridScale;
	FixedPointMode fixedPoint;
	double fixedPointScale;
	bool hasAnchor;
	bool resident;
	AdjointPolicy adjoint;
};

constexpr std::array<ExpectedTrainingBuffer, 6> kExpectedTrainingBuffers{{
	{kTrainingGtBufferName, BufferViewKind::linearGrid, "TrainingPixel", StorageEncoding::f32,
		ExtentKind::swapchain, 1.0f, FixedPointMode::none, 0.0, false, true,
		AdjointPolicy::nonDiff},
	{kTrainingLossScalarBufferName, BufferViewKind::scalar, "TrainingScalar",
		StorageEncoding::f32, ExtentKind::render, 1.0f, FixedPointMode::none, 0.0, false,
		false, AdjointPolicy::nonDiff},
	{kTrainingDparamsBufferName, BufferViewKind::reflectStruct,
		"UpscaleTrainableParamGrads", StorageEncoding::f32, ExtentKind::render, 1.0f,
		FixedPointMode::none, 0.0, false, false, AdjointPolicy::nonDiff},
	{kTrainingPrevGtBufferName, BufferViewKind::linearGrid, "TrainingPixel",
		StorageEncoding::f32, ExtentKind::swapchain, 1.0f, FixedPointMode::none, 0.0, false,
		true, AdjointPolicy::nonDiff},
	{kTrainingVelocityBufferName, BufferViewKind::linearGrid, "TrainingPixel",
		StorageEncoding::f32, ExtentKind::render, 1.0f, FixedPointMode::none, 0.0, false,
		true, AdjointPolicy::nonDiff},
	{kTrainingPrevOutDgradAccumName, BufferViewKind::linearGrid, "TrainingAccumCell",
		StorageEncoding::s32, ExtentKind::swapchain, 1.0f, FixedPointMode::perFrameDynamic,
		0.0, true, false, AdjointPolicy::fixedPointBuffer},
}};

/** 读仓库相对路径文本（机制同 test_upscale_param_registry::readFile）。 */
bool readFile(const std::string& rel, std::string& out) {
	const std::filesystem::path root
		= std::filesystem::path(KDX_SHADER_SRC_DIR).parent_path().parent_path();
	if (auto text = file_io::readText(root / rel)) {
		out = std::move(*text);
		return true;
	}
	return false;
}

}  // namespace

TEST_CASE("math_view_catalog：全表校验器通过 + viewName 全局唯一 + 数量锚") {
	const auto gbuffer = gbufferImageViewDecls();
	const auto upscaleImages = upscaleImageViewDecls();
	const auto upscaleBuffers = upscaleBufferViewDecls();
	const auto trainingBaseImages = trainingImageViewDecls(false);
	const auto trainingAllImages = trainingImageViewDecls(true);
	const auto trainingBaseBuffers = trainingBufferViewDecls(false);
	const auto trainingAllBuffers = trainingBufferViewDecls(true);
	CHECK(gbuffer.size() == 5u);
	CHECK(upscaleImages.size() == 25u);
	CHECK(upscaleBuffers.size() == 1u);
	CHECK(trainingBaseImages.size() == 14u);
	CHECK(trainingAllImages.size() == 19u);
	CHECK(trainingBaseBuffers.size() == 3u);
	CHECK(trainingAllBuffers.size() == 6u);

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
	for (const auto& decl : trainingAllImages) {
		CHECK(isValidImageViewSpec(decl.spec));
		CHECK_FALSE(decl.viewName.empty());
		CHECK(decl.viewName == decl.spec.name);  // training 单视图 = 物理名
		CHECK(decl.spec.mipLevels == 1u);
	}
	for (const auto& decl : trainingAllBuffers) {
		CHECK(isValidBufferViewSpec(decl.spec));
		CHECK_FALSE(decl.viewName.empty());
		CHECK(decl.viewName == decl.spec.name);
	}

	// training base 是 all 的前缀（顺序 = 基础在前、temporal 在后）。
	REQUIRE(trainingBaseImages.size() <= trainingAllImages.size());
	for (size_t i = 0; i < trainingBaseImages.size(); ++i) {
		CHECK(trainingBaseImages[i].viewName == trainingAllImages[i].viewName);
		CHECK(trainingBaseImages[i].spec.name == trainingAllImages[i].spec.name);
	}
	REQUIRE(trainingBaseBuffers.size() <= trainingAllBuffers.size());
	for (size_t i = 0; i < trainingBaseBuffers.size(); ++i) {
		CHECK(trainingBaseBuffers[i].viewName == trainingAllBuffers[i].viewName);
		CHECK(trainingBaseBuffers[i].spec.name == trainingAllBuffers[i].spec.name);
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

	// 所有 viewName 全局唯一（Image 三表 + Buffer 两表合并看）：5+25+19+1+6 = 56。
	{
		std::vector<std::string_view> allNames;
		for (const auto& d : gbuffer)
			allNames.push_back(d.viewName);
		for (const auto& d : upscaleImages)
			allNames.push_back(d.viewName);
		for (const auto& d : trainingAllImages)
			allNames.push_back(d.viewName);
		for (const auto& d : upscaleBuffers)
			allNames.push_back(d.viewName);
		for (const auto& d : trainingAllBuffers)
			allNames.push_back(d.viewName);
		CHECK(allNames.size() == 56u);
		for (size_t i = 0; i < allNames.size(); ++i)
			for (size_t j = i + 1u; j < allNames.size(); ++j)
				CHECK_MESSAGE(allNames[i] != allNames[j],
					"viewName 重复: " << allNames[i]);
	}
}

TEST_CASE("math_view_catalog：G-buffer 与 kGBufferAttachments 逐字段对账") {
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

TEST_CASE("math_view_catalog：Training 与 trainingImageAttachmentDescs 逐字段对账（基础/temporal 两态）") {
	for (bool temporal : {false, true}) {
		const auto descs = trainingImageAttachmentDescs(temporal);
		const auto decls = trainingImageViewDecls(temporal);
		CHECK(descs.size() == (temporal ? 19u : 14u));
		CHECK(decls.size() == descs.size());

		// 顺序与名字集合：每项 viewName == spec.name。
		for (size_t i = 0; i < decls.size(); ++i) {
			CHECK(decls[i].viewName == decls[i].spec.name);
		}

		// 前向：每个 desc 恰有一个对应 spec.name 声明，格式/mip/history/extent 一致。
		for (const RgAttachmentDesc& desc : descs) {
			int matches = 0;
			for (const auto& decl : decls) {
				if (decl.spec.name != std::string_view{desc.name})
					continue;
				++matches;
				CHECK_MESSAGE(formatNameFor(decl.spec.encoding, decl.spec.physicalChannels)
						== std::string_view{desc.format},
					"training 格式不符: " << desc.name);
				CHECK_MESSAGE(static_cast<uint32_t>(decl.spec.mipLevels) == desc.mipLevels,
					"training mip 不符: " << desc.name);
				CHECK_MESSAGE(decl.spec.history == desc.history,
					"training history 不符: " << desc.name);
				checkExtentMatches(decl.spec.extent, desc);
			}
			CHECK_MESSAGE(matches == 1, "training desc 应恰有一个声明: " << desc.name);
		}

		// 反向：每个声明物理名都在 desc 集合且恰好一个（无多/漏）。
		for (const auto& decl : decls) {
			int matches = 0;
			for (const RgAttachmentDesc& desc : descs)
				if (std::string_view{desc.name} == decl.spec.name)
					++matches;
			CHECK_MESSAGE(matches == 1, "training catalog 多出/漏配物理名: " << decl.spec.name);
		}

		// temporal=false 子集无 history=true 声明；temporal=true 中 prev_out 为 history。
		if (!temporal) {
			for (const auto& decl : decls) {
				CHECK_FALSE(decl.spec.history);
				CHECK(decl.spec.name != kTrainingPrevOutName);
			}
		} else {
			const ImageViewDecl* prevOut = nullptr;
			for (const auto& decl : decls)
				if (decl.spec.name == kTrainingPrevOutName)
					prevOut = &decl;
			REQUIRE(prevOut != nullptr);
			CHECK(prevOut->spec.history);
		}
	}

	// 名字顺序独立期望（基础 14 + temporal 追加 5）。
	const auto allImages = trainingImageViewDecls(true);
	REQUIRE(allImages.size() == kExpectedTrainingImageNames.size());
	for (size_t i = 0; i < kExpectedTrainingImageNames.size(); ++i) {
		CHECK_MESSAGE(allImages[i].spec.name == kExpectedTrainingImageNames[i],
			"training image 顺序不符 @ " << i << ": " << allImages[i].spec.name);
	}
}

TEST_CASE("math_view_catalog：多逻辑视图 + 查询正反锚 + 参数缓冲 + upscale_out") {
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

	// findImageViewDecl 正反例（含 training 全量表查询）。
	CHECK(findImageViewDecl("gbuffer_albedo") != nullptr);
	CHECK(findImageViewDecl("upscale_out") != nullptr);
	CHECK(findImageViewDecl("no_such_view") == nullptr);
	CHECK(findImageViewDecl("upscale_param_buffer") == nullptr);  // Buffer 不在 Image 表
	CHECK(findImageViewDecl(kTrainingGtName) != nullptr);
	CHECK(findImageViewDecl(kTrainingPrevOutDgradName) != nullptr);  // temporal 项也可查
	CHECK(findImageViewDecl(kTrainingPrevOutDgradAccumName) == nullptr);  // Buffer 不在 Image 表
	CHECK(findBufferViewDecl("upscale_param_buffer") != nullptr);
	CHECK(findBufferViewDecl("no_such_buffer") == nullptr);
	CHECK(findBufferViewDecl("gbuffer_albedo") == nullptr);  // Image 不在 Buffer 表
	CHECK(findBufferViewDecl(kTrainingGtBufferName) != nullptr);
	CHECK(findBufferViewDecl(kTrainingPrevOutDgradAccumName) != nullptr);  // temporal buffer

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

	// training Image 全 nonDiff（梯度侧终端/常数输入），slices 内容抽查 velocity 与 temporal_diff。
	for (const auto& decl : trainingImageViewDecls(true)) {
		CHECK_MESSAGE(decl.spec.adjoint == AdjointPolicy::nonDiff,
			"training image 期望 nonDiff: " << decl.viewName);
	}
	{
		const ImageViewDecl* velocity = findImageViewDecl(kTrainingVelocityName);
		REQUIRE(velocity != nullptr);
		CHECK(velocity->spec.encoding == StorageEncoding::f32);
		CHECK(velocity->spec.physicalChannels == 4u);
		CHECK(velocity->spec.extent.kind == ExtentKind::render);
		CHECK(velocity->spec.slices[0].laneOffset == 0u);
		CHECK(velocity->spec.slices[0].laneCount == 2u);
		CHECK(velocity->spec.slices[0].semantic == ChannelSemantic::velocity2d);
		CHECK_FALSE(velocity->spec.slices[0].differentiable);
		CHECK(velocity->spec.slices[1].laneOffset == 2u);
		CHECK(velocity->spec.slices[1].laneCount == 1u);
		CHECK(velocity->spec.slices[1].semantic == ChannelSemantic::discreteId);
		CHECK(velocity->spec.slices[2].laneOffset == 3u);
		CHECK(velocity->spec.slices[2].laneCount == 1u);
		CHECK(velocity->spec.slices[2].semantic == ChannelSemantic::unused);
	}
	{
		const ImageViewDecl* diff = findImageViewDecl(kTrainingTemporalDiffName);
		REQUIRE(diff != nullptr);
		CHECK(diff->spec.slices[0].laneCount == 3u);
		CHECK(diff->spec.slices[0].semantic == ChannelSemantic::radianceRgb);
		CHECK(diff->spec.slices[1].laneOffset == 3u);
		CHECK(diff->spec.slices[1].semantic == ChannelSemantic::discreteId);
	}
}

TEST_CASE("math_view_catalog：adjoint 策略逐表独立期望") {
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

TEST_CASE("math_view_catalog：Training Buffer 字段独立期望 + fixedPointAnchor 源码锚正例") {
	const auto allBuffers = trainingBufferViewDecls(true);
	CHECK(allBuffers.size() == kExpectedTrainingBuffers.size());

	// 名字集合双向 = 6 个契约常量（无多/漏/重复）。
	for (const auto& expected : kExpectedTrainingBuffers) {
		int matches = 0;
		for (const auto& decl : allBuffers)
			if (decl.spec.name == expected.name)
				++matches;
		CHECK_MESSAGE(matches == 1, "training buffer 应恰有一项: " << expected.name);
	}
	for (const auto& decl : allBuffers) {
		bool found = false;
		for (const auto& expected : kExpectedTrainingBuffers)
			if (expected.name == decl.spec.name)
				found = true;
		CHECK_MESSAGE(found, "training catalog 多出 buffer: " << decl.spec.name);
	}

	// 逐项核对独立期望字段。
	for (const auto& expected : kExpectedTrainingBuffers) {
		const BufferViewDecl* decl = findBufferViewDecl(expected.name);
		REQUIRE_MESSAGE(decl != nullptr, "缺 training buffer: " << expected.name);
		const BufferViewSpec& spec = decl->spec;
		CHECK(isValidBufferViewSpec(spec));
		CHECK(decl->viewName == expected.name);
		CHECK(spec.name == expected.name);
		CHECK(spec.kind == expected.kind);
		CHECK_MESSAGE(spec.reflectSchema == expected.reflectSchema,
			"schema 不符: " << expected.name);
		CHECK(spec.elementEncoding == expected.elementEncoding);
		CHECK(spec.gridExtent.kind == expected.gridKind);
		CHECK(spec.gridExtent.scale == expected.gridScale);
		CHECK(spec.gridExtent.width == 0u);
		CHECK(spec.gridExtent.height == 0u);
		CHECK(spec.fixedPoint == expected.fixedPoint);
		CHECK(spec.fixedPointScale == expected.fixedPointScale);
		if (expected.hasAnchor)
			CHECK_FALSE(spec.fixedPointAnchor.empty());
		else
			CHECK(spec.fixedPointAnchor.empty());
		CHECK(spec.resident == expected.resident);
		CHECK(spec.adjoint == expected.adjoint);
	}

	// 重点：training_prev_out_dgrad_accum 的定点规则与伴随策略。
	{
		const BufferViewDecl* accum = findBufferViewDecl(kTrainingPrevOutDgradAccumName);
		REQUIRE(accum != nullptr);
		CHECK(accum->spec.elementEncoding == StorageEncoding::s32);
		CHECK(accum->spec.fixedPoint == FixedPointMode::perFrameDynamic);
		CHECK(accum->spec.fixedPointScale == 0.0);
		CHECK(accum->spec.adjoint == AdjointPolicy::fixedPointBuffer);
		CHECK_FALSE(accum->spec.resident);
		CHECK(accum->spec.gridExtent.kind == ExtentKind::swapchain);
		CHECK(accum->spec.fixedPointAnchor
			== "float temporalAccumScale(uint n, uint splitBase)");

		// 源码锚正例：anchor 串逐字存在于训练时域 shader。
		std::string source;
		REQUIRE_MESSAGE(readFile("kdx/shaders/training_math_temporal.slang", source),
			"读取 kdx/shaders/training_math_temporal.slang 失败");
		CHECK(source.find(std::string{accum->spec.fixedPointAnchor}) != std::string::npos);
	}
	// 重点：gridExtent 档位（gt=swapchain / velocity=render）与 dparams schema。
	{
		const BufferViewDecl* gt = findBufferViewDecl(kTrainingGtBufferName);
		REQUIRE(gt != nullptr);
		CHECK(gt->spec.gridExtent.kind == ExtentKind::swapchain);
		CHECK(gt->spec.resident);
		const BufferViewDecl* velocity = findBufferViewDecl(kTrainingVelocityBufferName);
		REQUIRE(velocity != nullptr);
		CHECK(velocity->spec.gridExtent.kind == ExtentKind::render);
		CHECK(velocity->spec.resident);
		const BufferViewDecl* dparams = findBufferViewDecl(kTrainingDparamsBufferName);
		REQUIRE(dparams != nullptr);
		CHECK(dparams->spec.kind == BufferViewKind::reflectStruct);
		CHECK(dparams->spec.reflectSchema == "UpscaleTrainableParamGrads");
		CHECK_FALSE(dparams->spec.resident);
	}
}

}  // namespace Knodax
