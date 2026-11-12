module;
#include <NRD.h>           // NVIDIA NRD（proprietary；过渡依赖，后续按拍板重写移除）
#include <vk_mem_alloc.h>  // VmaAllocationCreateInfo / VMA_MEMORY_USAGE_*（VmaRaii 的 C 面）
#include <vulkan/vulkan.h>

module nrd_backend:impl;

import rlstd;
import rlvk;
import VmaRaii;
import nrd_backend;

namespace RGL {

namespace {

/** NRD 后端统一抛错前缀。 */
[[noreturn]] void refuseNrd(const std::string& message) {
	throw std::runtime_error("nrd backend: " + message);
}

/** 造一条单描述符的 image binding。 */
vk::DescriptorSetLayoutBinding makeImageBinding(uint32_t binding, bool storage) {
	vk::DescriptorSetLayoutBinding b{};
	b.binding = binding;
	b.descriptorType = storage ? vk::DescriptorType::eStorageImage : vk::DescriptorType::eSampledImage;
	b.descriptorCount = 1;
	b.stageFlags = vk::ShaderStageFlagBits::eCompute;
	b.pImmutableSamplers = nullptr;
	return b;
}

/** 按 NRD pipeline 的资源范围造 set0 布局。 */
vk::raii::DescriptorSetLayout createResourceLayout(vk::raii::Device& device,
	const nrd::InstanceDesc& desc, const nrd::LibraryDesc& lib, const nrd::PipelineDesc& pipeline) {
	const uint32_t textureBase
		= desc.resourcesBaseRegisterIndex + lib.spirvBindingOffsets.textureOffset;
	const uint32_t storageBase
		= desc.resourcesBaseRegisterIndex + lib.spirvBindingOffsets.storageTextureAndBufferOffset;
	std::vector<vk::DescriptorSetLayoutBinding> bindings;
	for (uint32_t r = 0; r < pipeline.resourceRangesNum; ++r) {
		const nrd::ResourceRangeDesc& range = pipeline.resourceRanges[r];
		const bool storage = range.descriptorType == nrd::DescriptorType::STORAGE_TEXTURE;
		const uint32_t base = storage ? storageBase : textureBase;
		// NRD 的 HLSL 逐个声明 `register(t0)/t1/...`，DXC 展开成 binding 20/21/...；
		// 因此这里必须**一个描述符一个 binding**，不能写成 binding 20 + count=N 的数组。
		for (uint32_t i = 0; i < range.descriptorsNum; ++i)
			bindings.push_back(makeImageBinding(base + i, storage));
	}
	vk::DescriptorSetLayoutCreateInfo ci{};
	ci.setBindings(bindings);
	return vk::raii::DescriptorSetLayout(device, ci);
}

/** 把常量缓冲步长对齐到设备要求。 */
vk::DeviceSize alignUp(vk::DeviceSize value, vk::DeviceSize alignment) {
	return (value + alignment - 1u) / alignment * alignment;
}

}  // namespace



detail::NrdBackendImpl::NrdBackendImpl(vk::raii::Device& dev,
	const vk::raii::PhysicalDevice& phys, const VmaAllocatorRAII& alloc, vk::Extent2D extent_)
	: device(dev), physical(phys), allocator(alloc), extent(extent_) {
		if (extent.width == 0 || extent.height == 0 || extent.width > 0xFFFFu || extent.height > 0xFFFFu)
			refuseNrd("extent must be in [1, 65535]");
		lib = nrd::GetLibraryDesc();
		// 适配器 shader 按这两档编码写死（见 `rtgi_nrd_shape.slang` 的 ABI 函数）；NRD 的
		// CMake 档一旦漂了，shader 与库会各说各话：正常运行、只是法向/roughness 解码错。
		// 所以这里在构造期把 LibraryDesc 报的档位当契约复核，不匹配直接拒启动。
		if (lib->normalEncoding != nrd::NormalEncoding::R10_G10_B10_A2_UNORM
			|| lib->roughnessEncoding != nrd::RoughnessEncoding::LINEAR)
			refuseNrd("NRD encoding must be R10G10B10A2 normal + LINEAR roughness "
				"(rtgi_nrd_adapter's packing is written against that build)");
		const nrd::DenoiserDesc denoiser{0u, nrd::Denoiser::REBLUR_DIFFUSE_SPECULAR};
		nrd::InstanceCreationDesc creation{};
		creation.denoisers = &denoiser;
		creation.denoisersNum = 1;
		if (nrd::CreateInstance(creation, instance) != nrd::Result::SUCCESS || instance == nullptr)
			refuseNrd("nrd::CreateInstance(REBLUR_DIFFUSE_SPECULAR) failed");
		try {
			desc = nrd::GetInstanceDesc(*instance);
			if (desc == nullptr)
				refuseNrd("nrd::GetInstanceDesc returned null");
			resourcesSpaceIndex = desc->resourcesSpaceIndex;
			cbSamplerSpaceIndex = desc->constantBufferAndSamplersSpaceIndex;
			cbBinding = desc->constantBufferRegisterIndex + lib->spirvBindingOffsets.constantBufferOffset;
			textureBase = desc->resourcesBaseRegisterIndex + lib->spirvBindingOffsets.textureOffset;
			storageBase = desc->resourcesBaseRegisterIndex
				+ lib->spirvBindingOffsets.storageTextureAndBufferOffset;
			cbMaxSize = desc->constantBufferMaxDataSize;
			if (cbMaxSize == 0)
				refuseNrd("instance reports zero constant buffer size");
			maxDispatches = std::max<uint32_t>(desc->descriptorPoolDesc.setsMaxNum,
				desc->pipelinesNum + 8u);
			if (maxDispatches == 0)
				refuseNrd("instance reports zero descriptor-set capacity");
			const vk::DeviceSize minAlign = physical.getProperties().limits.minUniformBufferOffsetAlignment;
			cbStride = alignUp(cbMaxSize, std::max<vk::DeviceSize>(minAlign, 1));

			createSetLayouts();
			createShaders();
			createSamplers();
			createPools();
			createFrameSlots();
		} catch (...) {
			if (instance != nullptr) {
				nrd::DestroyInstance(*instance);
				instance = nullptr;
			}
			throw;
		}
	}


detail::NrdBackendImpl::~NrdBackendImpl() {
		// 显式按声明逆序释放 Vulkan 资源，最后销毁 NRD 实例。成员析构本来也会反序，
		// 但 NRD 实例是先于这些资源创建的；这里把顺序写死，避免以后加成员时漂。
		frameSlots = {};
		transientPool.clear();
		permanentPool.clear();
		samplers.clear();
		shaders.clear();
		pipelineLayouts.clear();
		cbSamplerLayoutHandle = vk::raii::DescriptorSetLayout{nullptr};
		resourceLayouts.clear();
		if (instance != nullptr) {
			nrd::DestroyInstance(*instance);
			instance = nullptr;
		}
	}

void detail::NrdBackendImpl::createSetLayouts() {
	resourceLayouts.reserve(desc->pipelinesNum);
	for (uint32_t i = 0; i < desc->pipelinesNum; ++i)
		resourceLayouts.push_back(createResourceLayout(device, *desc, *lib, desc->pipelines[i]));

	std::vector<vk::DescriptorSetLayoutBinding> cbBindings;
	vk::DescriptorSetLayoutBinding cb{};
	cb.binding = cbBinding;
	cb.descriptorType = vk::DescriptorType::eUniformBuffer;
	cb.descriptorCount = 1;
	cb.stageFlags = vk::ShaderStageFlagBits::eCompute;
	cbBindings.push_back(cb);
	for (uint32_t i = 0; i < desc->samplersNum; ++i) {
		vk::DescriptorSetLayoutBinding s{};
		s.binding = desc->samplersBaseRegisterIndex + lib->spirvBindingOffsets.samplerOffset + i;
		s.descriptorType = vk::DescriptorType::eSampler;
		s.descriptorCount = 1;
		s.stageFlags = vk::ShaderStageFlagBits::eCompute;
		cbBindings.push_back(s);
	}
	vk::DescriptorSetLayoutCreateInfo cbCi{};
	cbCi.setBindings(cbBindings);
	cbSamplerLayoutHandle = vk::raii::DescriptorSetLayout(device, cbCi);

	pipelineLayouts.reserve(desc->pipelinesNum);
	for (uint32_t i = 0; i < desc->pipelinesNum; ++i) {
		const std::array<vk::DescriptorSetLayout, 2> sets{
			*resourceLayouts[i], *cbSamplerLayoutHandle};
		vk::PipelineLayoutCreateInfo ci{};
		ci.setSetLayouts(sets);
		pipelineLayouts.emplace_back(device, ci);
	}
}

void detail::NrdBackendImpl::createShaders() {
	shaders.reserve(desc->pipelinesNum);
	for (uint32_t i = 0; i < desc->pipelinesNum; ++i) {
		const nrd::PipelineDesc& p = desc->pipelines[i];
		if (p.computeShaderSPIRV.bytecode == nullptr || p.computeShaderSPIRV.size == 0)
			refuseNrd("NRD pipeline has empty SPIR-V");
		// ShaderMake 的 blob 是**紧凑打包**的：FindPermutationInBlob 返回的指针只保证
		// 指向 SPIR-V 起始，不保证 4B 对齐（实测 VVL 08493 当场拦）。另外有的构建会在
		// 前面带一小段私有头，所以这里复制到对齐缓冲并检查 SPIR-V magic，而不是直接把
		// SDK 的指针交给 Vulkan。
		if (p.computeShaderSPIRV.size % 4 != 0)
			refuseNrd("NRD pipeline SPIR-V size is not a multiple of 4");
		std::vector<uint32_t> alignedCode(p.computeShaderSPIRV.size / 4);
		std::memcpy(alignedCode.data(), p.computeShaderSPIRV.bytecode, p.computeShaderSPIRV.size);
		if (alignedCode.empty() || alignedCode.front() != 0x07230203u)
			refuseNrd("NRD pipeline blob does not start with SPIR-V magic");
		const std::array<vk::DescriptorSetLayout, 2> sets{
			*resourceLayouts[i], *cbSamplerLayoutHandle};
		vk::ShaderCreateInfoEXT ci{};
		ci.stage = vk::ShaderStageFlagBits::eCompute;
		ci.codeType = vk::ShaderCodeTypeEXT::eSpirv;
		ci.codeSize = p.computeShaderSPIRV.size;
		ci.pCode = alignedCode.data();
		ci.pName = desc->shaderEntryPoint;
		ci.setLayoutCount = static_cast<uint32_t>(sets.size());
		ci.pSetLayouts = sets.data();
		auto created = device.createShadersEXT(std::vector<vk::ShaderCreateInfoEXT>{ci});
		if (created.size() != 1)
			refuseNrd("createShadersEXT returned unexpected count");
		shaders.push_back(std::move(created[0]));
	}
}

void detail::NrdBackendImpl::createFrameSlots() {
	const uint32_t perSetTex = std::max<uint32_t>(desc->descriptorPoolDesc.perSetTexturesMaxNum, 1u);
	const uint32_t perSetStorage
		= std::max<uint32_t>(desc->descriptorPoolDesc.perSetStorageTexturesMaxNum, 1u);
	const uint32_t totalTex = std::max<uint32_t>(desc->descriptorPoolDesc.totalTexturesNum,
		perSetTex * maxDispatches);
	const uint32_t totalStorage = std::max<uint32_t>(
		desc->descriptorPoolDesc.totalStorageTexturesNum, perSetStorage * maxDispatches);
	const uint32_t samplerDescriptors = std::max<uint32_t>(desc->samplersNum, 1u) * maxDispatches;
	static constexpr const char* kCbNames[] = {"nrd/cb0", "nrd/cb1"};
	for (uint32_t slotIndex = 0; slotIndex < kFrameSlotCount; ++slotIndex) {
		FrameSlot& slot = frameSlots[slotIndex].emplace();
		const std::array<vk::DescriptorPoolSize, 4> sizes{{
			{vk::DescriptorType::eUniformBuffer, maxDispatches},
			{vk::DescriptorType::eSampler, samplerDescriptors},
			{vk::DescriptorType::eSampledImage, totalTex},
			{vk::DescriptorType::eStorageImage, totalStorage},
		}};
		vk::DescriptorPoolCreateInfo poolCi{};
		poolCi.flags = vk::DescriptorPoolCreateFlagBits::eFreeDescriptorSet;
		poolCi.maxSets = maxDispatches * 2u;
		poolCi.setPoolSizes(sizes);
		slot.pool = vk::raii::DescriptorPool(device, poolCi);

		vk::BufferCreateInfo bci{};
		bci.size = cbStride * maxDispatches;
		bci.usage = vk::BufferUsageFlagBits::eUniformBuffer;
		bci.sharingMode = vk::SharingMode::eExclusive;
		VmaAllocationCreateInfo ai{};
		ai.usage = VMA_MEMORY_USAGE_CPU_TO_GPU;
		ai.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT;
		VmaAllocationInfo info{};
		auto buffer = allocator.createBuffer(bci, ai, &info, kCbNames[slotIndex]);
		if (!buffer || info.pMappedData == nullptr)
			refuseNrd("constants UBO creation failed");
		slot.constants = std::move(*buffer);
		slot.mapped = static_cast<std::byte*>(info.pMappedData);
	}
}

void detail::NrdBackendImpl::initializePools(vk::raii::CommandBuffer& cmd) {
	if (poolsInitialized)
		return;
	std::vector<vk::ImageMemoryBarrier2> barriers;
	barriers.reserve(permanentPool.size() + transientPool.size());
	auto add = [&](const Texture& t) {
		vk::ImageMemoryBarrier2 b{};
		b.srcStageMask = vk::PipelineStageFlagBits2::eTopOfPipe;
		b.srcAccessMask = vk::AccessFlagBits2::eNone;
		b.dstStageMask = vk::PipelineStageFlagBits2::eComputeShader;
		b.dstAccessMask = vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite;
		b.oldLayout = vk::ImageLayout::eUndefined;
		b.newLayout = vk::ImageLayout::eGeneral;
		b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		b.image = t.image.image;
		b.subresourceRange = vk::ImageSubresourceRange{
			vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
		barriers.push_back(b);
	};
	for (const Texture& t : permanentPool)
		add(t);
	for (const Texture& t : transientPool)
		add(t);
	vk::DependencyInfo dep{};
	dep.setImageMemoryBarriers(barriers);
	cmd.pipelineBarrier2(dep);
	poolsInitialized = true;
}

void detail::NrdBackendImpl::barrier(vk::raii::CommandBuffer& cmd) {
	vk::MemoryBarrier2 mb{};
	mb.srcStageMask = vk::PipelineStageFlagBits2::eComputeShader;
	mb.srcAccessMask = vk::AccessFlagBits2::eShaderWrite;
	mb.dstStageMask = vk::PipelineStageFlagBits2::eComputeShader;
	mb.dstAccessMask = vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite;
	vk::DependencyInfo dep{};
	dep.setMemoryBarriers(mb);
	cmd.pipelineBarrier2(dep);
}

NrdBackend::NrdBackend(vk::raii::Device& device, const vk::raii::PhysicalDevice& physical,
	const VmaAllocatorRAII& allocator, vk::Extent2D extent)
	: impl(std::make_unique<detail::NrdBackendImpl>(device, physical, allocator, extent)) {}

NrdBackend::~NrdBackend() = default;

vk::Extent2D NrdBackend::extent() const { return impl->extent; }
uint32_t NrdBackend::pipelineCount() const {
	return static_cast<uint32_t>(impl->shaders.size());
}
uint32_t NrdBackend::samplerCount() const { return impl->desc->samplersNum; }
uint32_t NrdBackend::resourcesSpace() const { return impl->resourcesSpaceIndex; }
uint32_t NrdBackend::cbSamplerSpace() const { return impl->cbSamplerSpaceIndex; }
uint32_t NrdBackend::constantBufferBinding() const { return impl->cbBinding; }
uint32_t NrdBackend::textureBindingBase() const { return impl->textureBase; }
uint32_t NrdBackend::storageBindingBase() const { return impl->storageBase; }
uint32_t NrdBackend::permanentPoolSize() const {
	return static_cast<uint32_t>(impl->permanentPool.size());
}
uint32_t NrdBackend::transientPoolSize() const {
	return static_cast<uint32_t>(impl->transientPool.size());
}
uint32_t NrdBackend::lastDispatchCount() const { return impl->lastDispatchCount; }
const vk::raii::DescriptorSetLayout& NrdBackend::resourceLayout(uint32_t i) const {
	return impl->resourceLayouts.at(i);
}
const vk::raii::DescriptorSetLayout& NrdBackend::cbSamplerLayout() const {
	return impl->cbSamplerLayoutHandle;
}

uint32_t NrdBackend::record(vk::raii::CommandBuffer& cmd, const NrdFrameParams& frame,
	uint32_t frameSlot) {
	return impl->recordFrame(cmd, frame, frameSlot);
}

}  // namespace RGL
