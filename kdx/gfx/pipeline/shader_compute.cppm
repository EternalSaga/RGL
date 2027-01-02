module;
#include <vulkan/vulkan.h>  // VkDescriptorSetAndBindingMappingEXT / VkShaderCreateInfoEXT C types
module shader:compute;
import kdxfmt;

import shader;  // 公开类型与声明（HeapSlot / HeapSamplerSlot / loadShaderSpv / resolve*）
import vkerror;  // Error / ErrorCode（loadShaderSpv 的失败描述）
import kdxstd;
import kdxvk;
import compute_access_log;  // ComputeAccessLog（logComputeAccess 声明的参数类型）+ Stage 6：RgComputeShaderBindings（extraTables 参数类型）
import file_io;            // SPV 整读（loadShaderSpv 定义住本分区，接口不背 file_io）

namespace Knodax {

/** loadShaderSpv 定义（契约见 shader.cppm 声明）。 */
std::expected<std::vector<uint32_t>, Error> loadShaderSpv(const std::string& filename) {
	// 长度问文件系统 → 一次分配 → Reader::readExact 整块读（不做第二份字节缓冲的搬家）。
	std::error_code sizeEc;
	const auto fileSize = std::filesystem::file_size(std::filesystem::path{filename}, sizeEc);
	if (sizeEc)
		return std::unexpected(Error{ErrorCode::ShaderLoadFailed,
			fmt::format("failed to open file: {}", filename)});
	std::vector<uint32_t> buffer(static_cast<size_t>(fileSize) / sizeof(uint32_t));
	file_io::Reader file{std::filesystem::path{filename}};
	if (!file.good() || !file.readExact(std::as_writable_bytes(std::span{buffer})))
		return std::unexpected(Error{ErrorCode::ShaderLoadFailed,
			fmt::format("failed to open file: {}", filename)});
	return buffer;
}

namespace {

/** 读 SPV；失败以 loadShaderSpv 的错误描述抛（三个 compute 入口同一出口）。 */
[[nodiscard]] std::vector<uint32_t> loadComputeSpvOrThrow(const std::string& spvPath) {
	auto spvResult = loadShaderSpv(spvPath);
	if (!spvResult)
		throw std::runtime_error(spvResult.error().describe());
	return std::move(*spvResult);
}

/**
 * 烘 (binding 号, heap 槽) → mapping 并建 shader object（compute 公开入口的共同后半）。
 *
 * 资源堆与 sampler 堆分别按自己的 descriptorSize 换算字节偏移：独立 OpTypeSampler 的
 * sampler heap 偏移写 heapOffset（spec descriptorheaps.adoc :1664-1665，与 RenderPipeline
 * 的 add(2, ...) 同一条规则），heapArrayStride = 0。
 *
 * 🔴 **不导出**：公开面只有 `makeMappedCompute`（名字键，产品代码唯一入口）与
 * `makeMappedComputeByBinding`（按号，只给接口表面不到的探针 shader）。把这段留在匿名
 * 作用域，是为了让"绕过接口表直接给号"在模块外**没有第三条路**可走。
 */
[[nodiscard]] vk::raii::ShaderEXT createMappedCompute(
	vk::raii::Device& dev, const std::vector<uint32_t>& spv,
	std::span<const std::pair<uint32_t, HeapSlot>> resourceBindings, uint32_t resourceDescriptorSize,
	std::span<const std::pair<uint32_t, HeapSamplerSlot>> samplerBindings,
	uint32_t samplerDescriptorSize) {
	std::vector<VkDescriptorSetAndBindingMappingEXT> mappings;
	mappings.reserve(resourceBindings.size() + samplerBindings.size());
	const auto append = [&mappings](uint32_t binding, uint64_t heapOffset, uint32_t arrayStride) {
		VkDescriptorSetAndBindingMappingEXT m{};
		m.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_AND_BINDING_MAPPING_EXT;
		m.descriptorSet = 0;
		m.firstBinding = binding;
		m.bindingCount = 1;
		m.resourceMask = VK_SPIRV_RESOURCE_TYPE_ALL_EXT;
		m.source = VK_DESCRIPTOR_MAPPING_SOURCE_HEAP_WITH_CONSTANT_OFFSET_EXT;
		// 槽→字节换算现场（坑 5，HeapSlot / HeapSamplerSlot 强类型）。
		m.sourceData.constantOffset.heapOffset = heapOffset;
		m.sourceData.constantOffset.heapArrayStride = arrayStride;
		mappings.push_back(m);
	};
	for (const auto& [binding, heapSlot] : resourceBindings)
		append(binding, static_cast<uint64_t>(heapSlot.slot) * resourceDescriptorSize,
			resourceDescriptorSize);
	for (const auto& [binding, samplerSlot] : samplerBindings)
		append(binding, static_cast<uint64_t>(samplerSlot.slot) * samplerDescriptorSize, 0);

	VkShaderDescriptorSetAndBindingMappingInfoEXT mappingInfo{};
	mappingInfo.sType = VK_STRUCTURE_TYPE_SHADER_DESCRIPTOR_SET_AND_BINDING_MAPPING_INFO_EXT;
	mappingInfo.mappingCount = static_cast<uint32_t>(mappings.size());
	mappingInfo.pMappings = mappings.data();

	VkShaderCreateInfoEXT raw{};
	raw.sType = VK_STRUCTURE_TYPE_SHADER_CREATE_INFO_EXT;
	raw.pNext = &mappingInfo;
	raw.flags = VK_SHADER_CREATE_DESCRIPTOR_HEAP_BIT_EXT;
	raw.stage = VK_SHADER_STAGE_COMPUTE_BIT;
	raw.codeType = VK_SHADER_CODE_TYPE_SPIRV_EXT;
	raw.codeSize = spv.size() * sizeof(uint32_t);
	raw.pCode = spv.data();
	raw.pName = "main";
	vk::ShaderCreateInfoEXT createInfo(raw);
	auto shaders = dev.createShadersEXT(std::vector<vk::ShaderCreateInfoEXT>{createInfo});
	return std::move(shaders[0]);
}

}  // namespace

/** `makeMappedCompute` 定义（契约见 shader.cppm 声明）。 */
vk::raii::ShaderEXT makeMappedCompute(vk::raii::Device& dev, const std::string& spvPath,
	std::span<const std::pair<std::string_view, HeapSlot>> bindingToSlot,
	uint32_t descriptorSize, ComputeAccessLog* log,
	std::span<const RgComputeShaderBindings> extraTables) {
	const auto spv = loadComputeSpvOrThrow(spvPath);
	// 名字 → 号（构造期一次，见 resolveComputeBindings 的构造期红线）
	const auto resolved = resolveComputeBindings(spvPath, bindingToSlot, extraTables);
	// 🔴 hazard 对账排在 createShadersEXT **之前**：未覆盖就抛，一个句柄都不建（零命令红线）。
	if (log)
		logComputeAccess(spvPath, bindingToSlot, *log, extraTables);
	return createMappedCompute(dev, spv, resolved, descriptorSize, {}, 0);
}

/** `makeMappedCompute` 混合映射重载定义（契约见 shader.cppm 声明）。 */
vk::raii::ShaderEXT makeMappedCompute(vk::raii::Device& dev, const std::string& spvPath,
	std::span<const std::pair<std::string_view, HeapSlot>> resourceBindings,
	std::span<const std::pair<std::string_view, HeapSamplerSlot>> samplerBindings,
	uint32_t resourceDescriptorSize, uint32_t samplerDescriptorSize, ComputeAccessLog* log,
	std::span<const RgComputeShaderBindings> extraTables) {
	const auto spv = loadComputeSpvOrThrow(spvPath);
	const auto resolvedResources = resolveComputeBindings(spvPath, resourceBindings, extraTables);
	const auto resolvedSamplers
		= resolveComputeSamplerBindings(spvPath, samplerBindings, extraTables);
	for (const auto& [resBinding, resSlot] : resolvedResources)
		for (const auto& [smpBinding, smpSlot] : resolvedSamplers)
			if (resBinding == smpBinding)
				throw std::runtime_error(fmt::format(
					"makeMappedCompute: shader '{}' 的 binding {} 同时映射到 resource 槽 {} 与 "
					"sampler 槽 {}——一个 binding 只能映射到一类堆槽",
					computeShaderKey(spvPath), resBinding, resSlot.slot, smpSlot.slot));
	if (log)
		logComputeAccess(spvPath, resourceBindings, *log, extraTables);
	return createMappedCompute(dev, spv, resolvedResources, resourceDescriptorSize,
		resolvedSamplers, samplerDescriptorSize);
}

/** `makeMappedComputeByBinding` 定义（契约见 shader.cppm 声明）。 */
vk::raii::ShaderEXT makeMappedComputeByBinding(vk::raii::Device& dev,
	const std::string& spvPath, std::span<const std::pair<uint32_t, HeapSlot>> bindingToSlot,
	uint32_t descriptorSize) {
	const auto spv = loadComputeSpvOrThrow(spvPath);
	return createMappedCompute(dev, spv, bindingToSlot, descriptorSize, {}, 0);
}

/** `makePerLevelComputeShader` 定义（契约见 shader.cppm 声明）。 */
std::expected<vk::raii::ShaderEXT, Error> makePerLevelComputeShader(vk::raii::Device& dev,
	const std::vector<uint32_t>& code, uint32_t srcSlot, uint32_t dstSlot,
	uint32_t samplerSlot, uint32_t resourceDescriptorSize, uint32_t samplerDescriptorSize,
	uint32_t levelIndex, std::string_view sub) {
	VkDescriptorSetAndBindingMappingEXT mappings[3]{};
	// binding 0 = src sampled image（resource heap，push-index 源，heapOffset = src 槽字节偏移）
	mappings[0].sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_AND_BINDING_MAPPING_EXT;
	mappings[0].firstBinding = 0;
	mappings[0].bindingCount = 1;
	mappings[0].resourceMask = VK_SPIRV_RESOURCE_TYPE_ALL_EXT;
	mappings[0].source = VK_DESCRIPTOR_MAPPING_SOURCE_HEAP_WITH_PUSH_INDEX_EXT;
	mappings[0].sourceData.pushIndex.heapOffset = srcSlot * resourceDescriptorSize;
	mappings[0].sourceData.pushIndex.pushOffset = kPushIndexByte;
	mappings[0].sourceData.pushIndex.heapIndexStride = resourceDescriptorSize;
	mappings[0].sourceData.pushIndex.heapArrayStride = resourceDescriptorSize;
	mappings[0].sourceData.pushIndex.pEmbeddedSampler = nullptr;
	mappings[0].sourceData.pushIndex.useCombinedImageSamplerIndex = VK_FALSE;
	// binding 1 = dst storage image（resource heap，push-index 源）。整条 struct 赋值继承
	// binding 0 已填的全部字段（含 heapIndexStride / heapArrayStride / pushOffset），随后只改
	// firstBinding 与 heapOffset——原 env_prefilter / mip_gen 两份实现的既有形态，勿"补齐"。
	mappings[1] = mappings[0];
	mappings[1].firstBinding = 1;
	mappings[1].sourceData.pushIndex.heapOffset = dstSlot * resourceDescriptorSize;
	// binding 2 = sampler（sampler heap，constant-offset 源；一份全 level 共用、从不重写）
	mappings[2].sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_AND_BINDING_MAPPING_EXT;
	mappings[2].firstBinding = 2;
	mappings[2].bindingCount = 1;
	mappings[2].resourceMask = VK_SPIRV_RESOURCE_TYPE_ALL_EXT;
	mappings[2].source = VK_DESCRIPTOR_MAPPING_SOURCE_HEAP_WITH_CONSTANT_OFFSET_EXT;
	mappings[2].sourceData.constantOffset.heapOffset = samplerSlot * samplerDescriptorSize;
	mappings[2].sourceData.constantOffset.heapArrayStride = 0;
	mappings[2].sourceData.constantOffset.pEmbeddedSampler = nullptr;

	VkShaderDescriptorSetAndBindingMappingInfoEXT mappingInfo{};
	mappingInfo.sType = VK_STRUCTURE_TYPE_SHADER_DESCRIPTOR_SET_AND_BINDING_MAPPING_INFO_EXT;
	mappingInfo.mappingCount = 3;
	mappingInfo.pMappings = mappings;

	VkShaderCreateInfoEXT raw{};
	raw.sType = VK_STRUCTURE_TYPE_SHADER_CREATE_INFO_EXT;
	raw.pNext = &mappingInfo;
	raw.flags = VK_SHADER_CREATE_DESCRIPTOR_HEAP_BIT_EXT;
	raw.stage = VK_SHADER_STAGE_COMPUTE_BIT;
	raw.codeType = VK_SHADER_CODE_TYPE_SPIRV_EXT;
	raw.codeSize = code.size() * sizeof(uint32_t);
	raw.pCode = code.data();
	raw.pName = "main";
	vk::ShaderCreateInfoEXT createInfo(raw);
	try {
		auto built = dev.createShadersEXT(std::vector<vk::ShaderCreateInfoEXT>{createInfo});
		return std::move(built[0]);
	} catch (const vk::SystemError& e) {
		return std::unexpected(Error{ErrorCode::VulkanError,
			fmt::format("{}: compute shader object 创建失败（level {}）: {}",
				sub, levelIndex, e.what())});
	}
}

}  // namespace Knodax
