module offgraph_sync:semantics;

import kdxstd;
import kdxvk;
import offgraph_sync;

namespace Knodax {

/** 访问语义 → Vulkan 事实的唯一映射表实现（layout/stage/access 只在此处写数值）。 @param semantic 语义原子 @return Vulkan 事实 */
VkAccessSemantics vkAccessSemantics(VkAccessSemantic semantic) {
	using Stage = vk::PipelineStageFlagBits2;
	using Acc = vk::AccessFlagBits2;
	const auto image = [](vk::ImageLayout layout, vk::PipelineStageFlags2 stage,
		vk::AccessFlags2 access) {
		return VkAccessSemantics{
			.layout = layout, .stage = stage, .access = access};
	};
	const auto nonImage = [](vk::PipelineStageFlags2 stage, vk::AccessFlags2 access) {
		return VkAccessSemantics{
			.layout = std::nullopt, .stage = stage, .access = access};
	};
	switch (semantic) {
		case VkAccessSemantic::colorWrite:
			return image(vk::ImageLayout::eColorAttachmentOptimal, Stage::eColorAttachmentOutput,
				Acc::eColorAttachmentRead | Acc::eColorAttachmentWrite);
		case VkAccessSemantic::depthWrite:
			return image(vk::ImageLayout::eDepthStencilAttachmentOptimal,
				Stage::eEarlyFragmentTests | Stage::eLateFragmentTests,
				Acc::eDepthStencilAttachmentRead | Acc::eDepthStencilAttachmentWrite);
		case VkAccessSemantic::sampleRead:
			return image(vk::ImageLayout::eShaderReadOnlyOptimal,
				Stage::eAllGraphics | Stage::eComputeShader, Acc::eShaderRead);
		case VkAccessSemantic::transferRead:
			return image(vk::ImageLayout::eTransferSrcOptimal, Stage::eTransfer,
				Acc::eTransferRead);
		case VkAccessSemantic::transferWrite:
			return image(vk::ImageLayout::eTransferDstOptimal, Stage::eTransfer,
				Acc::eTransferWrite);
		case VkAccessSemantic::storageRead:
			// buffer 无布局；stage 给 AllGraphics 是因为图不知道具体 shader 阶段，且 buffer
			// barrier 仍由归属模块经 offgraph_sync 发（plan-only 红线）。
			return nonImage(Stage::eAllGraphics, Acc::eShaderRead);
		case VkAccessSemantic::storageWrite:
			return nonImage(Stage::eAllGraphics, Acc::eShaderWrite);
		case VkAccessSemantic::storageImageRead:
			return image(vk::ImageLayout::eGeneral,
				Stage::eAllGraphics | Stage::eComputeShader, Acc::eShaderRead);
		case VkAccessSemantic::storageImageWrite:
			return image(vk::ImageLayout::eGeneral,
				Stage::eAllGraphics | Stage::eComputeShader, Acc::eShaderWrite);
		case VkAccessSemantic::storageImageReadWrite:
			return image(vk::ImageLayout::eGeneral,
				Stage::eAllGraphics | Stage::eComputeShader,
				Acc::eShaderRead | Acc::eShaderWrite);
		case VkAccessSemantic::asRead:
			return nonImage(Stage::eComputeShader, Acc::eAccelerationStructureReadKHR);
		case VkAccessSemantic::asBuildWrite:
			return nonImage(Stage::eAccelerationStructureBuildKHR,
				Acc::eAccelerationStructureWriteKHR);
		case VkAccessSemantic::asCopyWrite:
			return nonImage(Stage::eAllCommands, Acc::eAccelerationStructureWriteKHR);
		case VkAccessSemantic::computeWrite:
			return nonImage(Stage::eComputeShader, Acc::eShaderWrite);
		case VkAccessSemantic::computeRead:
			return nonImage(Stage::eComputeShader, Acc::eShaderRead);
		case VkAccessSemantic::computeReadWrite:
			return nonImage(Stage::eComputeShader, Acc::eShaderRead | Acc::eShaderWrite);
		case VkAccessSemantic::graphicsReadWrite:
			return nonImage(Stage::eAllGraphics, Acc::eShaderRead | Acc::eShaderWrite);
		case VkAccessSemantic::hostRead:
			return nonImage(Stage::eHost, Acc::eHostRead);
		case VkAccessSemantic::hostWrite:
			return nonImage(Stage::eHost, Acc::eHostWrite);
		case VkAccessSemantic::allCommandsWrite:
			return nonImage(Stage::eAllCommands, Acc::eMemoryWrite);
		case VkAccessSemantic::priorAccessWideCs:
			return nonImage(Stage::eAllGraphics | Stage::eComputeShader | Stage::eTransfer,
				Acc::eShaderWrite | Acc::eShaderRead | Acc::eTransferRead);
		case VkAccessSemantic::priorAccessWideGfx:
			return nonImage(Stage::eAllGraphics | Stage::eTransfer,
				Acc::eShaderWrite | Acc::eShaderRead | Acc::eTransferRead);
		case VkAccessSemantic::heapReadWide:
			return nonImage(Stage::eAllGraphics,
				Acc::eResourceHeapReadEXT | Acc::eSamplerHeapReadEXT | Acc::eTransferRead
					| Acc::eShaderRead);
		case VkAccessSemantic::priorAccessSceneData:
			return nonImage(Stage::eAllGraphics | Stage::eComputeShader | Stage::eTransfer,
				Acc::eShaderRead | Acc::eTransferWrite);
		case VkAccessSemantic::hostAndCopyWrite:
			return nonImage(Stage::eHost | Stage::eTransfer,
				Acc::eHostWrite | Acc::eTransferWrite);
		case VkAccessSemantic::computeReadWithHeap:
			return nonImage(Stage::eComputeShader,
				Acc::eShaderRead | Acc::eResourceHeapReadEXT);
		case VkAccessSemantic::priorAccessGfxCsReadWrite:
			return nonImage(Stage::eAllGraphics | Stage::eComputeShader,
				Acc::eShaderRead | Acc::eShaderWrite);
		case VkAccessSemantic::asBuildReadWrite:
			return nonImage(Stage::eAccelerationStructureBuildKHR,
				Acc::eAccelerationStructureReadKHR | Acc::eAccelerationStructureWriteKHR);
		case VkAccessSemantic::asBuildInputRead:
			return nonImage(Stage::eAccelerationStructureBuildKHR, Acc::eShaderRead);
		case VkAccessSemantic::asCopyRead:
			return nonImage(Stage::eAllCommands, Acc::eAccelerationStructureReadKHR);
	}
	return nonImage(Stage::eTopOfPipe, Acc::eNone);
}

}  // namespace Knodax
