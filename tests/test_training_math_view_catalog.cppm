module;
#include <doctest/doctest.h>
#include <array>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

/**
 * test_training_math_view_catalog —— 训练自持视图目录扩展契约（纯 CPU，零设备）。
 *
 * 训练视图表（19 Image / 6 Buffer + `temporal` 两态）已迁出图编译器，经扩展 onRegister
 * 登记进 `math_view_catalog`（`training_view_catalog` 模块导出）。本测试显式注册训练
 * 扩展后验证：
 *  1. 19/6 表全过校验器；`trainingImageViewDecls(false)==14` / `(true)==19`、
 *     `trainingBufferViewDecls(false)==3` / `(true)==6`；base 是 all 前缀。
 *  2. 与 `trainingImageAttachmentDescs(false/true)` 逐字段对账（格式/mip/history/extent、
 *     名字顺序、temporal 两态）；viewName 全局唯一（内建 30 Image + 1 Buffer + 训练 19 + 6
 *     = 56）。
 *  3. 查询正反锚：find* 查到训练视图/buffer；门牌顺序保持（内建 30 image → 训练第一张 =
 *     ViewSpecId 31；Buffer 1025 = upscale param，1026 = 训练第一枚）；训练 Image 全 nonDiff、
 *     velocity / temporal_diff 切片抽查。
 *  4. 训练 Buffer 字段独立期望（6 项逐字段）+ `fixedPointAnchor` 源码锚正例。
 *  5. 扩展清理（`clearGraphExtensionsForTests` 触发 onUnregister）后训练视图不可查、词表/
 *     门牌恢复内建计数。
 *
 * ## 变异红线声明（哪个变异让我红）
 *  M1. 改训练任一 `viewName` / `spec.name` / 计数 → 用例 1 唯一性/对账/计数红；
 *  M2. 改 encoding / physicalChannels / extent / mip / history → 与
 *      `trainingImageAttachmentDescs(两态)` 逐字段对账红；
 *  M3. 训练表顺序改变 → 名字顺序断言 / 门牌编号断言（训练第一张 = ViewSpecId 31）红；
 *  M4. 训练 Buffer 任一字段（含 `training_prev_out_dgrad_accum` 的 s32 / perFrameDynamic /
 *      scale 0 / adjoint fixedPointBuffer / resident false / `fixedPointAnchor` 串）或删改
 *      shader 里的 `temporalAccumScale` 签名 → 用例 4 红；
 *  M5. 训练 Image 任一 adjoint 改非 nonDiff → 用例 3 全 nonDiff 断言红；
 *  M6. 扩展注销不恢复（或 onRegister 未登记表）→ 未注册/清理后断言红。
 */
export module test_training_math_view_catalog;

import kdxstd;
import file_io;
import math_view;
import math_view_catalog;
import training_view_catalog;  // 训练自持视图表（新模块）
import training_graph_attachments;  // trainingImageAttachmentDescs() / kTraining*（Stage 5 训练自持）
import render_graph;  // RgAttachmentDesc / kUpscaleParamBufferName
import render_graph_features;  // clearGraphExtensionsForTests
import subsystem_identity;
import training_config;
import training_graph_extension;  // registerTrainingGraphExtensions

namespace Knodax {
namespace {

/** 测试隔离：清空图扩展表并按 enabled=true 注册训练扩展（其 onRegister 登记目录）；析构清空。 */
class TrainingExtensionGuard {
  public:
	TrainingExtensionGuard() {
		clearGraphExtensionsForTests();
		auto config = std::make_shared<TrainingConfig>();
		config->enabled = true;
		SubsystemConfigs configs;
		configs.entries.push_back(SubsystemConfigEntry{.id = "training",
			.blob = SubsystemConfigBlob{.value = config}});
		registerTrainingGraphExtensions(configs);
	}
	TrainingExtensionGuard(const TrainingExtensionGuard&) = delete;
	TrainingExtensionGuard& operator=(const TrainingExtensionGuard&) = delete;
	~TrainingExtensionGuard() { clearGraphExtensionsForTests(); }
};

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

/** 读仓库相对路径文本（机制同 test_math_view_catalog::readFile）。 */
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

TEST_CASE("math_view_catalog：Training 全表校验 + trainingImageAttachmentDescs 逐字段对账（基础/temporal 两态）") {
	clearGraphExtensionsForTests();
	CHECK(trainingImageViewDecls(true).size() == 19u);
	CHECK(trainingBufferViewDecls(true).size() == 6u);
	// 未注册训练扩展时训练视图不可查（编译器对内建之外零假设）。
	CHECK(findImageViewDecl(kTrainingGtName) == nullptr);
	CHECK(imageViewSpecVocabulary().size() == 30u);
	CHECK(bufferViewSpecVocabulary().size() == 1u);

	const TrainingExtensionGuard extension;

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

	// 训练表过校验器 + 单视图键 = 物理名 + mip=1。
	for (const auto& decl : trainingAllImages) {
		CHECK(isValidImageViewSpec(decl.spec));
		CHECK_FALSE(decl.viewName.empty());
		CHECK(decl.viewName == decl.spec.name);
		CHECK(decl.spec.mipLevels == 1u);
	}
	for (const auto& decl : trainingAllBuffers) {
		CHECK(isValidBufferViewSpec(decl.spec));
		CHECK_FALSE(decl.viewName.empty());
		CHECK(decl.viewName == decl.spec.name);
	}
	// base 是 all 的前缀（顺序 = 基础在前、temporal 在后）。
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

	// 所有 viewName 全局唯一（内建 30 Image + 1 Buffer + 训练 19 + 6 = 56）。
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

	// 扩展描述字段：id="training"，全量 19/6。
	{
		const MathViewCatalogExtensionDesc desc = trainingViewCatalogExtension();
		CHECK(desc.id == "training");
		CHECK(desc.imageDecls.size() == 19u);
		CHECK(desc.bufferDecls.size() == 6u);
	}

	// 与 trainingImageAttachmentDescs(false/true) 逐字段对账。
	for (bool temporal : {false, true}) {
		const auto descs = trainingImageAttachmentDescs(temporal);
		const auto decls = trainingImageViewDecls(temporal);
		CHECK(descs.size() == (temporal ? 19u : 14u));
		CHECK(decls.size() == descs.size());
		for (size_t i = 0; i < decls.size(); ++i)
			CHECK(decls[i].viewName == decls[i].spec.name);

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
		for (const auto& decl : decls) {
			int matches = 0;
			for (const RgAttachmentDesc& desc : descs)
				if (std::string_view{desc.name} == decl.spec.name)
					++matches;
			CHECK_MESSAGE(matches == 1, "training catalog 多出/漏配物理名: " << decl.spec.name);
		}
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

TEST_CASE("math_view_catalog：Training 查询正反锚 + 门牌编号保持 + adjoint 全 nonDiff + 清理恢复") {
	clearGraphExtensionsForTests();
	CHECK(findImageViewDecl(kTrainingGtName) == nullptr);
	CHECK(findBufferViewDecl(kTrainingGtBufferName) == nullptr);
	CHECK(imageViewSpecVocabulary().size() == 30u);
	CHECK(bufferViewSpecVocabulary().size() == 1u);
	CHECK(imageViewDeclById(ViewSpecId{31}) == nullptr);
	CHECK(bufferViewDeclById(ViewSpecId{1026}) == nullptr);

	{
		const TrainingExtensionGuard extension;
		// find* 查到训练视图/buffer（含 temporal 项）；错 kind 不串表。
		CHECK(findImageViewDecl(kTrainingGtName) != nullptr);
		CHECK(findImageViewDecl(kTrainingPrevOutDgradName) != nullptr);
		CHECK(findImageViewDecl(kTrainingPrevOutDgradAccumName) == nullptr);
		CHECK(findBufferViewDecl(kTrainingGtBufferName) != nullptr);
		CHECK(findBufferViewDecl(kTrainingPrevOutDgradAccumName) != nullptr);
		CHECK(findBufferViewDecl(kTrainingGtName) == nullptr);

		// 门牌顺序/编号保持：内建 30 image → 训练第一张 = ViewSpecId 31；
		// Buffer 1025 = upscale param，1026 = 训练第一枚。
		const auto trainingAllImages = trainingImageViewDecls(true);
		const auto trainingAllBuffers = trainingBufferViewDecls(true);
		const auto imageVocab = imageViewSpecVocabulary();
		const auto bufferVocab = bufferViewSpecVocabulary();
		REQUIRE(imageVocab.size() == 49u);
		REQUIRE(bufferVocab.size() == 7u);
		CHECK(static_cast<uint32_t>(imageVocab[30].second) == 31u);
		CHECK(imageVocab[30].first == kTrainingGtName);
		CHECK(static_cast<uint32_t>(imageVocab[48].second) == 49u);
		CHECK(imageVocab[48].first == kTrainingPrevOutDgradName);
		CHECK(imageViewDeclById(ViewSpecId{30}) != nullptr);
		CHECK(imageViewDeclById(ViewSpecId{31}) == &trainingAllImages[0]);
		CHECK(imageViewDeclById(ViewSpecId{49}) == &trainingAllImages[18]);
		CHECK(imageViewDeclById(ViewSpecId{50}) == nullptr);
		CHECK(bufferVocab[0].first == kUpscaleParamBufferName);
		CHECK(static_cast<uint32_t>(bufferVocab[0].second) == 1025u);
		CHECK(bufferVocab[1].first == kTrainingGtBufferName);
		CHECK(static_cast<uint32_t>(bufferVocab[1].second) == 1026u);
		REQUIRE(bufferVocab.size() == 7u);
		CHECK(static_cast<uint32_t>(bufferVocab.back().second) == 1031u);
		CHECK(bufferViewDeclById(ViewSpecId{1025}) != nullptr);
		CHECK(bufferViewDeclById(ViewSpecId{1026}) == &trainingAllBuffers[0]);
		CHECK(bufferViewDeclById(ViewSpecId{1031}) == &trainingAllBuffers[5]);
		CHECK(bufferViewDeclById(ViewSpecId{1032}) == nullptr);

		// training Image 全 nonDiff（梯度侧终端/常数输入）。
		for (const auto& decl : trainingAllImages) {
			CHECK_MESSAGE(decl.spec.adjoint == AdjointPolicy::nonDiff,
				"training image 期望 nonDiff: " << decl.viewName);
		}
		// slices 内容抽查 velocity 与 temporal_diff。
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

	// 清理（guard 析构触发 onUnregister）后训练视图不可查、词表/门牌恢复内建。
	CHECK(findImageViewDecl(kTrainingGtName) == nullptr);
	CHECK(findBufferViewDecl(kTrainingGtBufferName) == nullptr);
	CHECK(imageViewSpecVocabulary().size() == 30u);
	CHECK(bufferViewSpecVocabulary().size() == 1u);
	CHECK(imageViewDeclById(ViewSpecId{31}) == nullptr);
	CHECK(bufferViewDeclById(ViewSpecId{1026}) == nullptr);
}

TEST_CASE("math_view_catalog：Training Buffer 字段独立期望 + fixedPointAnchor 源码锚正例") {
	clearGraphExtensionsForTests();
	const TrainingExtensionGuard extension;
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
