module;
#include <entt/entt.hpp>
#include <glm/glm.hpp>
#include <fmt/format.h>
module main:rtgi_emissive;

import main;  // 分区 impl 单元显式 import 主接口
import :rtgi;  // collectRtgiEmissiveSamples
import rlstd;
import vk_device;
import vk_resources;
import rt_assembly;
import asset_table;
import scene_context;  // RtgiGridTuning
import runtime_config;
import rtgi_bake;     // RtgiGridParams
import rtgi_emissive_bake;
import vkerror;
import rllogger;

namespace RGL {

/**
 * P2 自发光烘焙的**启动期驱动**（门 `rtgi.emissive_bake`；在主体探针烘焙之后跑一次）。
 * 从 registry + UploadedAssets 采样材质 emissive 非零的发射面，调用 `RtgiEmissiveBake`
 * 生成独立 SH9 探针场并装槽；成功后点亮 `RtgiGridTuning::emissiveBakeConsume`（scene data
 * `reservedGi0.x`）。若主体体场可消费且同尺寸，再把自发光 9 个 SH 系数平面并入主体体场
 * （SH9 线性，源自发光纹理不动），并点亮 `volumeIncludesEmissive`（scene data `reservedGi0.w`）。
 * 空样本只出声不抛（场景可以没有自发光）；烘焙失败抛（门显式打开）。
 * @param vkDevice 设备层 @param vkResources 资源层 @param mainBake 主体探针网格烘焙（并入目标）
 * @param rtAssembly 已建 TLAS
 * @param registry 场景 registry @param assetTable 资产表 @param uploaded CPU 模型
 * @param runtime 运行配置（scale/range/门位） @param params 与主网格同一份格点参数
 */
void runRtgiEmissiveBake(RGL::DeviceContext& vkDevice, RGL::Resources& vkResources,
	RtgiBake& mainBake, const RtAssembly& rtAssembly, entt::registry& registry,
	const AssetTable& assetTable, const UploadedAssets& uploaded, const RuntimeConfig& runtime,
	const RtgiGridParams& params) {
	auto samples = collectRtgiEmissiveSamples(rtAssembly, registry, assetTable, uploaded);
	if (samples.empty()) {
		if (auto* logger = RLLogger::getInstance())
			logger->warn("rtgi: rtgi.emissive_bake=true 但场景没有带 emissive 的图元样本"
				"——自发光探针场保持占位（不采样）");
		return;
	}
	RtgiEmissiveBake emissiveBake(vkDevice, vkResources);
	const RtgiEmissiveBakeInput input{
		.tlasAddress = rtAssembly.tlasDeviceAddress(),
		.tlasSize = rtAssembly.tlasSize(),
		.emitters = std::move(samples),
		.params = params,
		.scale = runtime.rtgiEmissiveScale,
		.range = runtime.rtgiEmissiveRange,
	};
	if (auto ran = emissiveBake.run(input); !ran)
		throw std::runtime_error(fmt::format("rtgi: 自发光烘焙失败：{}",
			ran.error().describe()));
	auto* logger = RLLogger::getInstance();
	if (!emissiveBake.consumable()) {
		if (logger)
			logger->warn("rtgi: 自发光探针场已烘但 RGBA32F 不支持线性过滤——消费关闭");
		return;
	}
	auto& tuning = registry.ctx().get<RtgiGridTuning>();
	tuning.emissiveBakeConsume = true;
	if (!mainBake.consumable())
		return;
	const std::vector<float> planes
		= packGridFieldPlanes(emissiveBake.fieldCells(), gridProbeCount(params));
	if (planes.empty()) {
		if (logger)
			logger->warn("rtgi: 自发光场并入主体体场跳过（平面打包为空：probeCount={}）",
				gridProbeCount(params));
		return;
	}
	if (auto merged = mainBake.mergeFieldPlanes(planes, params); merged) {
		tuning.volumeIncludesEmissive = true;
		if (logger)
			logger->info("rtgi: 自发光 9 个 SH 平面已并入主体体场（reservedGi0.w=1；"
				"restir_init 跳过独立自发光场采样）");
	} else if (logger) {
		logger->warn("rtgi: 自发光场并入主体体场失败（{}）——保留独立自发光场采样",
			merged.error().describe());
	}
}

}  // namespace RGL
