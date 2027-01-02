module;
/**
 * training_buffer_registration —— dev-only 训练图（`upscale.train`）的**图侧 buffer 附件
 * 字节数登记**（Stage 5 债-242：自 旧 `:training` 分区（已删，见 git 历史） 迁入训练自持，编入
 * `kdxsub_training` SHARED；文件住 app/subsystems/training）。
 *
 * ## 缝 = 职责边界（训练资源规格 vs 中性图注册表）
 *
 * 图侧只提供中性 `registerBufferAttachment`（名字 → 字节数来源）；「训练要哪些 buffer、
 * 多大」是训练语义，由训练扩展在启动期（`registerResources`）调用本模块登记。与
 * `training_graph_attachments` 的图像规格工厂不同轴：那里只吐纯值配置（零 IO/零生成物），
 * 这里读 `upscale_trainable_params` / `training_contract_types_generated` 的 `sizeof` 单源
 * 并写入进程级注册表。
 *
 * 为什么单独模块：把训练生成物/clamp 依赖圈在登记面，`training_graph_attachments` 与
 * frame 侧 `training_pass:*` 不吸收它们（闭包预算）。
 */

export module training_buffer_registration;

import kdxstd;
import kdxvk;  // vk::Extent2D
import render_graph;  // registerBufferAttachment（图侧按名注册表）
import upscale_trainable_params;  // upscaleTrainableParamGradsBytes()（dparams 36B 单源）
import training_contract_types_generated;  // TrainingAccumCell 的 sizeof 单源
import training_graph_attachments;  // kTraining*BufferName 名字单源

namespace Knodax {

/**
 * 登记训练 graph 的 buffer 附件字节数（`training_gt_buffer` / `training_prev_gt_buffer` =
 * 输出分辨率 `rgba32_sfloat` 原始字节 = W*H*16；`training_velocity_buffer` = render 网格
 * `rgba32_sfloat` 原始字节；`training_prev_out_dgrad_accum` = 输出分辨率 ×
 * `sizeof(TrainingAccumCell)` 24B；`training_loss_scalar` = 16B float4 标量；
 * `training_dparams` = 生成契约 `sizeof(UpscaleTrainableParamGrads)` 36B）。
 * 首编译之前调用；句柄由 training 运行时构造期 registerBufferHandle。
 * @param outputExtent 上屏/输出分辨率（GT 必须与之同尺寸，构造期 fail-fast 校验）
 * @param renderExtent 渲染网格（velocity 上传缓冲字节数来源）
 */
export void registerTrainingGraphAttachments(vk::Extent2D outputExtent, vk::Extent2D renderExtent);

/** 登记训练 buffer 附件字节数（逻辑/字节公式自 旧 `:training` 分区（已删，见 git 历史） 原样迁入）。 */
void registerTrainingGraphAttachments(vk::Extent2D outputExtent, vk::Extent2D renderExtent) {
	const uint64_t gtBytes = static_cast<uint64_t>(outputExtent.width) * outputExtent.height * 16u;
	registerBufferAttachment(kTrainingGtBufferName,
		[gtBytes] { return static_cast<vk::DeviceSize>(gtBytes); });
	registerBufferAttachment(
		kTrainingLossScalarBufferName, [] { return static_cast<vk::DeviceSize>(16u); });
	constexpr uint64_t gradsBytes = upscaleTrainableParamGradsBytes();
	registerBufferAttachment(kTrainingDparamsBufferName,
		[] { return static_cast<vk::DeviceSize>(gradsBytes); });
	// 阶段 4 切片 2：prev GT（输出分辨率 rgba32）与 velocity（render 网格 rgba32）上传缓冲。
	registerBufferAttachment(kTrainingPrevGtBufferName,
		[gtBytes] { return static_cast<vk::DeviceSize>(gtBytes); });
	const uint64_t velBytes
		= static_cast<uint64_t>(renderExtent.width) * renderExtent.height * 16u;
	registerBufferAttachment(kTrainingVelocityBufferName,
		[velBytes] { return static_cast<vk::DeviceSize>(velBytes); });
	// 阶段 4 切片 3a：切片 3a 的确定性定点累加缓冲（输出分辨率 × sizeof(TrainingAccumCell)
	// = 24B/像素；GPU-only，布局单源 = 反射生成契约）。
	const uint64_t accumBytes = static_cast<uint64_t>(outputExtent.width) * outputExtent.height
		* static_cast<uint64_t>(sizeof(TrainingAccumCell));
	registerBufferAttachment(kTrainingPrevOutDgradAccumName,
		[accumBytes] { return static_cast<vk::DeviceSize>(accumBytes); });
}

}  // namespace Knodax
