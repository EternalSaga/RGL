module training_graph_extension:impl;

import kdxentt;
import kdxstd;
import kdxvk;
import kdxlogger;
import render_graph_features;
import render_graph;
import training_pass_states;
import training_graph_vocabulary;
import training_graph_attachments;
import training_buffer_registration;
import training_buffer_barriers;
import training_view_catalog;
import training_recipe_catalog;
import training_compute_exec_metadata_generated;
import training_compute_bindings_generated;
import compute_reflection_registry;
import math_view_catalog;
import math_recipe_catalog;
import runtime_config;
import training_config;
import subsystem_identity;
import subsystem_manifest;
import vkerror;
import training_graph_extension;

namespace Knodax {

namespace {

/** 从 registry ctx 的中性 `SubsystemConfigs` 取训练配置（blob → `TrainingConfig` cast）。 */
const TrainingConfig* trainingConfigOf(entt::registry& registry) {
	const auto* configs = registry.ctx().find<SubsystemConfigs>();
	if (configs == nullptr)
		return nullptr;
	const SubsystemConfigBlob* blob = configs->find("training");
	if (blob == nullptr || !blob->value)
		return nullptr;
	return static_cast<const TrainingConfig*>(blob->value.get());
}

}  // namespace


/** 训练扩展 id（同一个扩展只能注册一次）。 */
inline constexpr std::string_view kTrainingGraphExtensionId = "training";

/** 训练命名能力位（`RgImplementationDesc::requiresExtensionCapabilities` 引用）。 */
inline constexpr std::string_view kTrainingCapabilityKey = "upscaleTraining";

namespace {

/** 从扩展上下文的裸指针取训练配置（type-erased context 的唯一解释点）。 */
const TrainingConfig* trainingConfigOf(const void* context) {
	return static_cast<const TrainingConfig*>(context);
}

/** 训练图扩展的 feature 目录项（`upscale.train`，提供集 = l2/l2_temporal 并集超集）。 */
void addTrainingImplementations(RgFeatureCatalog& catalog, const void*) {
	catalog.implementations.push_back(RgImplementationDesc{.id = std::string{kTrainingGraphFeatureId},
		.switchCost = RgSwitchCost::graph,
		.requiresCapabilities = {RgCapabilityKey::fsrUpscaler},
		.requiresExtensionCapabilities = {std::string{kTrainingCapabilityKey}},
		.requiresFeatures = {"aa.fsr"}, .after = {"aa.fsr"},
		.providesPasses = {std::string{kTrainingGtUploadState},
			std::string{kTrainingLossState}, std::string{kTrainingLossReduceState},
			std::string{kTrainingRcasAdjointState},
			std::string{kTrainingAccumAdjointState},
			std::string{kTrainingAccumLrAdjointState},
			std::string{kTrainingInstabilityAdjointState},
			std::string{kTrainingReactivityAdjointState},
			std::string{kTrainingDparamsReduceState},
			std::string{kTrainingPrevGtUploadState},
			std::string{kTrainingVelocityUploadState},
			std::string{kTrainingTemporalDlossState},
			std::string{kTrainingTemporalPrevOutClearState},
			std::string{kTrainingTemporalPrevOutAdjointState},
			std::string{kTrainingTemporalPrevOutFinalizeState},
			std::string{kTrainingPrevOutCommitPassName}},
		.providesAttachments = {std::string{kTrainingGtName},
			std::string{kTrainingDlossName}, std::string{kTrainingLossPartialName},
			std::string{kTrainingLossReadoutName}, std::string{kTrainingRcasDinputName},
			std::string{kTrainingDparamsPartialName},
			std::string{kTrainingAccumPartialName},
			std::string{kTrainingAccumDmaskLocalName},
			std::string{kTrainingAccumDlumaLocalName},
			std::string{kTrainingAccumDmaskName}, std::string{kTrainingAccumDlumaName},
			std::string{kTrainingReactivityPartialName},
			std::string{kTrainingDparamsReadoutName}, std::string{kTrainingGtBufferName},
			std::string{kTrainingLossScalarBufferName},
			std::string{kTrainingDparamsBufferName},
			std::string{kTrainingInstabilityDmaskName},
			std::string{kTrainingPrevOutName}, std::string{kTrainingPrevGtName},
			std::string{kTrainingVelocityName}, std::string{kTrainingTemporalDiffName},
			std::string{kTrainingPrevGtBufferName},
			std::string{kTrainingVelocityBufferName},
			std::string{kTrainingPrevOutDgradName},
			std::string{kTrainingPrevOutDgradAccumName}}});
}

/** 训练节点参数 schema：`loss` 枚举（l2 / l2_temporal，graph 生效档）。 */
void addTrainingNodeParamSchemas(RgFeatureCatalog& catalog, const void*) {
	catalog.nodeParams.push_back(RgNodeParamSchema{.node = std::string{kTrainingGraphFeatureId}, .slot = "",
		.params = {
			RgParamDesc{.name = "loss", .type = RgParamType::enumeration,
				.effect = RgParamEffect::graph, .defaultText = "l2",
				.choices = {"l2", "l2_temporal"}},
		},
		.effect = RgParamEffect::graph});
}

/** 扩展意图种子：训练激活时置 backprop、启用 `upscale.train` 并种入 loss 形态参数。 */
void seedTrainingIntent(RgGraphState& state, const void* context) {
	const auto* config = trainingConfigOf(context);
	const bool active = config != nullptr && config->enabled;
	state.backprop = active;
	RgFeatureState feature{.id = std::string{kTrainingGraphFeatureId}, .enabled = active};
	if (active)
		feature.params.push_back(RgParamValue{.name = "loss",
			.text = config->loss == "l2_temporal" ? "l2_temporal" : "l2"});
	state.orthogonal.push_back(std::move(feature));
}

/** 训练 plan 脚本声明：激活且 `aa.fsr` 生效时装载 `upscale_train_plan.lua`。 */
std::vector<RgGraphExtensionPlanScript> trainingPlanScripts(const void* context,
	const RuntimeConfig& runtime) {
	const auto* config = trainingConfigOf(context);
	if (config == nullptr || !config->enabled || runtime.aa != AaMode::fsr)
		return {};
	return {RgGraphExtensionPlanScript{
		.featureId = std::string{kTrainingGraphFeatureId},
		.scriptFile = "upscale_train_plan.lua"}};
}

/** 训练资源登记：激活时登记训练 buffer 附件字节（GT/标量/dParams/时域/转置累加）。 */
void registerTrainingResources(const void* context, std::array<uint32_t, 2> outputExtent,
	std::array<uint32_t, 2> renderExtent) {
	const auto* config = trainingConfigOf(context);
	if (config == nullptr || !config->enabled)
		return;
	registerTrainingGraphAttachments(
		vk::Extent2D{outputExtent[0], outputExtent[1]},
		vk::Extent2D{renderExtent[0], renderExtent[1]});
}

/** 训练命名能力位：仅激活且存在配置时为真。 */
bool trainingCapabilityAvailable(const void* context) {
	const auto* config = trainingConfigOf(context);
	return config != nullptr && config->enabled;
}

/** 扩展词表回调：训练自持名字 / compute pass state / 特性 id（注册期上报，静态只读）。 */
RgGraphExtensionVocabulary trainingVocabulary(const void*) {
	return trainingGraphExtensionVocabulary();
}

/** 注册期挂钩：登记训练自持 view / recipe 目录、compute 反射表与图计划同步 buffer（即使 enabled=false，只要扩展被注册即登记）。 */
void registerTrainingCatalogs(const void*) {
	registerMathViewCatalogExtension(trainingViewCatalogExtension());
	try {
		registerMathRecipeCatalogExtension(trainingRecipeCatalogExtension());
		// Stage 6（债-242）：训练 compute metadata/binding 表归训练目标；经中性注册面登记供
		// 编译器查询「基础表 → 扩展注册序」（id 与图扩展同键，onUnregister 按同一键注销）。
		registerComputeReflectionExtension(kTrainingGraphExtensionId,
			trainingComputeShaderExecMetadata(), trainingComputeBindingTableRows());
	} catch (...) {
		unregisterComputeReflectionExtension(kTrainingGraphExtensionId);
		unregisterMathRecipeCatalogExtension(kTrainingGraphExtensionId);
		unregisterMathViewCatalogExtension(kTrainingGraphExtensionId);
		throw;
	}
	// 图计划同步 buffer：训练 accum 缓冲的图内写×读共享由图的 buffer 屏障计划负责
	// （`isGraphPlanSyncedBuffer` 中性名册；Stage 5 起训练自登记）。
	registerGraphPlanSyncedBuffer(kTrainingPrevOutDgradAccumName);
}

/** 清理期挂钩：按注册反序注销图计划同步 buffer、训练 compute 反射表与 view / recipe 目录。 */
void unregisterTrainingCatalogs(const void*) {
	unregisterGraphPlanSyncedBuffer(kTrainingPrevOutDgradAccumName);
	unregisterComputeReflectionExtension(kTrainingGraphExtensionId);
	unregisterMathRecipeCatalogExtension(kTrainingGraphExtensionId);
	unregisterMathViewCatalogExtension(kTrainingGraphExtensionId);
}

/** provider 未装载时的结构化拒绝兜底（仅训练特性；其它 feature id 返回空不接管）。 */
RgFeaturePlanFn trainingPlanFallback(std::string_view featureId, const void*) {
	if (featureId != kTrainingGraphFeatureId)
		return {};
	return [feature = std::string{featureId}](const RgGraphDesc&, const RgPlanInput&) {
		RgFeaturePlan plan;
		plan.refusal = RgRefusal{.code = RgRefusalCode::legacyNotPlanned,
			.feature = feature, .anchor = "plan",
			.message = "训练图特性 '" + feature + "' 的 plan owner 是 Lua 脚本 "
				"upscale_train_plan.lua；当前没有挂载其 LuaPlanProvider"
				"（训练子系统未声明/未装载，或 provider 装载失败）"};
		return plan;
	};
}

}  // namespace

/**
 * 构造训练图扩展描述符。
 * @param context 不透明上下文（实际为 `TrainingConfig`；调用方保证其始终可读）
 * @return 可注册的扩展描述符
 */
RgGraphExtensionDesc trainingGraphExtension(std::shared_ptr<const void> context) {
	return RgGraphExtensionDesc{
		.id = kTrainingGraphExtensionId,
		.context = std::move(context),
		.addImplementations = &addTrainingImplementations,
		.addNodeParamSchemas = &addTrainingNodeParamSchemas,
		.seedIntent = &seedTrainingIntent,
		.planScripts = &trainingPlanScripts,
		.registerResources = &registerTrainingResources,
		.vocabulary = &trainingVocabulary,
		.capabilityKey = kTrainingCapabilityKey,
		.capabilityAvailable = &trainingCapabilityAvailable,
		.planFunction = &trainingPlanFallback,
		.onRegister = &registerTrainingCatalogs,
		.onUnregister = &unregisterTrainingCatalogs,
		.externalBufferBarriers = &trainingExternalBufferBarriers,
	};
}

/**
 * 启动期注册训练图扩展（从 `SubsystemConfigs` 取 `"training"` 配置 blob）。
 * 未声明训练子系统/无配置 blob = 零注册（编译器看不到训练语义）。
 * @param configs 本次启动的子系统配置仓储
 */
void registerTrainingGraphExtensions(const SubsystemConfigs& configs) {
	const SubsystemConfigBlob* blob = configs.find("training");
	if (blob == nullptr || !blob->value)
		return;
	registerGraphExtension(trainingGraphExtension(blob->value));
}


/** AfterRenderer 回调：训练子系统装配期回显（声明且 enabled 时一次；未声明/关档 = 零动作）。 */
void trainingAfterRendererHook(entt::registry& registry) {
	const auto* config = trainingConfigOf(registry);
	if (config == nullptr || !config->enabled)
		return;
	if (auto* logger = KDXLogger::getInstance())
		logger->info("training: 已装配（dataset='{}' frame_index={} loss={}；loss 段在渲染图内，"
			"capability upscaleTraining=on）", config->dataset, config->frameIndex, config->loss);
}

/** 配置装载回调：严格解析 training.lua 并产出不透明 blob。 */
std::expected<std::optional<SubsystemConfigBlob>, Error> trainingLoadConfig(
	const SubsystemEntry& entry, std::string_view configDir) {
	if (!entry.config.has_value() || entry.config->empty())
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			"training config: training subsystem declared without config path"});
	const std::string path = std::string{configDir} + "/" + *entry.config;
	auto config = loadTrainingConfig(path);
	if (!config)
		return std::unexpected(std::move(config.error()));
	if (auto* logger = KDXLogger::getInstance())
		logger->info("training: mode={} dataset='{}' frame_index={} loss={}", config->enabled
			? "on" : "off", config->dataset, config->frameIndex, config->loss);
	auto storage = std::make_shared<const TrainingConfig>(std::move(*config));
	return std::optional<SubsystemConfigBlob>{
		SubsystemConfigBlob{.value = std::move(storage)}};
}

}  // namespace Knodax
