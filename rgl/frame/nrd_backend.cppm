module;
// `NrdBackendImpl` 的定义（private 字段 / NRD 实例）住在本模块内部；消费者只看见
// `NrdBackend` 的公开方法。GMF 里的 NRD/VMA 头不会经 import 传播给消费者，但实现分区
// （resources / dispatch）需要完整定义才能写成员函数，所以定义放在主接口而不是实现分区。
#include <NRD.h>           // NVIDIA NRD（proprietary；过渡依赖，后续按拍板重写移除）
#include <vk_mem_alloc.h>  // VmaAllocationCreateInfo / VMA_MEMORY_USAGE_*（VmaRaii 的 C 面）
#include <vulkan/vulkan.h>

export module nrd_backend;

import rlstd;
import rlvk;
import VmaRaii;  // VmaAllocatorRAII（后端自己持有 permanent/transient pool 纹理）
import vk_device;  // DeviceContext（构造时取 raii device 的调用方只用它，接口本身不收）

namespace RGL {

/**
 * 一帧喂给 NRD 的用户侧资源与相机参数。
 *
 * 所有 image view 必须指向**同一分辨率**（= `NrdBackend` 构造时给的 extent），且：
 *  · `motion` 必须是**可写**的（NRD 的 Temporal accumulation 会写回 IN_MV）；
 *  · 五张图在调用 `record` 前都必须处于 `VK_IMAGE_LAYOUT_GENERAL`（后端按 descriptor-set
 *    模式直接绑定，不替调用方做布局转换；图节点侧由渲染图保证）；
 *  · `motion.xy` 的单位是 UV（`prevUv − curUv`），所以 `motionVectorScale` 固定为 (1,1,0)。
 * 其余三张是只读 guide / noisy input。
 */
export struct NrdFrameParams {
	vk::ImageView viewZ{};                ///< IN_VIEWZ：R16F，正值（前向 view-space 深度）
	vk::ImageView normalRoughness{};      ///< IN_NORMAL_ROUGHNESS：R10G10B10A2_UNORM（NRD 打包）
	vk::ImageView motion{};               ///< IN_MV：RGBA16F，.xy = UV 位移；NRD 会写回
	vk::ImageView radianceHitDist{};      ///< IN_DIFF_RADIANCE_HITDIST：RGBA16F（YCoCg + norm hitDist）
	vk::ImageView specularRadianceHitDist{};///< IN_SPEC_RADIANCE_HITDIST：RGBA16F（YCoCg + norm hitDist）
	vk::ImageView outputRadianceHitDist{};///< OUT_DIFF_RADIANCE_HITDIST：RGBA16F；NRD 当临时图复用
	vk::ImageView outputSpecularRadianceHitDist{};///< OUT_SPEC_RADIANCE_HITDIST：RGBA16F
	/** 当前帧 view→clip（**投影矩阵**，列主序，未抖动；NRD 的 CommonSettings 契约）。 */
	std::array<float, 16> viewToClip{};
	/** 上一帧 view→clip（**投影矩阵**，列主序，未抖动）。 */
	std::array<float, 16> viewToClipPrev{};
	/** 当前帧 world→view（列主序）。 */
	std::array<float, 16> worldToView{};
	/** 当前世界 → 上一帧 view（列主序；复合 scene spin / 渲染原点差，不能只给上一帧 view）。 */
	std::array<float, 16> worldToViewPrev{};
	/** 首帧 / resize / 显式清历史时置 true（映射到 AccumulationMode::CLEAR_AND_RESTART）。 */
	bool resetHistory = false;
	/** 有效去噪距离（世界单位）；viewZ >= 它的像素不参与。 */
	float denoisingRange = 500000.0f;
	/** 视差阈值；先给 NRD 默认值，调参属于后面的图像质量阶段。 */
	float disocclusionThreshold = 0.01f;
	/** 备用视差阈值（本后端不喂 IN_DISOCCLUSION_THRESHOLD_MIX，仅填 CommonSettings）。 */
	float disocclusionThresholdAlternate = 0.05f;
	/** 当前帧相机抖动（像素，[-0.5, 0.5]）；不抖动时全 0。 */
	float cameraJitter[2] = {};
	/** 上一帧相机抖动。 */
	float cameraJitterPrev[2] = {};
};

namespace detail {

inline constexpr uint32_t kFrameSlotCount = 2;

/** NRD 后端实现体（消费者只看 `NrdBackend` 的公开面；这里为模块分区共享定义）。 */
export struct NrdBackendImpl {
	/** 一张 NRD 池纹理 + 它的默认 2D view。 */
	struct Texture {
		VmaImage image;
		std::optional<vk::raii::ImageView> view;
		vk::Format format = vk::Format::eUndefined;
		vk::Extent2D extent{};
	};

	/** 双帧环里的一槽：描述符池 + 本槽 constants UBO。 */
	struct FrameSlot {
		/** 构造空槽（描述符池先置空，随后由 createFrameSlots 创建）。 */
		FrameSlot() : pool(nullptr) {}
		vk::raii::DescriptorPool pool;
		std::vector<vk::raii::DescriptorSet> sets;
		VmaBuffer constants;
		std::byte* mapped = nullptr;
	};

	vk::raii::Device& device;
	const vk::raii::PhysicalDevice& physical;
	const VmaAllocatorRAII& allocator;
	vk::Extent2D extent;
	nrd::Instance* instance = nullptr;
	const nrd::LibraryDesc* lib = nullptr;
	const nrd::InstanceDesc* desc = nullptr;
	uint32_t identifier = 0;
	uint32_t resourcesSpaceIndex = 0;
	uint32_t cbSamplerSpaceIndex = 1;
	uint32_t cbBinding = 0;
	uint32_t textureBase = 0;
	uint32_t storageBase = 0;
	uint32_t maxDispatches = 0;
	uint32_t cbMaxSize = 0;
	vk::DeviceSize cbStride = 0;
	std::vector<vk::raii::DescriptorSetLayout> resourceLayouts;
	vk::raii::DescriptorSetLayout cbSamplerLayoutHandle{nullptr};
	std::vector<vk::raii::PipelineLayout> pipelineLayouts;
	std::vector<vk::raii::ShaderEXT> shaders;
	std::vector<vk::raii::Sampler> samplers;
	std::vector<Texture> permanentPool;
	std::vector<Texture> transientPool;
	std::array<std::optional<FrameSlot>, kFrameSlotCount> frameSlots;
	bool poolsInitialized = false;
	uint32_t frameIndex = 0;
	uint32_t lastDispatchCount = 0;

	/** 创建 NRD 实例、池纹理、布局、samplers 与双帧槽。 */
	NrdBackendImpl(vk::raii::Device& dev, const vk::raii::PhysicalDevice& phys,
		const VmaAllocatorRAII& alloc, vk::Extent2D extent_);
	/** 销毁 NRD 实例与全部 Vulkan 资源。 */
	~NrdBackendImpl();


/** 创建 set0/set1 布局与每条 pipeline 的 pipeline layout。 */
	void createSetLayouts();
/** 为每条 NRD pipeline 创建 compute shader object。 */
	void createShaders();
/** 按 NRD InstanceDesc 创建两个 clamp sampler。 */
	void createSamplers();
/** 按 InstanceDesc 分配 permanent/transient pool 纹理与 view。 */
	void createPools();
/** 创建双帧描述符池与 constants UBO。 */
	void createFrameSlots();
/** 创建一张可采样 + 可存储的池纹理及其 view。 */
	[[nodiscard]] Texture createTexture(vk::Format format, vk::Extent2D texExtent, const char* name);
/** 把池纹理从 Undefined 一次性转到 General。 */
	void initializePools(vk::raii::CommandBuffer& cmd);
/** 发一条 compute→compute 的粗粒度全局内存 barrier。 */
	void barrier(vk::raii::CommandBuffer& cmd);
/** 把 NRD ResourceDesc 映射到用户图或池纹理 view。 */
	[[nodiscard]] vk::ImageView imageFor(const nrd::ResourceDesc& resource,
		const NrdFrameParams& frame) const;
/** 写一个 dispatch 的 set0 资源 / set1 CB+samplers。 */
	void writeDispatchDescriptors(FrameSlot& slot, const nrd::DispatchDesc& dispatch,
		const NrdFrameParams& frame, vk::DescriptorSet set0, vk::DescriptorSet set1,
		vk::DeviceSize cbOffset);
/** 把 NrdFrameParams 填进 NRD CommonSettings 并设 denoiser settings。 */
	void applySettings(const NrdFrameParams& frame);
/** 取本帧 NRD dispatch 列表并校验数量预算。 */
	[[nodiscard]] std::pair<const nrd::DispatchDesc*, uint32_t> fetchDispatches();
/** 追加 set0 的逐资源 image 描述符写入。 */
	void appendResourceWrites(const nrd::DispatchDesc& dispatch, const NrdFrameParams& frame,
		vk::DescriptorSet set0, std::vector<vk::WriteDescriptorSet>& writes,
		std::vector<vk::DescriptorImageInfo>& imageInfos, uint32_t& texIndex,
		uint32_t& storageIndex);
/** 上传一个 dispatch 的 constants 并追加 UBO 描述符写入。 */
	void appendConstantWrite(FrameSlot& slot, const nrd::DispatchDesc& dispatch,
		vk::DescriptorSet set1, vk::DeviceSize cbOffset,
		std::vector<vk::WriteDescriptorSet>& writes,
		std::vector<vk::DescriptorBufferInfo>& bufferInfos);
/** 追加 set1 的 sampler 描述符写入。 */
	void appendSamplerWrites(vk::DescriptorSet set1, std::vector<vk::WriteDescriptorSet>& writes,
		std::vector<vk::DescriptorImageInfo>& imageInfos);
/** 分配描述符集、写描述符、绑定并 dispatch 一条 NRD pass。 */
	void recordDispatch(vk::raii::CommandBuffer& cmd, FrameSlot& slot,
		const nrd::DispatchDesc& dispatch, const NrdFrameParams& frame, uint32_t dispatchIndex);
/** 执行一帧 NRD 的完整录制。 */
	uint32_t recordFrame(vk::raii::CommandBuffer& cmd, const NrdFrameParams& frame,
		uint32_t frameSlot);
};

}  // namespace detail

/**
 * NVIDIA NRD（REBLUR_DIFFUSE_SPECULAR）的 **descriptor-set 后端**。
 *
 * 职责边界：NRD 只算 dispatch 列表；本类负责 NRD 文档要求宿主做的那一半——
 *   · 按 `InstanceDesc` 建 permanent / transient pool 纹理与 view；
 *   · 建 set0（资源）/ set1（CB + samplers）布局，以及每条 pipeline 的 `VkPipelineLayout`；
 *   · 每帧 `SetCommonSettings` / `SetDenoiserSettings` / `GetComputeDispatches`；
 *   · 为每个 dispatch 分配描述符集、写描述符、上传 constants UBO、发 dispatch 与 barrier。
 *
 * 🔴 与主渲染路径的 descriptor heap **刻意分离**：NRD 的 SPIR-V 用 set0/set1，本类不用
 * `VK_SHADER_CREATE_DESCRIPTOR_HEAP_BIT_EXT`；这是用户拍板的过渡形态。检查器对 `nrd_backend`
 * 模块给窄豁免（钥匙 = 代码里真的出现 `nrd::CreateInstance`）。
 *
 * 🔴 **所有 NRD 内部 pool 纹理长期处于 `eGeneral`**：NRD 的同一张历史图会在不同 pass 里
 * 以 SRV/UAV 两种身份出现，逐 pass 跟踪布局会把「descriptor 声明布局」变成第二份真相源。
 * 代价是采样性能略差，收益是 barrier 只需要 coarse compute→compute。
 *
 * 🔴 生命周期：`device` / `allocator` 必须比本对象长寿；`frameSlot` 只有两个槽，调用方
 * 必须保证**同一槽上一次提交已完成**（RGL 的双帧在飞环满足这条；测试里用 waitIdle）。
 */
export class NrdBackend {
   public:
	/**
	 * 创建 NRD 实例、纹理池、描述符布局、samplers、pipeline layout 与 shader object。
	 * @param device    逻辑设备（必须启用 VK_EXT_shader_object）
	 * @param physical  物理设备（格式能力查询）
	 * @param allocator VMA 分配器（后端分配 pool 纹理与 constants buffer）
	 * @param extent    去噪分辨率（NRD 不支持运行时 resize；变了要重建本对象）
	 * @throw std::runtime_error NRD 实例 / 格式 / 资源 / 描述符 / shader object 创建失败
	 */
	NrdBackend(vk::raii::Device& device, const vk::raii::PhysicalDevice& physical,
		const VmaAllocatorRAII& allocator, vk::Extent2D extent);

	/** 销毁 NRD 实例与全部 Vulkan 资源（声明逆序析构）。 */
	~NrdBackend();

	/** 禁止拷贝（持有 NRD 实例与 Vulkan 资源）。 */
	NrdBackend(const NrdBackend&) = delete;
	/** 禁止拷贝赋值。 */
	NrdBackend& operator=(const NrdBackend&) = delete;

	/**
	 * 录一帧 NRD：设置 common/denoiser settings、取 dispatch、写描述符并 dispatch。
	 *
	 * 调用约定：五张用户图必须已在 `eGeneral`；`frameSlot < 2` 且该槽上一次提交已完成。
	 * @param cmd       正在录制的命令缓冲
	 * @param frame     本帧输入 / 输出 / 相机参数
	 * @param frameSlot 双缓冲槽（0/1）
	 * @return 本帧实际发出的 NRD dispatch 数（含首帧 clear dispatch）
	 * @throw std::runtime_error NRD 返回失败或出现本后端未映射的资源类型
	 */
	uint32_t record(vk::raii::CommandBuffer& cmd, const NrdFrameParams& frame, uint32_t frameSlot);

	/** @return 构造时固定的去噪分辨率。 */
	[[nodiscard]] vk::Extent2D extent() const;

	/** @return 已创建的 pipeline/shader object 数（REBLUR_DIFFUSE_SPECULAR v4.18 = 14）。 */
	[[nodiscard]] uint32_t pipelineCount() const;
	/** @return NRD InstanceDesc 报的 sampler 数（= 2）。 */
	[[nodiscard]] uint32_t samplerCount() const;
	/** @return 资源 descriptor set 的 space（NRD v4.18 = 0）。 */
	[[nodiscard]] uint32_t resourcesSpace() const;
	/** @return CB+samplers descriptor set 的 space（NRD v4.18 = 1）。 */
	[[nodiscard]] uint32_t cbSamplerSpace() const;
	/** @return set 1 里 constant buffer 的 Vulkan binding（= 2）。 */
	[[nodiscard]] uint32_t constantBufferBinding() const;
	/** @return set 0 里 SRV 纹理的起始 binding（= 20）。 */
	[[nodiscard]] uint32_t textureBindingBase() const;
	/** @return set 0 里 UAV 纹理的起始 binding（= 3）。 */
	[[nodiscard]] uint32_t storageBindingBase() const;
	/** @return permanent pool 纹理数（REBLUR_DIFFUSE_SPECULAR v4.18 = 13）。 */
	[[nodiscard]] uint32_t permanentPoolSize() const;
	/** @return transient pool 纹理数（REBLUR_DIFFUSE_SPECULAR v4.18 = 8）。 */
	[[nodiscard]] uint32_t transientPoolSize() const;
	/** @return 最近一帧 `record` 发出的 dispatch 数。 */
	[[nodiscard]] uint32_t lastDispatchCount() const;
	/** @return 第 i 条 pipeline 的 set 0 布局（i < pipelineCount()）。 */
	[[nodiscard]] const vk::raii::DescriptorSetLayout& resourceLayout(uint32_t i) const;
	/** @return 所有 pipeline 共用的 set 1 布局（CB + samplers）。 */
	[[nodiscard]] const vk::raii::DescriptorSetLayout& cbSamplerLayout() const;

   private:
	std::unique_ptr<detail::NrdBackendImpl> impl;
};

}  // namespace RGL
