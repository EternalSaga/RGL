module;
#include <vulkan/vulkan.h>  // VK_* 宏/C 类型（kdxvk 不含宏）
#include <glm/glm.hpp>      // glm::vec3 / uvec3（push 几何字段）
#include <fmt/format.h>     // 失败消息拼装
export module rtgi_specular_bake:dispatch;

/**
 * rtgi_specular_bake 的 **GPU dispatch 录制与提交分区**（C2c 分批 + 独立提交）。
 *
 * ## 这条缝按什么切
 * `:impl` 答「shader object 怎么建、资源怎么分配/读回、装槽/汇总/生命周期」；本分区答
 * 「一次烘焙要录哪些 compute、按什么粒度分批提交」——失效形态不同（barrier/提交/分批
 * 调度 vs 分配/描述符/读回）。拆出的直接触发条件 = 分批烘焙落地后 `:impl` 逼近 500 代码行
 * 红线（不压行数、不塞进职责不符的模块）。
 *
 * ## 分批纪律（为什么不是一条巨型 CB）
 * · raw 射线阶段按 `kSpecularBatchProbes` 探针/批，**每批独立 CB + submit+waitIdle**
 *   （避免单次 dispatch 撞 GPU watchdog；批间无跨批归约，结果与单发逐位同）。
 * · box mip0→1..N 与 GGX 预滤波按 atlas **各自独立 CB + submit+waitIdle**。
 * · 每个 atlas 的层从 0 开始（`g_specularAtlas` 是该 atlas 的视图）；`g_probes`/`g_probeFlags`
 *   描述符按 atlas 探针区间偏移，批次内由 `push.probeBase`（atlas 局部探针起点）再偏移。
 */
import rtgi_specular_bake;
import :gpu;
import kdxstd;
import kdxvk;
import VmaRaii;
import vulkan_utils;  // beginComputeHeapPass / submitCmdBufferAndWait
import vk_device;
import vk_resources;
import vkerror;
import rtgi_bake;
import env_sh;      // kSkyTableBaseFaces / kSkyTableCellsPerBase
import compute_push_types_generated;

namespace Knodax {

/** 一次镜面烘焙 dispatch 所需的全部引用（不搬 Impl 进公开面；与 cache_ops 同款指针上下文）。 */
export struct SpecularDispatchContext {
	DeviceContext* device = nullptr;
	Resources* resources = nullptr;
	const RtgiBakeInput* input = nullptr;
	const RtgiSpecularParams* params = nullptr;
	uint32_t probeCount = 0u;
	uint32_t atlasCount = 0u;
	uint32_t probesPerAtlas = 0u;
	const std::vector<VmaImage>* atlasImages = nullptr;
	const std::array<std::optional<vk::raii::ShaderEXT>, 2>* rawShaders = nullptr;
	const std::vector<vk::raii::ShaderEXT>* boxShaders = nullptr;
	const std::vector<vk::raii::ShaderEXT>* prefilterShaders = nullptr;
	bool diffuseFieldReady = false;
};

namespace {

/** 新开一条一次性 CB（begin + heap 绑定 + 跨提交 compute 写可见屏障）。 */
vk::raii::CommandBuffer beginStageCmd(const SpecularDispatchContext& ctx) {
	auto& dev = ctx.device->getDevice();
	auto cmdBufs = dev.allocateCommandBuffers(vk::CommandBufferAllocateInfo{
		*ctx.device->getGraphicsCommandPool(), vk::CommandBufferLevel::ePrimary, 1u});
	vk::raii::CommandBuffer cmd(std::move(cmdBufs[0]));
	cmd.begin(vk::CommandBufferBeginInfo{});
	beginComputeHeapPass(cmd, ctx.resources->getDescriptorHeap(), ctx.resources->getSamplerHeap());
	emitSpecularBarrier(cmd, vk::PipelineStageFlagBits2::eComputeShader,
		vk::AccessFlagBits2::eShaderWrite, vk::PipelineStageFlagBits2::eComputeShader,
		vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite);
	return cmd;
}

/** 提交并等待一条已 end() 的 CB；失败上抛。 */
std::expected<void, Error> submitStage(vk::raii::CommandBuffer& cmd,
	const SpecularDispatchContext& ctx, const char* name) {
	return submitCmdBufferAndWait(ctx.device->getDevice(), cmd,
		ctx.device->getGraphicsQueue(), "rtgi", name);
}

/** raw 阶段一批（atlas 局部探针 [batchBase, batchBase+batchCount)）。 */
std::expected<void, Error> submitRawBatch(const SpecularDispatchContext& ctx, uint32_t atlasIdx,
	uint32_t batchBase, uint32_t batchCount, uint32_t atlasLayers) {
	auto cmd = beginStageCmd(ctx);
	if (batchBase == 0u) {
		// 首批负责全 mip/全层 Undefined→General（同 atlas 后续批不再转布局）。
		emitSpecularAtlasBarrier(cmd, ctx.atlasImages->at(atlasIdx).image,
			vk::ImageLayout::eUndefined, vk::ImageLayout::eGeneral,
			vk::PipelineStageFlagBits2::eTopOfPipe, vk::AccessFlagBits2::eNone,
			vk::PipelineStageFlagBits2::eComputeShader,
			vk::AccessFlagBits2::eShaderStorageWrite | vk::AccessFlagBits2::eShaderRead,
			0u, ctx.params->mipCount, 0u, atlasLayers);
	}
	const std::array<vk::ShaderStageFlagBits, 1> stages = {vk::ShaderStageFlagBits::eCompute};
	const auto rawHandles = std::array<vk::ShaderEXT, 1>{**(*ctx.rawShaders)[atlasIdx]};
	cmd.bindShadersEXT(stages, rawHandles);
	const auto extent = ctx.input->params.aabbMax - ctx.input->params.aabbMin;
	const RtgiSpecularProbePush rawPush{
		.probeCount = batchCount,
		.faceSize = ctx.params->faceSize,
		.raysPerTexel = ctx.params->raysPerTexel,
		.instanceCount = ctx.input->instanceCount,
		.maskRejectIndex = 2u,
		.skyMissIndex = 1u,
		.fallbackIndex = 3u,
		.rayFlags = 0u,
		.tMax = ctx.input->tMax,
		.fieldReady = ctx.diffuseFieldReady ? 1u : 0u,
		.skyBaseCount = kSkyTableBaseFaces,
		.skyCellsPerBase = kSkyTableCellsPerBase,
		.sunDirection = ctx.input->sunDirection,
		.sunColor = ctx.input->sunColor,
		.ambient = ctx.input->ambient,
		.fieldOrigin = glm::vec3(ctx.input->params.aabbMin),
		.fieldExtent = glm::vec3(extent),
		.fieldRes = glm::uvec3(ctx.input->params.resX, ctx.input->params.resY,
			ctx.input->params.resZ),
		.probeBase = batchBase,
	};
	pushSpecularData(cmd, &rawPush, sizeof(rawPush));
	cmd.dispatch((ctx.params->faceSize + 7u) / 8u, (ctx.params->faceSize + 7u) / 8u,
		batchCount * kSceneSpecularCubeFaceCount);
	emitSpecularBarrier(cmd, vk::PipelineStageFlagBits2::eComputeShader,
		vk::AccessFlagBits2::eShaderWrite, vk::PipelineStageFlagBits2::eComputeShader,
		vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite);
	cmd.end();
	return submitStage(cmd, ctx, "specular-probe");
}

/** 一枚 atlas：盒式 mip0→1..N 链 + GGX 预滤波链 + General→ShaderReadOnly 布局转。 */
std::expected<void, Error> submitAtlasMipStages(const SpecularDispatchContext& ctx,
	uint32_t atlasIdx, uint32_t atlasLayers) {
	auto cmd = beginStageCmd(ctx);
	const std::array<vk::ShaderStageFlagBits, 1> stages = {vk::ShaderStageFlagBits::eCompute};
	const uint32_t levelsPerAtlas = ctx.params->mipCount - 1u;
	const uint32_t idxBase = atlasIdx * levelsPerAtlas;
	for (uint32_t level = 1u; level < ctx.params->mipCount; ++level) {
		const auto handles = std::array<vk::ShaderEXT, 1>{
			*(*ctx.boxShaders)[idxBase + level - 1u]};
		cmd.bindShadersEXT(stages, handles);
		const RtgiSpecularBoxPush push{
			.srcSize = specularMipSize(ctx.params->faceSize, level - 1u),
			.dstSize = specularMipSize(ctx.params->faceSize, level),
			.pad0 = 0u,
		};
		pushSpecularData(cmd, &push, sizeof(push));
		const uint32_t ds = push.dstSize;
		cmd.dispatch((ds + 7u) / 8u, (ds + 7u) / 8u, atlasLayers);
		emitSpecularBarrier(cmd, vk::PipelineStageFlagBits2::eComputeShader,
			vk::AccessFlagBits2::eShaderWrite, vk::PipelineStageFlagBits2::eComputeShader,
			vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite);
	}
	for (uint32_t level = 1u; level < ctx.params->mipCount; ++level) {
		const auto handles = std::array<vk::ShaderEXT, 1>{
			*(*ctx.prefilterShaders)[idxBase + level - 1u]};
		cmd.bindShadersEXT(stages, handles);
		const uint32_t levelFs = specularMipSize(ctx.params->faceSize, level);
		const SpecSrcView view = specSrcView(level, ctx.params->mipCount);
		const RtgiSpecularPrefilterPush push{
			.level = level,
			.mipLevels = ctx.params->mipCount,
			.faceSize = levelFs,
			.srcFaceSize = ctx.params->faceSize,
			.srcBaseMip = view.base,
			.sampleCount = ctx.params->prefilterSamples,
		};
		pushSpecularData(cmd, &push, sizeof(push));
		cmd.dispatch((levelFs + 7u) / 8u, (levelFs + 7u) / 8u, atlasLayers);
		emitSpecularBarrier(cmd, vk::PipelineStageFlagBits2::eComputeShader,
			vk::AccessFlagBits2::eShaderWrite, vk::PipelineStageFlagBits2::eComputeShader,
			vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite);
	}
	emitSpecularAtlasBarrier(cmd, ctx.atlasImages->at(atlasIdx).image,
		vk::ImageLayout::eGeneral, vk::ImageLayout::eShaderReadOnlyOptimal,
		vk::PipelineStageFlagBits2::eComputeShader, vk::AccessFlagBits2::eShaderWrite,
		vk::PipelineStageFlagBits2::eFragmentShader | vk::PipelineStageFlagBits2::eComputeShader,
		vk::AccessFlagBits2::eShaderRead, 0u, ctx.params->mipCount, 0u, atlasLayers);
	cmd.end();
	return submitStage(cmd, ctx, "specular-mip");
}

/** counter/flags 的 compute 写 → host 读可见性屏障（独立小 CB）。 */
std::expected<void, Error> submitHostReadBarrier(const SpecularDispatchContext& ctx) {
	auto cmd = beginStageCmd(ctx);
	emitSpecularBarrier(cmd, vk::PipelineStageFlagBits2::eComputeShader,
		vk::AccessFlagBits2::eShaderWrite, vk::PipelineStageFlagBits2::eHost,
		vk::AccessFlagBits2::eHostRead);
	cmd.end();
	return submitStage(cmd, ctx, "specular-hostbarrier");
}

}  // namespace

/** 逐 atlas 提交：raw 按批（每批 submit+waitIdle）→ mip/预滤波各 1 条 CB；末尾 host 读屏障。 */
export std::expected<void, Error> dispatchSpecularBake(const SpecularDispatchContext& ctx) {
	for (uint32_t k = 0u; k < ctx.atlasCount; ++k) {
		const uint32_t count = k == 0u ? std::min(ctx.probesPerAtlas, ctx.probeCount)
			: ctx.probeCount - ctx.probesPerAtlas;
		const uint32_t atlasLayers = count * kSceneSpecularCubeFaceCount;
		for (uint32_t base = 0u; base < count; base += kSpecularBatchProbes) {
			const uint32_t batchCount = std::min(kSpecularBatchProbes, count - base);
			if (auto ran = submitRawBatch(ctx, k, base, batchCount, atlasLayers); !ran)
				return ran;
		}
		if (auto mips = submitAtlasMipStages(ctx, k, atlasLayers); !mips)
			return mips;
	}
	return submitHostReadBarrier(ctx);
}

}  // namespace Knodax
