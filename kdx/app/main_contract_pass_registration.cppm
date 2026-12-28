module;
// main 接口分片（main:contract_pass_registration）——从 main.cppm 拆出的声明切片。
// 仅供 main 各分区按需 import；不要再让所有 main:* 分区 import 整个 main
// （那会让每个分区的 import 闭包都背上主接口的全部依赖）。
export module main:contract_pass_registration;
import kdxvk;
import kdxstd;
import vk_device;
import vk_resources;
import render_target_cache;
import scene_data;
import compute_registry;
import vk_swapchain;
import sampler_library;
import rtgi_bake;

namespace Knodax {


/** A3d-1 材质标定 debug 视图片段装配（定义住分区 main:material_debug；门关 = 零设备调用）。 */
export void registerMaterialDebugPass(ComputeRegistry& registry, DeviceContext& device,
	Resources& resources, RenderTargetCache& rtCache, SceneDataService& sceneData,
	const std::optional<std::array<uint32_t, 5>>& gbSlots, vk::Extent2D renderExtent,
	bool decorated, uint32_t viewCode);


/**
 * ReSTIR DI 链的节点体登记（定义住分区 main:gi，与那条链的其它登记同族）。
 * 抽的判据 = "被测对象是 GI 的时域语义"（与 assembleBackEnd 的后端装配顺序不同轴）；
 * 同时把 assembleBackEnd 的函数体压回接口瘦身阈值内。
 * I2 Phase 3c：点光策略档（rt_ssp/evssm/hybrid）时由本函数发号 EVSSM 采样面（矩图堆槽 +
 * 线性 clamp sampler 槽）；off/rt 传 0（原版 SPV 不声明，逐位不变）。
 */
export void registerDiChain(ComputeRegistry& computeRegistry, DeviceContext& device,
	Resources& resources, RenderTargetCache& rtCache, SceneDataService& sceneData,
	Swapchain& swapchain, SamplerLibrary& samplers, RtgiBake* diBake,
	const std::optional<std::array<uint32_t, 5>>& gbSlots, bool diDecorated,
	bool rtgiDiPairwise, bool rtgiDiRaytraced);

}  // namespace Knodax
