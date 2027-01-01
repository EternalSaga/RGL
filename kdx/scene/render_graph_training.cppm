module;
/**
 * render_graph:training —— 阶段 3B-2a/3B-2b 训练图（`upscale.train`）的图属附件规格工厂与
 * buffer 注册分区（实现分区，声明在主接口 `render_graph.cppm`）。
 *
 * 缝 = 输入输出类型：本分区只吃输出分辨率/契约常量、吐 `RgAttachmentDesc` 或登记 buffer
 * 字节数（零查询、不碰编译产物）；与 `:facts` 的图事实查询、`:upscale_own` 的 23 枚自家
 * 上采样附件工厂不同轴。plan（Lua）与节点体 ensure 共用同一份规格。
 */
module render_graph:training;
import kdxvk;

import render_graph;  // 分区实现单元必须显式 import 主接口
import kdxstd;
import upscale_trainable_params;  // 3B-2b-1：UpscaleTrainableParamGrads 的 sizeof 单源
import training_contract_types_generated;  // 切片 3a：TrainingAccumCell 的 sizeof 单源

namespace Knodax {

namespace {

/** 一枚训练期 storage image 附件声明（format/extentBase 显式；extent {0,0} = 跟随基准）。 */
RgAttachmentDesc trainingImage(std::string_view name, std::string_view format,
	RgAttachmentExtentBase base) {
	RgAttachmentDesc desc;
	desc.name = std::string{name};
	desc.kind = RgAttachmentKind::offscreen;
	desc.format = std::string{format};
	desc.extent = {0u, 0u};
	desc.extentScale = 0.0f;
	desc.extentBase = base;
	desc.storageImage = true;
	return desc;
}

}  // namespace

/** 训练图附件声明（契约见 render_graph 主接口声明处）。temporal=true 追加末尾 5 枚时域/转置槽。 */
std::vector<RgAttachmentDesc> trainingImageAttachmentDescs(bool temporal) {
	std::vector<RgAttachmentDesc> out;
	out.reserve(temporal ? 19u : 14u);
	out.push_back(trainingImage(kTrainingGtName, kTrainingGtFormat,
		RgAttachmentExtentBase::swapchain));
	out.push_back(trainingImage(kTrainingDlossName, kTrainingGtFormat,
		RgAttachmentExtentBase::swapchain));
	out.push_back(trainingImage(kTrainingLossPartialName, kTrainingGtFormat,
		RgAttachmentExtentBase::swapchain));
	RgAttachmentDesc readout = trainingImage(kTrainingLossReadoutName, kTrainingGtFormat,
		RgAttachmentExtentBase::render);
	readout.extent = {1u, 1u};
	out.push_back(std::move(readout));
	out.push_back(trainingImage(kTrainingRcasDinputName, kTrainingGtFormat,
		RgAttachmentExtentBase::swapchain));
	out.push_back(trainingImage(kTrainingDparamsPartialName, kTrainingGtFormat,
		RgAttachmentExtentBase::swapchain));
	RgAttachmentDesc dparamsReadout = trainingImage(kTrainingDparamsReadoutName,
		kTrainingGtFormat, RgAttachmentExtentBase::render);
	dparamsReadout.extent = {3u, 1u};
	out.push_back(std::move(dparamsReadout));
	// 阶段 3B-2b-2b：pass7 adjoint 块部分和（输出分辨率图像；每 16×16 块只写 (bx,by) 槽）。
	out.push_back(trainingImage(kTrainingAccumPartialName, kTrainingGtFormat,
		RgAttachmentExtentBase::swapchain));
	// 阶段 3B-2b-2c：pass7 低分辨率输入邻接（HR 局部梯度输出分辨率 + LR 转置 render 网格）
	// 与 pass5 4 旋钮参数梯度块部分和（render 网格）。
	out.push_back(trainingImage(kTrainingAccumDmaskLocalName, kTrainingGtFormat,
		RgAttachmentExtentBase::swapchain));
	out.push_back(trainingImage(kTrainingAccumDlumaLocalName, "r32_sfloat",
		RgAttachmentExtentBase::swapchain));
	out.push_back(trainingImage(kTrainingAccumDmaskName, kTrainingGtFormat,
		RgAttachmentExtentBase::render));
	out.push_back(trainingImage(kTrainingAccumDlumaName, "r32_sfloat",
		RgAttachmentExtentBase::render));
	out.push_back(trainingImage(kTrainingReactivityPartialName, kTrainingGtFormat,
		RgAttachmentExtentBase::render));
	// 阶段 3B-2b-2d：pass6 adjoint 的 mask 邻接贡献（render 网格 rgba32_sfloat；
	// 追加在末尾 index 13，不移动既有 0..12 位置）。
	out.push_back(trainingImage(kTrainingInstabilityDmaskName, kTrainingGtFormat,
		RgAttachmentExtentBase::render));
	if (!temporal)
		return out;
	// 阶段 4 切片 2（loss="l2_temporal"）：追加在末尾 index 14..17，不移动既有 0..13。
	// prev_out = 上一帧 upscale_out 的 history 镜像：与 upscale_out 同格式（blit 格式兼容）、
	// 无 storage（帧末 blit 写、loss 采样读）、history=true。
	RgAttachmentDesc prevOut = trainingImage(kTrainingPrevOutName, "rgba16_sfloat",
		RgAttachmentExtentBase::swapchain);
	prevOut.storageImage = false;
	prevOut.history = true;
	out.push_back(std::move(prevOut));
	out.push_back(trainingImage(kTrainingPrevGtName, kTrainingGtFormat,
		RgAttachmentExtentBase::swapchain));
	out.push_back(trainingImage(kTrainingVelocityName, kTrainingGtFormat,
		RgAttachmentExtentBase::render));
	out.push_back(trainingImage(kTrainingTemporalDiffName, kTrainingGtFormat,
		RgAttachmentExtentBase::swapchain));
	// 阶段 4 切片 3a：时间维 warp 转置 adjoint 的 dL_temporal/d prev_out（输出分辨率
	// rgba32_sfloat；K>1 TBPTT 历史 seed，K=1 无消费者）。追加在工厂末尾 index 18。
	out.push_back(trainingImage(kTrainingPrevOutDgradName, kTrainingGtFormat,
		RgAttachmentExtentBase::swapchain));
	return out;
}

/** 登记训练 buffer 附件字节数（契约见 render_graph 主接口声明处）。 */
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
