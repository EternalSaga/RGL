module;
#include <vulkan/vulkan.h>  // VK_* 宏/C 函数（::vkCmdCopyBuffer；先例 rtgi_bake_impl）
#include <glm/glm.hpp>     // glm::vec3 / uvec3（push 的场几何字段）
#include <fmt/format.h>    // 自发光场尺寸不符的错误消息拼装
export module rtgi_bake:field;

/**
 * rtgi_bake 的**多弹射 Neumann 修正分区**（W-C2b）。
 *
 * ## 这条缝按什么切
 *
 * 按**生命周期阶段**切，不是按行数找空位：`:impl` 回答「基准两档怎么烘、读回后怎么出声」，
 * 本分区回答「在基准产物之上再叠几轮间接光修正、每轮怎么 ping-pong、怎么落盘」。两者的失效
 * 形态也不同轴：基准坏 = 射线/颜色表/格点阵（闭式对拍与截图锚会响）；修正坏 = 级数不收敛/
 * 场查表错位/读到自己（只有每轮 maxAbs 与落盘读数会响）。
 *
 * 为什么不是 `RtgiBake::Impl` 的成员：`Impl` 的定义住实现分区 `:impl`（`module rtgi_bake:impl;`
 * 不是 interface partition），别的分区按名字 import 不到它。把上下文收成一个只带指针的
 * `FieldRoundTargets`（不持所有权）比把 Impl 搬上主接口（Vulkan 类型进公开面）代价小得多。
 *
 * ## 算法（推导全文 → rtgi_probe_grid.comp.slang 的修正段注释）
 *
 * 基准 `F0 = S + T·(E_sky·envIntensity)`；Jacobi 迭代 `Fk = S + T·F(k−1)` 的增量是
 * `C1 = T·(F0 − E_sky·envIntensity)`、`Ck = T·C(k−1)`（k ≥ 2），`Fk = F(k−1) + Ck`。
 * 每轮：cells（上一轮产物）→ 拷进 fieldPrev（shader 的唯一场读源）→ dispatch 写本轮 Ck 进
 * cells → 拷 staging 读回；宿主累加并落盘。🔴 不写成 `C1 = T·F0`：天空会被再弹一次，封闭室内
 * 收敛到非零漏光（推导见 shader 注释）。
 * 方案 A：`bakeOnce` 高档 F0 读回之后、修正轮之前，`mergeEmissiveIntoBaseline` 把自发光 SH9
 * cells 并入 F0（`F0^new = F0 + S_emit`）并在轮数 > 0 时回传 GPU `cells` ⟹ `C1 = T·F0^new`
 * 包含自发光的一次弹射，`F_k` 再往上含 2..k 弹射。
 *
 * ## 确定性
 *
 * 一线程一探针、线程内射线序串行；轮间靠 submit+waitIdle 串行（同基准两档）。同一输入两次启动
 * 逐位同 ⟹ `writeIfChanged` 的「内容没变不重写」与判据的可复现性都成立。
 *
 * ## 本刀不做（交接）
 *
 *  · 镜面 radiance probes（C2c）：场只有漫反射 SH9 层（`units=0`，见 scene_radiance_field.slang）；
 *  · 持久磁盘缓存（C4）：轮数已是缓存键的一员（RuntimeConfig 注释），但键/落盘/命中不在本刀；
 *  · 消费者接线（C3）：**C3a 已接线**——`bakeFieldRounds` 返回最终累加场 F_k，`RtgiBake::run`
 *    在轮数 > 0 时经 `packGridFieldPlanes` 打包、`uploadGridPlanes` 写回 `planesBuffer` 并装入
 *    9 枚 3D 纹理（轮数 0 仍 = 基准 F0，GPU 命令与产物逐位不变）；C3b（restir_init /
 *    rtgi_hit_lighting 次级环境改读体场）与 C3d（IBL/SSR/水面镜面，待 C2c）尚未接线。
 */

import rtgi_bake;  // RtgiBakeInput / RtgiGridParams / gridProbeCount / kGridRayMultiplier（主接口）
import :gpu;       // emitGridBarrier（同一份 sync2 录制，不另写）
import :dump;      // dumpFieldRounds / logFieldRounds（落盘与出声的唯一实现）
import kdxstd;
import kdxvk;
import vkerror;
import vulkan_utils;  // submitCmdBufferAndWait（启动期一次性提交的现成路）
import vk_device;
import vk_resources;
import shader;                        // shader object（由 :impl 建好，这里只绑）
import compute_push_types_generated;  // RtgiProbeGridPush（反射生成物，布局有出处）
import rtgi_probe_grid_types_generated;  // RtgiProbeGridCell（场元素契约）
import env_sh;                        // kSkyTableBaseFaces / kSkyTableCellsPerBase（push 形状）
import kdxlogger;                      // 落盘失败 WARN

namespace Knodax {

/**
 * 修正轮要碰的 GPU 对象（全部是指针 = 不持有所有权、不参与生命周期）。
 *
 * 由 `RtgiBake::Impl` 在 `run()` 里现场填：shader 已建（binding 名 → 槽的映射在 `:impl`），
 * 本分区只负责「怎么把一个 dispatch 录出来」。成员默认 nullptr = 未装配；调用点保证全非空。
 */
export struct FieldRoundTargets {
	DeviceContext* device = nullptr;
	Resources* resources = nullptr;
	vk::raii::ShaderEXT* shader = nullptr;
	VmaBuffer* cells = nullptr;      ///< 上一轮产物 / 本轮修正量的落点（读写都是它）
	VmaBuffer* fieldPrev = nullptr;  ///< 场读源（每轮从 cells 拷入）
	VmaBuffer* staging = nullptr;    ///< 读回落点（复用高档那块，已读走）
};

/**
 * 方案 A：在基准高档 F0 读回之后、Neumann 修正轮之前，把自发光 SH9 cells 并入基准总传输
 * （`F0 += S_emit`，SH9 线性）并把更新后的 F0 回传 GPU。
 *
 * 🔴 为什么必须回传 GPU：`traceFieldRound` 第 1 轮从 GPU `cells` 拷进 `fieldPrev`（场读源）
 * 再 dispatch；不回传的话 `C1 = T(F0_old)` 的场读源仍是未含自发光的旧 F0——第 1 弹射的
 * 自发光贡献静默丢失，而数值看起来收敛。`fieldIterations == 0` 时（没有修正轮）不动 GPU
 * `cells`，由调用方把并入后的 F0 打包/上传到 `planesBuffer` 再装纹理。
 *
 * 门关（`emissiveEnabled=false`）或样本空 = 首行返回 false（零回调/零上传，逐位同旧路径）。
 * @param targets 装配体（用 device / cells）
 * @param input 烘焙输入（自发光开关/样本/回调/轮数）
 * @param[in,out] baselineField 基准高档总传输 F0（成功并入后就地更新）
 * @param cellBytes F0 cells 字节数（= probeCount × sizeof(RtgiProbeGridCell)）
 * @return 有值 = 是否并入（true = 已并入）；Error = 回调缺失/自发光烘焙失败/尺寸不符/上传失败
 */
export std::expected<bool, Error> mergeEmissiveIntoBaseline(const FieldRoundTargets& targets,
	const RtgiBakeInput& input, std::vector<float>& baselineField, vk::DeviceSize cellBytes) {
	if (!input.emissiveEnabled || input.emissiveSamples.empty())
		return false;
	if (!input.emissiveCellBake)
		return std::unexpected(Error{ErrorCode::VulkanError,
			"rtgi: 自发光门开且有样本，但未注入 emissiveCellBake 回调（装配层漏接）"});
	auto emissiveCells = input.emissiveCellBake(input.params, input.emissiveSamples);
	if (!emissiveCells)
		return std::unexpected(std::move(emissiveCells).error());
	if (!addEmissiveCells(baselineField, *emissiveCells))
		return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
			"rtgi: 自发光场尺寸不符（基准 {} floats vs 自发光 {} floats；期望 = probeCount×{}）",
			baselineField.size(), emissiveCells->size(), kGridCellFloats)});
	if (input.fieldIterations > 0u) {
		if (auto uploaded = uploadGridPlanes(*targets.device, *targets.cells, baselineField,
				cellBytes, /*finishWithComputeRead=*/true); !uploaded)
			return std::unexpected(std::move(uploaded).error());
	}
	return true;
}

/**
 * 一轮 Neumann 修正（一条 CB：compute→transfer → cells 拷入 fieldPrev → transfer→compute →
 * bind/push/dispatch → compute→transfer → cells 拷 staging → transfer→host；提交 + waitIdle）。
 * @param targets 装配体（见上）
 * @param input 烘焙输入（网格几何/射线/天空表形状/太阳等都与基准同一份）
 * @param iteration 轮号（1 起；进 push，shader 用它选修正段：命中面只读上一轮场辐照度，
 *        不再加直接光/ambient/天空——F0 命中面已把 `envIrradiance` 置 0，修正轮直接读场）
 * @param raysPerProbe 本轮射线数（= 高档 4R：与 F0 同一批方向）
 * @param cellBytes 一条 cell 的字节数（探针数 × 108B）
 * @return 本轮修正量 C_k（floats，长度 = probeCount × kGridCellFloats）
 */
std::expected<std::vector<float>, Error> traceFieldRound(const FieldRoundTargets& targets,
	const RtgiBakeInput& input, uint32_t iteration, uint32_t raysPerProbe,
	vk::DeviceSize cellBytes) {
	auto& device = *targets.device;
	auto& resources = *targets.resources;
	auto& dev = device.getDevice();
	const uint32_t probeCount = gridProbeCount(input.params);
	auto allocated = dev.allocateCommandBuffers(vk::CommandBufferAllocateInfo{
		*device.getGraphicsCommandPool(), vk::CommandBufferLevel::ePrimary, 1});
	vk::raii::CommandBuffer cmd(std::move(allocated[0]));
	cmd.begin(vk::CommandBufferBeginInfo{vk::CommandBufferUsageFlagBits::eOneTimeSubmit});
	// 上一轮 dispatch 的 cells 写 → 本 CB 的拷贝读（跨提交：waitIdle 已给可见性，barrier
	// 显式表达依赖而不是靠它）。
	emitGridBarrier(cmd, vk::PipelineStageFlagBits2::eComputeShader,
		vk::AccessFlagBits2::eShaderWrite, vk::PipelineStageFlagBits2::eTransfer,
		vk::AccessFlagBits2::eTransferRead);
	VkBufferCopy prevCopy{0, 0, static_cast<VkDeviceSize>(cellBytes)};
	::vkCmdCopyBuffer(*cmd, **targets.cells, **targets.fieldPrev, 1, &prevCopy);
	// 拷贝写 → dispatch 读（堆读侧排序：dst 必须含 eResourceHeapReadEXT，同基准 bakeOnce）。
	emitGridBarrier(cmd, vk::PipelineStageFlagBits2::eTransfer,
		vk::AccessFlagBits2::eTransferWrite, vk::PipelineStageFlagBits2::eComputeShader,
		vk::AccessFlagBits2::eResourceHeapReadEXT | vk::AccessFlagBits2::eShaderRead);
	const auto& heap = resources.getDescriptorHeap();
	cmd.bindResourceHeapEXT(vk::BindHeapInfoEXT(
		vk::DeviceAddressRangeEXT{heap.getGpuAddress(), heap.getHeapSize()}, 0,
		heap.getReservedSlots() * heap.getDescriptorSize()));
	std::array<vk::ShaderStageFlagBits, 1> stages = {vk::ShaderStageFlagBits::eCompute};
	std::array<vk::ShaderEXT, 1> handles = {**targets.shader};
	cmd.bindShadersEXT(stages, handles);
	const glm::dvec3 extent = input.params.aabbMax - input.params.aabbMin;
	// 指定初始化（债-118）。修正段不消费的字段（天空表形状/哨兵/太阳）照实传：同一枚 SPV 的
	// 基准分支仍要求它们合法，且这里传的就是基准那次的同一份输入。
	const RtgiProbeGridPush push{
		.probeCount = probeCount,
		.raysPerProbe = raysPerProbe,
		.rayStride = input.params.raysPerProbe * kGridRayMultiplier,
		.instanceCount = input.instanceCount,
		.counterIndex = 0u,
		.tMax = input.tMax,
		.rayFlags = kGridRayFlagsNone,  // VkRayFlagsKHR 的 NONE 位（:gpu 的唯一声明点）
		.skyBaseCount = kSkyTableBaseFaces,
		.skyCellsPerBase = kSkyTableCellsPerBase,
		.skyMissIndex = 2u,
		.maskRejectIndex = 3u,
		.sunDirection = input.sunDirection,
		.sunColor = input.sunColor,
		.ambient = input.ambient,
		.fieldIteration = iteration,
		.fieldOrigin = glm::vec3(input.params.aabbMin),
		.fieldExtent = glm::vec3(extent),
		.fieldRes = glm::uvec3(input.params.resX, input.params.resY, input.params.resZ),
		.probeBase = 0u,
	};
	cmd.pushDataEXT(vk::PushDataInfoEXT(0, vk::HostAddressRangeConstEXT(&push, sizeof(push))));
	cmd.dispatch((probeCount + 63u) / 64u, 1, 1);
	emitGridBarrier(cmd, vk::PipelineStageFlagBits2::eComputeShader,
		vk::AccessFlagBits2::eShaderWrite, vk::PipelineStageFlagBits2::eTransfer,
		vk::AccessFlagBits2::eTransferRead);
	VkBufferCopy copy{0, 0, static_cast<VkDeviceSize>(cellBytes)};
	::vkCmdCopyBuffer(*cmd, **targets.cells, **targets.staging, 1, &copy);
	emitGridBarrier(cmd, vk::PipelineStageFlagBits2::eTransfer,
		vk::AccessFlagBits2::eTransferWrite, vk::PipelineStageFlagBits2::eHost,
		vk::AccessFlagBits2::eHostRead);
	cmd.end();
	if (auto submitted = submitCmdBufferAndWait(dev, cmd, device.getGraphicsQueue(),
		"rtgi", "rtgi-grid-field"); !submitted)
		return std::unexpected(std::move(submitted).error());
	std::vector<float> out(cellBytes / sizeof(float));
	(void)targets.staging->invalidate();  // 债-225：GPU_TO_CPU 非 coherent，读前失效
	std::memcpy(out.data(), targets.staging->getMappedData(), static_cast<size_t>(cellBytes));
	return out;
}

/**
 * 全部修正轮（宿主循环）：逐轮 dispatch、累加 `Fk = F(k−1) + Ck`、落盘、出声，并返回最终场。
 *
 * `baselineField` = 基准高档总传输 F0（`bakeOnce` 的读回值，**不重读 GPU**）；它同时是
 * 第 1 轮的场读源（`cells` 此刻就装着它）。
 *
 * 轮数 0 首行早退：零 dispatch、零落盘、零日志、返回**空场**（调用方据此跳过打包/上传，
 * 保持基准产物与命令序列逐位不变）。
 * @return 成功 = 最终累加场 F_k（0 轮 = 空 vector；已落盘并打完汇总）；
 *         Error = 某轮提交失败
 */
export std::expected<std::vector<float>, Error> bakeFieldRounds(const FieldRoundTargets& targets,
	const RtgiBakeInput& input, const std::vector<float>& baselineField,
	vk::DeviceSize cellBytes) {
	if (input.fieldIterations == 0u)
		return std::vector<float>{};  // 出厂默认：零 dispatch、零落盘、零日志（基准产物逐位不变）
	std::vector<float> field = baselineField;
	std::vector<std::vector<float>> rounds;
	std::vector<float> roundMaxAbs;
	const uint32_t raysHigh = input.params.raysPerProbe * kGridRayMultiplier;
	for (uint32_t k = 1u; k <= input.fieldIterations; ++k) {
		auto corr = traceFieldRound(targets, input, k, raysHigh, cellBytes);
		if (!corr)
			return std::unexpected(std::move(corr).error());
		roundMaxAbs.push_back(accumulateFieldRound(field, *corr));
		rounds.push_back(field);
	}
	const bool dumped = dumpFieldRounds(rounds);
	if (!dumped && KDXLogger::getInstance())
		KDXLogger::getInstance()->warn(
			"rtgi: grid 修正场落盘失败——迭代读数没东西可读，检查 CWD 可写");
	logFieldRounds(input.fieldIterations, roundMaxAbs, dumped);
	return field;
}

}  // namespace Knodax
