module;
#include <vk_mem_alloc.h>
export module vk_resources;
import kdxglm;
import kdxfmt;

import kdxstd;
import kdxvk;
import kdxlogger;
import VmaRaii;
import vulkan_utils;  // ImageDescChain + writeImageDescriptorToHeap（image 描述符链的唯一物化点；已核实 vulkan_utils 的传递闭包不含本模块，无环）
import vk_instance;
import vk_device;
import vk_swapchain;
import vkerror;
import slot_ledger;  // sampler heap 用户槽申报制台账（2026-10-04 槽相撞事故护栏，纯逻辑在 kdxbase）
import compute_access_log;  // B2-2：compute 访问日志宿主（纯值、零设备，kdxbase；账本挂这里的理由见 computeAccessLog()）
// 表面探针消费端（阶段 3）三张 buffer 的**元素契约**（kdxbase 生成物；installRtgiSurfaceBuffers
// 的入参类型。只 import 生成物、不 import rtgi_surface_consume——后者 import 链上有本模块，
// 反向 import = 模块环，签名理由 → installRtgiSurfaceBuffers 注释）。
import rtgi_surface_probe_types_generated;
// DI Stage 2：独立灯 buffer 的元素契约（`GpuLight`；容量由调用方按场景灯数运行期给出，
// 与 `FrameDrawList` 共用同一份反射生成物，不新开 schema）。
import lights_types_generated;
import velocity_field;  // D 批：上一帧历史 buffer 容量常量（kVelocityHistoryBytes）
import vfx_pool_contract;  // VfxPoolBuffer：VFX 粒子池四张 buffer 的稳定下标（kdxbase 纯值）

namespace Knodax {

/** EVSM 指数 c（批 11.6 EVSSM，**唯一权威源**）：矩编码 z = exp(c·(2d−1))。
 *  定值 5.5 由 RGBA16F 上限双约束 exp(2c) ≤ 65504 决定（Filament PCSS 同值，
 *  docs/evssm_plan.md §1）。消费方：EvssmShadow push constant（moments compute）、
 *  fallback far 最大矩（ensureEvssmSampleSlot 下方）；shadow.slang 消费端经
 *  scene data 阴影参数区的 evssmConst.x（迁移批 S-2 前是独立常量块，现经
 *  readShadowEvssmExponent）取本值
 *  ——shader 侧写字面量即双源红线。 */
export inline constexpr float kEvssmExponent = 5.5f;

/** descriptor heap 用户槽用途段（段间隔离，段内单调分配）。 */
export enum class SlotSegment : uint8_t {
	Geometry,  // 内建几何与模型顶点块（AssetTable::expectedGeometrySlot 契约段）
	Texture,   // 纹理 / cubemap 采样描述符（首槽 = 白纹理契约）
	Runtime,   // scene data、RT 采样槽、mip-gen、env-prefilter、cull 等运行期辅助槽
};

/**
 * 统一场景辐亮度场（SceneRadianceField，C2c）的 5 枚槽号：atlas(cube array) / sampler /
 * header / probe 表 / 回退计数（binding 75..79，其中 76 在 sampler heap）。两段式同
 * ensureRtgiGridSlots：装配期 ensureSceneRadianceFieldSlots 只发号 + 合法占位，烘焙后
 * installSceneRadianceField 以真资源覆写同一批槽。
 */
export struct SceneRadianceFieldSlots {
	uint32_t atlas = 0xFFFFFFFFu, atlas1 = 0xFFFFFFFFu, sampler = 0xFFFFFFFFu;
	uint32_t header = 0xFFFFFFFFu, probes = 0xFFFFFFFFu, fallback = 0xFFFFFFFFu;
	/** @return true = 槽已领取（atlas 非哨兵）。 */
	[[nodiscard]] bool allocated() const { return atlas != 0xFFFFFFFFu; }
};

/** 一枚镜面 atlas 的安装载荷（image + 本枚层数对应的探针数；atlas1 probeCount=0 = 不用）。 */
export struct SceneRadianceFieldAtlasInstall {
	vk::Image image{};
	uint32_t probeCount = 0;
};
/**
 * installSceneRadianceField 的装配载荷（真实 atlas 与 header/probes buffer 由烘焙器持有并
 * 保证活过渲染；本函数只把同一批稳定槽的描述符改指向它们）。
 */
export struct SceneRadianceFieldInstall {
	SceneRadianceFieldAtlasInstall atlas0, atlas1;
	uint32_t faceSize = 0, mipCount = 0, probeCount = 0;
	vk::DeviceAddress headerAddress = 0, probesAddress = 0;
	vk::DeviceSize headerBytes = 0, probesBytes = 0;
};

/**
 * IZB 四描述符槽号（批 11.3-1d 后半，`Resources::ensureIzbSlots` 发号）。
 * 哨兵 = 全 0xFFFFFFFF（未领）；槽号终身稳定（管线条目 bake 依赖，见 ensureIzbSlots 注释）。
 */
export struct IzbSlots {
	uint32_t head = 0xFFFFFFFFu;    ///< head[cell]（uint[G²]，NONE 哨兵）
	uint32_t nodes = 0xFFFFFFFFu;   ///< 节点 16B/像素 (u, v, lightDepth, next)
	uint32_t primed = 0xFFFFFFFFu;  ///< early-Z 每 cell 最大光深度（1e 消费）
	uint32_t mask = 0xFFFFFFFFu;    ///< 遮挡位图 1 bit/屏幕像素（izb_mask.frag 写）

	/**
	 * 四槽是否均已发放。
	 * @return true = ensureIzbSlots 已完成发放
	 */
	[[nodiscard]] bool allocated() const { return head != 0xFFFFFFFFu; }
};

/**
 * DI 灯**身份** hash（纯函数，零设备；`just test` 可测）：FNV-1a 32-bit over
 * `count` + 每个逻辑灯的 `color`（4 float）+ `params.x`（范围）+ `params.y`（类型）。
 *
 * 🔴 **刻意不含 `position` / `direction`**：
 *  · `position` 是**相对 `RenderOrigin`** 的（`writeGpuLight(..., origin, ...)`），而
 *    `RenderOrigin` 每帧 snap 到阴影纹素粒度并跟相机走 —— 相机一移动 position 就变，但
 *    "索引 → 哪一盏灯"没变，不该让 DI 历史失效（4c-2 初版用整块 1024B hash，实测一次
 *    抓图误触发 4 次重置）；
 *  · `direction` 可能随太阳动画转，同样不改变灯的身份。
 *
 * ⚠ 残余风险：同一槽换成「类型/颜色/范围全同、位置不同」的灯时**不会**触发重置（历史
 * 权重会错几帧，不崩、不报错）。这是用「丢一帧历史」换掉灯索引翻译表的代价（规格 §9
 * 第 13 行的已知偏离）。
 *
 * @param lights 灯数组（`FrameDrawList::diLightArray` 或任何 span）
 * @param count  逻辑灯数；实现里取 `min(count, lights.size())` 并**把取后的 count 一起 hash**
 *               （空数组与"一盏全零灯"因此不同；P2-I I1 起容量由调用方运行期给出、无固定上限）
 * @return FNV-1a 32-bit hash（0 不是特殊值；调用方用"上一帧 hash 是否为 0"判首帧）
 */
export uint32_t diLightIdentityHash(std::span<const GpuLight> lights, uint32_t count);

/**
 * DI 灯 buffer 的**规格字节数** = `sizeof(GpuLight) × capacity`（元素契约 = 反射生成物，
 * 不手抄 64）。P2-I I1 起容量由调用方按场景灯数运行期给出（旧固定 16 槽已删）。
 *
 * 与 `Resources::diLightBytes()` 的区别（两个都要，不是重复）：
 *  · 本函数是**纯公式**：与门 `rtgi.di` 无关、不需要 `Resources` 实例。消费方 =
 *    渲染图 buffer 附件的按名注册（`registerBufferAttachment(kDiLightBufferResourceName, …)`，
 *    注册发生在图编译之前，那时 buffer 可能还没建）；
 *  · 成员函数是**运行期实况**：门关 / 未领取时答 0，staging 分配与拷贝区间吃它。
 * 定义在分区 `vk_resources:di_lights`（与 `Resources::diLightBufferBytes` 同一条公式）。
 * @param capacity 灯槽数（≥ 1；调用方保证与 `ensureDiLightSlot(capacity)` 同值）
 * @return 灯 buffer 的规格字节数（恒 > 0）
 */
export vk::DeviceSize diLightBufferBytesFor(uint32_t capacity);

/**
 * `di_tile_lights` active 规格的**字节数纯公式** = `diTileBufferWordCount(extent) ×
 * sizeof(DiTileWord)`（图附件注册与 Resources 运行期分配同一公式；定义在分区
 * `vk_resources:di_tile`）。
 * @param renderExtent 渲染网格（宽/高各自下限 1）
 * @return active 规格字节数（恒 > 0）
 */
export vk::DeviceSize diTileLightBufferBytesFor(vk::Extent2D renderExtent);

/**
 * GPU 资源内核（main 启动流初始化层构造顺序第 4 站：AppContext→DeviceContext→Swapchain→
 * Resources→ShaderRegistry→Renderer，见 main_impl.cppm）：持有 VmaAllocatorRAII + 深度图/
 * view + 两个 descriptor heap（resource / sampler，VK_EXT_descriptor_heap）。
 * **内核不认识任何内容**（架构债务 1+2 重构）：
 * 构造期不创建任何内容资产——几何（gltf 模型 / proc_* 内存合成模型）、纹理、RT 采样槽全部由
 * 内容层（model_importer / texture_pool / ShaderRegistry）经
 * allocSlot 按用途段领取。已拆出的寄生职责各有服务（架构债务续账 2026-09-19）：
 * SceneData buffer → SceneDataService（scene_data）、共享 sampler + mip-gen 供给 →
 * SamplerLibrary（sampler_library）、env/IBL/sky sampler/EnvPrefilter →
 * Environment（environment）、AssetTable 实例 → main 装配层（架构债务续账 F）。
 * **成员生命周期规则**（AGENTS.md"重要成员生命周期规则"）：raii/GPU 对象
 *（depthImage / depthImageView / descriptorHeap / samplerHeap）必须经成员初始化
 * 列表初始化，绝不在函数体内初始化；成员声明顺序 = 初始化依赖顺序（三个引用 →
 * allocator → depthImage → depthImageView → descriptorHeap / samplerHeap →
 * slot 分配段）。长生命周期 GPU 资源不得声明在 main() 局部块内——块尾析构 =
 * 第 0 帧起 GPU 采样已释放 VA（UAF 教训，见 git:docs/archive/heap_texture_research.md §12）。
 */
/** D 批（债-35 ②）上一帧历史 buffer 的两枚 storage 描述符槽：palette = binding 60 / 矩阵 = 61。 */
export struct VelocityHistorySlots {
	uint32_t paletteSlot;
	uint32_t matrixSlot;
};

/** Vulkan 资源内核：allocator / 两座 descriptor heap / 深度图 / 各独立存储 buffer 的持有者。
 *  生命周期所有权在本类（长寿命 GPU 资源不得是 main() 局部量）。 */
export class Resources {
   public:
	/** RTGI 网格纹理数（= SH9 系数数，每系数一枚 RGBA32F 3D 图；与 RtgiBake 的
	 *  kGridPlaneCount 同值——两侧都从 SH9 系数数来，注释里点名而非再引一个常量）。 */
	static constexpr uint32_t kRtgiGridImageCount = 9;
	/** RTGI 网格槽"未领取"哨兵（同 kNoDepthSampleSlot 惯例）。 */
	static constexpr uint32_t kNoRtgiGridSlot = 0xFFFFFFFFu;
	/**
	 * 构建资源层（全部逻辑在成员初始化列表，按成员声明序）：vkInstance → vkDevice →
	 * vkSwapchain → allocator（VMA，BDA flag）→ depthImage（createDepthImage，extent =
	 * swapchain）→ depthImageView → descriptorHeap（createDescriptorHeap）→
	 * samplerHeap（createSamplerHeap）→
	 * slot 分配段（geometry / texture / runtime 三段游标）。
	 * heap 容量与场景内容解耦（E1.3，批次 3）：按用途段固定容量，不按内容精确预分配。
	 * 用户槽位布局（相对 reserved range 起点）：
	 *   [0, kGeometrySlotCapacity)                    几何段（内建几何顶点/索引 + 模型拼接
	 *                                                 顶点块；基址契约见 AssetTable::expectedGeometrySlot）
	 *   [kGeometrySlotCapacity, +kTextureSlotCapacity) 纹理段（首槽 = 白 1×1 特例，契约断言）
	 *   [kGeometrySlotCapacity + kTextureSlotCapacity, +kRuntimeSlotCapacity) 运行时段
	 *                                                 （scene data / RT 采样槽 / mip-gen / env-prefilter / cull）
	 *   运行时扩容 = 重建 heap + 重写全部描述符
	 * @param vkInstance 实例层（allocator 创建依赖其 raii Instance）
	 * @param vkDevice 设备层（heap 属性查询 / 描述符写入 / 深度图创建）
	 * @param vkSwapchain 交换链层（深度图 extent）
	 * @note createDescriptorHeap / createSamplerHeap 失败经 .value() 抛出（启动期一次性路径）
	 */
	Resources(Knodax::AppContext& vkInstance, Knodax::DeviceContext& vkDevice, Knodax::Swapchain& vkSwapchain);

	/** @return 深度图 const 引用（VmaImage，eD32Sfloat，extent = 交换链 extent）；
	 * Renderer 作 depth 附件渲染目标。 */
	const Knodax::VmaImage& getDepthImage() const { return depthImage; }
	/** @return 深度图 view const 引用（raii ImageView，eDepth aspect）；Renderer 绑定
	 * depth 附件用。 */
	const vk::raii::ImageView& getDepthImageView() const { return depthImageView; }

	/**
	 * 重建深度图 + view（**渲染** extent 变化后旧深度图不可复用）：先 device waitIdle
	 *（双帧在飞下旧深度图可能仍被另一帧命令引用），再按新 extent 重建 depthImage 并
	 * 同步重建 depthImageView。
	 * @param extent 新的**渲染** extent（= `Swapchain::getRenderExtent()`，批 14.3 起不再
	 *   等于交换链 extent；传交换链 extent 会让深度图与颜色附件网格不一致）
	 * @return expected<void, Error>；Error = VMA 图像创建失败（createDepthImage 透传）
	 * @note 调用方：resizeSystem（ecs:frame_input，窗口 resize 且 swapchain.recreate 返回
	 *   true 后）/ Renderer::recreateSwapchainAndDepth（acquire/present OUT_OF_DATE）
	 */
	[[nodiscard]] std::expected<void, Error> recreateDepthImage(vk::Extent2D extent) {
		vkDevice.getDevice().waitIdle();

		auto result = createDepthImage(allocator, extent);
		if (!result) return std::unexpected(std::move(result).error());
		depthImage = std::move(*result);
		depthImageView = vk::raii::ImageView(vkDevice.getDevice(), buildDepthView(*depthImage));
		if (depthSampleSlot != kNoDepthSampleSlot) {  // SSAO 槽已领（startup 早于首次 resize）
			// 换图后必须重写同槽描述符；写失败出声（否则槽里仍指已析构的旧图 ⟹ 深度采样脏值）
			if (auto w = writeDepthSampleDescriptor(); !w)
				return std::unexpected(std::move(w).error());
		}
		return {};
	}

	/**
	 * 深度图采样描述符槽：把 depthImageView 以
	 * SAMPLED_IMAGE（eDepth aspect）写进 resource heap 的 Runtime 段槽，供 RTAO /
	 * 接触阴影 / 速度场等读深度重建世界坐标。**幂等**（二次调用返回同槽号），槽号终身有效——resize 换图
	 * 时由 recreateDepthImage 重写描述符，已 bake 进管线条目的 binding 不失效。
	 * @return 槽号；Error = 槽段耗尽 / 描述符地址解析失败
	 */
	[[nodiscard]] std::expected<uint32_t, Error> ensureDepthSampleSlot() {
		if (depthSampleSlot != kNoDepthSampleSlot)
			return depthSampleSlot;
		auto slot = allocSlotPersistent(Knodax::SlotSegment::Runtime, "depth.sample");
		if (!slot)
			return std::unexpected(std::move(slot).error());
		depthSampleSlot = *slot;
		// 描述符写失败 = 本槽无效 ⟹ 出声并把错误交回调用方（原先这里先自己查一次
		// getSlotCpuAddress、再调一个吞错的 void 函数 = 同一个失败两套判据，且写侧那套不响）
		if (auto w = writeDepthSampleDescriptor(); !w)
			return std::unexpected(std::move(w).error());
		return depthSampleSlot;
	}

	/**
	 * IZB 四描述符槽（批 11.3-1d 后半）：head/nodes/primed/mask 的 Runtime 段槽号。
	 * **只发号不写描述符**（内容 = IzbShadow 的 buffer，随 extent 重建换 BDA 重写同槽）
	 * ——槽号必须终身稳定：管线条目（addIzbMaskEntry）启动期 bake 槽号，早于且晚于
	 * 任意次 IzbShadow 重建。幂等。
	 * @return 四槽号；Error = 槽段耗尽（定义在 vk_resources:impl）
	 */
	[[nodiscard]] std::expected<IzbSlots, Error> ensureIzbSlots();

	/**
	 * EVSSM 矩图采样槽号（批 11.6d-2，ensureIzbSlots 同盘：只发号不写描述符——
	 * 内容 = EvssmShadow 的矩图，其构造时以真 view 覆写同槽；重建换图重写同槽）。
	 * 槽号终身稳定（管线条目 binding 15 启动期 bake）。幂等。
	 * 门关 = 槽存在但 variant SPV 不声明 binding 15 = 批 M 过滤不烘（binding 4/5 先例）。
	 * @return 槽号；Error = 槽段耗尽
	 */
	[[nodiscard]] std::expected<uint32_t, Error> ensureEvssmSampleSlot() {
		if (evssmSampleSlot != kNoEvssmSampleSlot)
			return evssmSampleSlot;
		auto slot = allocSlotPersistent(Knodax::SlotSegment::Runtime, "evssm.moments");
		if (!slot)
			return std::unexpected(std::move(slot).error());
		evssmSampleSlot = *slot;
		// fallback 描述符（izbMaskFallback 同思路，批 11.3-1e）：-DEVSSM_SOFT 变体
		// **静态**声明 binding 15（VVL 静态活性），而 EvssmShadow 仅在门开 + deferred +
		// shadow pass 时构造——forward 等配置组合下槽也必须有效。
		// ⚠️ fallback 内容 = **far 面最大矩 (e^c, e^2c, −e^−c, e^−2c)**，不是零！
		// 「无遮挡 = 全亮」的数学身份就是最大矩：receiver pw ≤ e^c 恒成立 → Chebyshev
		// 快路（depth ≤ moments.x）命中 → 受光量 1。零矩是反方向（m0=0 → d=pw>0
		// 处处成立 → 恒暗），forward 门开实测 176821 px **变暗**坐实（2026-10-02；
		// 本注释初版写「零矩=全亮」是错的）。矩值由 kEvssmExponent（本文件顶部，
		// 唯一权威源）现场推导，无字面量。
		if (!evssmFallback) {
			vk::ImageCreateInfo fi{};
			fi.imageType = vk::ImageType::e2D;
			fi.format = vk::Format::eR16G16B16A16Sfloat;
			fi.extent = vk::Extent3D(1, 1, 1);
			fi.mipLevels = 1;
			fi.arrayLayers = 1;
			fi.samples = vk::SampleCountFlagBits::e1;
			fi.tiling = vk::ImageTiling::eOptimal;
			fi.usage = vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eTransferDst;
			fi.sharingMode = vk::SharingMode::eExclusive;
			VmaAllocationCreateInfo fa{};
			fa.usage = VMA_MEMORY_USAGE_AUTO;
			auto img = allocator.createImage(fi, fa, nullptr, "resources/evssm_fallback");
			if (!img)
				return std::unexpected(std::move(img).error());
			evssmFallback = std::move(*img);
			// 一次性：UNDEFINED→GENERAL + clear **far 面最大矩** + 保持 GENERAL
			// （descriptor 声明 GENERAL，采样 GENERAL 合法——与 EvssmShadow 矩图同布局策略）
			const float zFar = std::exp(kEvssmExponent);  // e^c ≈ 244.69
			auto cmdBufs = vkDevice.getDevice().allocateCommandBuffers(
				{*vkDevice.getGraphicsCommandPool(), vk::CommandBufferLevel::ePrimary, 1});
			auto& cmd = cmdBufs[0];
			cmd.begin({});
			vk::ImageMemoryBarrier2 toGeneral{};
			toGeneral.srcStageMask = vk::PipelineStageFlagBits2::eTopOfPipe;
			toGeneral.dstStageMask = vk::PipelineStageFlagBits2::eTransfer;
			toGeneral.dstAccessMask = vk::AccessFlagBits2::eTransferWrite;
			toGeneral.oldLayout = vk::ImageLayout::eUndefined;
			toGeneral.newLayout = vk::ImageLayout::eGeneral;
			toGeneral.image = evssmFallback->image;
			toGeneral.subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
			vk::DependencyInfo dep{};
			dep.setImageMemoryBarriers(toGeneral);
			cmd.pipelineBarrier2(dep);
			cmd.clearColorImage(evssmFallback->image, vk::ImageLayout::eGeneral,
				vk::ClearColorValue(zFar, zFar * zFar, -1.0f / zFar, 1.0f / (zFar * zFar)),
				vk::ImageSubresourceRange{vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1});
			cmd.end();
			vk::raii::Fence fence(vkDevice.getDevice(), vk::FenceCreateInfo{});
			const VkCommandBuffer raw = *cmd;
			VkSubmitInfo si{};
			si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
			si.commandBufferCount = 1;
			si.pCommandBuffers = &raw;
			if (::vkQueueSubmit(vkDevice.getGraphicsQueue(), 1, &si, *fence) != VK_SUCCESS)
				return std::unexpected(Error{ErrorCode::VulkanError, "EVSSM fallback 提交失败"});
			if (vkDevice.getDevice().waitForFences(std::array<vk::Fence, 1>{*fence}, true, UINT64_MAX)
				!= vk::Result::eSuccess)
				return std::unexpected(Error{ErrorCode::VulkanError, "EVSSM fallback fence 超时"});
			// 描述符：链住局部量（与改动前逐字同形——原先也是本块内的局部 viewCreate/imgDesc/
			// resDesc，出块即析构）。⚠ 本仓别处（depthSample / directGt / rtgiGrid）都把同类链
			// 升成成员，理由是 spec 允许驱动延迟解释；本块要不要跟着升**不在本次范围**（那会改动
			// 既有语义），需要时按那三处的先例单独处理。
			ImageDescChain chain;
			if (auto w = writeImageDescriptorToHeap(vkDevice.getDevice(), descriptorHeap, chain,
					evssmSampleSlot, evssmFallback->image, vk::Format::eR16G16B16A16Sfloat,
					vk::ImageViewType::e2D, 0, 1, 0, 1, vk::ImageAspectFlagBits::eColor,
					vk::DescriptorType::eSampledImage, vk::ImageLayout::eGeneral); !w)
				return std::unexpected(std::move(w).error());
		}
		return evssmSampleSlot;
	}

	/**
	 * 点光 EVSSM 矩图采样槽号（I2 Phase 3b）。与 `ensureEvssmSampleSlot` 同契约（幂等、
	 * 只发号不写描述符、槽号终身稳定），但**是另一枚槽**：点光矩链与方向光矩链各自独立
	 * 构造（`point_shadows` 与 `shadow.mode` 正交），共用一槽时一方的矩图会覆写另一方的
	 * 描述符。内容 = `PointEvssmShadow` 的矩图，构造时以真 view 覆写；门关 = fallback
	 * 1×1 far 最大矩图。定义在分区 `vk_resources:point_evssm`。
	 * @return 槽号；Error = 槽段耗尽 / 描述符地址解析失败
	 */
	[[nodiscard]] std::expected<uint32_t, Error> ensurePointEvssmSampleSlot();

	/**
	 * FSR 输出图的采样堆槽号（Phase 14 批 14.5 第二批）。
	 *
	 * 与 `ensureEvssmSampleSlot` 同族：**只发号不写描述符**——内容 = `FsrUpscaler` 的私有
	 * 输出图，由它构造时以真 view 覆写同槽（渲染网格变化重建后重写同槽）。
	 *
	 * 与 EVSSM 那条的**关键差别 = 不写 fallback 描述符**：EVSSM 的 binding 15 在 SPV 里是
	 * **静态**声明的（任何配置组合下都必须有效），而本槽是**启动期烘进 tonemap 管线条目**
	 * 的色输入槽号——装配层只在全部前置都已核实（门开 + velocity 进图 + shader16 + 三个
	 * 输入附件都在图里）时才烘它，所以「槽已烘进条目却无人写描述符」这个形态被装配层
	 * 挡死，不需要 fallback 兜底（`FsrUpscaler` 因此改在 Renderer 构造期建，不留窗口）。
	 *
	 * 幂等。@return 槽号；Error = 槽段耗尽
	 */
	[[nodiscard]] std::expected<uint32_t, Error> ensureFsrSampleSlot() {
		if (fsrSampleSlot != kNoFsrSampleSlot)
			return fsrSampleSlot;
		auto slot = allocSlotPersistent(Knodax::SlotSegment::Runtime, "fsr.output");
		if (!slot)
			return std::unexpected(std::move(slot).error());
		fsrSampleSlot = *slot;
		return fsrSampleSlot;
	}

	/**
	 * RTGI 探针网格的 9 枚 3D 纹理采样槽（light.frag binding 36..44）。
	 *
	 * 槽号必须**先于管线条目烘焙**存在（light 条目在 assembleBackEnd 建，晚于烘焙），
	 * 而真图由 `RtgiBake::run` 烘完才产出 ⟹ 两段式：本函数只发号 + 写 1×1×1 零占位图，
	 * `installRtgiGridImages` 烘完后以真图覆写**同一批槽**（槽号终身稳定，已烘 mapping 不失效）。
	 * 烘焙没跑/失败 = 永远停在占位图；shader 侧 `RtgiParamsBlock::grid.x = 0`
	 * 直接跳过采样，所以占位图内容不参与任何像素（布局仍须合法 = 本函数给的一次性转换）。
	 * 幂等：二次调用返回既有槽号。
	 * @return 9 枚槽号（顺序 = SH 系数序）；Error = 槽段耗尽 / 分配或描述符写入失败
	 */
	[[nodiscard]] std::expected<std::array<uint32_t, kRtgiGridImageCount>, Error>
	ensureRtgiGridSlots();

	/**
	 * 把烘焙产出的 9 枚 3D 图装进 `ensureRtgiGridSlots` 的槽（启动期一次性）。
	 * 只改描述符指向的 image/extent，不换槽号；`images` 必须已处于 ShaderReadOnlyOptimal
	 * （`RtgiBake::copyPlanesToImages` 的收尾布局）。
	 * @param images 9 枚图（顺序 = SH 系数序）
	 * @param extent 三维格点数（= resX/resY/resZ）
	 * @return void；Error = 槽尚未领取（先调 ensure）/ 地址解析失败
	 */
	[[nodiscard]] std::expected<void, Error> installRtgiGridImages(
		std::span<const vk::Image> images, vk::Extent3D extent);

	/**
	 * RTGI 自发光烘焙的 9 枚 3D 纹理采样槽（light/transparent binding 64..72；门
	 * `rtgi.emissive_bake`）。两段式同 ensureRtgiGridSlots：先发号 + 1×1×1 零占位；
	 * 门关 / 烘焙失败永远停在占位，shader 侧 `reservedGi0.x = 0` 不采样。
	 */
	[[nodiscard]] std::expected<std::array<uint32_t, kRtgiGridImageCount>, Error>
	ensureRtgiEmissiveGridSlots();

	/**
	 * 把自发光烘焙产出的 9 枚 3D 图（已布局为 ShaderReadOnlyOptimal）装入自发光网格槽；
	 * 图像所有权移入 Resources（描述符 view 必须活得比烘焙临时对象长）。
	 */
	[[nodiscard]] std::expected<void, Error> installRtgiEmissiveGridImages(
		std::vector<VmaImage>&& images, vk::Extent3D extent);

	/**
	 * 统一场景辐亮度场（C2c）5 枚槽（binding 75..79）的装配期占位：atlas(cube array 1×1×6) /
	 * sampler(CLAMP LINEAR, maxLod=20) / header+probe 零占位 storage buffer / 回退计数 16B 零
	 * buffer。幂等；槽号终身稳定，installSceneRadianceField 覆写同槽。定义在分区
	 * `vk_resources:scene_field`。
	 */
	[[nodiscard]] std::expected<SceneRadianceFieldSlots, Error> ensureSceneRadianceFieldSlots();
	/** 把烘焙产物装进同一批槽（启动期一次性，二次调用拒）：atlas eCubeArray SRO + header/probes storage。 */
	[[nodiscard]] std::expected<void, Error> installSceneRadianceField(
		const SceneRadianceFieldInstall& install);

	/**
	 * RTGI **表面探针消费端**（阶段 3）的四枚 storage-buffer 槽（binding 48..51：探针记录 /
	 * 哈希格扁平表 / 格参数 / 回退计数）。两段式照 `ensureRtgiGridSlots`（槽号必须先于管线
	 * 条目烘焙存在，真 buffer 启动期后段才有）：本函数只发号 + 写 fallback 描述符（16B 零
	 * buffer，四槽同底 —— binding 在 SPV 里恒声明 = VVL 静态活性恒绑定，门关 = shader 按
	 * `surfaceParams.x = 0` 一次读都不发，零 buffer 内容不参与任何像素）。
	 * 幂等：二次调用返回既有槽号。定义在分区 `vk_resources:rtgi_surface`（缝 → 该文件头）。
	 * @return 4 枚槽号（顺序 = 记录/格/参数/计数）；Error = 槽段耗尽 / 分配或描述符写入失败
	 */
	[[nodiscard]] std::expected<std::array<uint32_t, 4>, Error> ensureRtgiSurfaceSlots();

	/**
	 * 把建好的表面探针查找结构装进 `ensureRtgiSurfaceSlots` 的槽（启动期一次性，门开路径）。
	 * 分配 3 块 host-mapped 输入 buffer（records/cells/meta，CPU 写 shader 读）+ 1 块
	 * GPU→host 计数 buffer（创建期归零；fragment 原子加，退出收口 `reportRtgiSurfaceFallback`
	 * 读常驻映射打印），以真 buffer 覆写**同一批槽**。二次调用 = 拒（启动期一次性契约，
	 * 换表请重启——描述符指向旧 buffer 而旧 buffer 已毁 = 悬空 VA 的形态直接堵死）。
	 * 🔴 入参取**三段字节**而不是 `SurfaceConsumeLookup`：那个类型住 rtgi_surface_consume
	 * （kdxgfx，import 链上有 vk_resources），本类反向 import 它 = 模块环；三段签名吃的是
	 * kdxbase 的生成物类型（布局唯一真相源），字节数全走 sizeof（不抄数）。
	 * @param records 探针记录（下标 = 阶段 1 内存表下标）
	 * @param cells   哈希格扁平表（cellCount × cellStride 槽）
	 * @param meta    格参数（单条）
	 * @return void；Error = 槽未领取 / 已装过 / 分配或描述符写入失败
	 */
	[[nodiscard]] std::expected<void, Error> installRtgiSurfaceBuffers(
		std::span<const RtgiSurfaceProbeRecord> records,
		std::span<const RtgiSurfaceCellEntry> cells, const RtgiSurfaceGridMeta& meta);

	/**
	 * ReSTIR DI 的**独立灯 buffer** 槽（Stage 2，`docs/restir_di_plan.md`）。门 `rtgi.di` 开时
	 * 领取；门关 = 本函数根本不调 ⟹ **零分配、零槽、零 descriptor 写**（构造性保证，同 denoise 门关）。
	 *
	 * 内容是 `StructuredBuffer<GpuLight>`（P2-I I1：容量 `capacity` 由调用方按场景灯数运行期
	 * 给出，不再有固定 16 槽），字段与前向 `lightArray` **同一个反射契约**
	 * （direction/position/color/params），但它是**独立 buffer**。
	 *
	 * 幂等：已有容量足够时返回既有槽号；不足时 waitIdle 后重分配并重写同槽描述符（槽号终身
	 * 稳定，mapping 烘后不换槽）。分配 + 槽 + 描述符 + 清零在分区 `vk_resources:di_lights`
	 * 一次完成；消费者 = DI initial/temporal/spatial/final 与 `light.frag` binding 57。
	 * @return 槽号；Error = 槽段耗尽 / buffer 分配或描述符写入失败
	 */
	[[nodiscard]] std::expected<uint32_t, Error> ensureDiLightSlot(uint32_t capacity);

	/**
	 * 把本帧的 DI 灯表写进**调用方的 staging**（每帧槽一份，门开路径每帧调用）。
	 * 先清零整个 capacity 槽再写 `count` 项；`count > capacity` / `> lights.size()` = 显式
	 * Error（**不静默截断**）。消费者（Stage 3）按 buffer 尺寸取 maxLights；本 buffer 只装灯。
	 *
	 * 🔴 **不写 device buffer**：DI 灯 buffer 是单份、上一帧的 DI pass 可能还在读，
	 * host 直写它就是跨帧竞争（`docs/在飞帧_plan.md` §1）。真正的写入走
	 * `recordDiLightCopy`，落在本帧 GPU 时间线上。
	 * @param lights 本帧灯数组（`FrameDrawList::diLightArray`）
	 * @param count  有效灯数（`FrameDrawList::diLightCount`，≤ diLightCapacity）
	 * @param staging 本帧槽的 host-visible staging（大小 ≥ `diLightBytes()`；由帧层分配）
	 * @return void；Error = 槽/buffer 尚未创建（= 门关却调用，装配错）或超容量
	 */
	[[nodiscard]] std::expected<void, Error> updateDiLightBuffer(
		std::span<const GpuLight> lights, uint32_t count, Knodax::VmaBuffer& staging,
		const glm::dvec3& renderOrigin);

	/**
	 * 帧内把 staging 拷进 DI 灯 device buffer（前 barrier + `vkCmdCopyBuffer`）。
	 * 调用点 = `recordFixedDataPath`（pass 循环之前）；gate 关 / 槽未领取 = 返回 false、零命令。
	 * 🔴 copy 之后的写→读 barrier **不在这里**：P3b-BUF 起由图的 `RgPassPlan::bufferBarriers`
	 * 在首个 storageRead 读者前发射（图才知道那个 pass 是哪一个）。本条只留跨帧的 pre。
	 * @param cmd 主命令缓冲（录制期）
	 * @param staging 本帧槽 staging（`updateDiLightBuffer` 刚写过的那一份）
	 * @return true = 真发了命令（profiler 计数用）
	 */
	bool recordDiLightCopy(vk::raii::CommandBuffer& cmd, const Knodax::VmaBuffer& staging);

	/** @return DI 灯 buffer 的 storage 槽号（未领取 = 0xFFFFFFFF；Stage 3 烘 mapping 用）。 */
	[[nodiscard]] uint32_t diLightSlot() const { return diLightSlotValue; }
	/** @return DI 灯 buffer 的运行期容量（槽数；门关 = 0）。 */
	[[nodiscard]] uint32_t diLightCapacity() const { return diLightCapacityValue; }
	/** @return DI 灯 buffer 字节数（门关 = 0）。staging 分配 / 拷贝区间同源。 */
	[[nodiscard]] vk::DeviceSize diLightBytes() const { return diLightBufferBytes; }
	/**
	 * @return DI 灯 device buffer 的**当前**句柄；门关 / 未分配 = 空句柄（`VkBuffer{}`）。
	 * 消费者 = 装配层：分配成功后把它注册进 render_graph 的 buffer 句柄表（P3b-BUF：
	 * 图计划只存名字，执行器帧内按名解析）。句柄所有权仍在 Resources。
	 */
	[[nodiscard]] VkBuffer diLightBufferHandle() const;

	// ── VFX 粒子池的四枚持久槽（门 vfx.enabled；定义在分区 vk_resources:vfx）──
	/**
	 * 领取（幂等）VFX 粒子池四张 buffer 的 storage 描述符槽。
	 *
	 * 槽是**持久**的：buffer owner 是 `VfxParticlePool`（kdxgfx），它换 buffer 时重写同一槽
	 * descriptor ⟹ 已烘进 spawn/simulate/task/mesh shader object 的槽号终身稳定。
	 * 返回顺序 = `VfxPoolBuffer` 的下标（particles/spawn/emitters/lut）。
	 * @return 四枚槽号；Error = Runtime 段耗尽
	 */
	[[nodiscard]] std::expected<std::array<uint32_t,
		static_cast<size_t>(VfxPoolBuffer::count)>, Error> ensureVfxPoolSlots();

	// ── P2-I I1：前向灯数组（binding 24，运行期容量；定义在分区 vk_resources:lights）──
	/** 前向灯数组容量（槽数）由场景灯数决定；容量不足时重分配并重写同槽描述符（幂等）。 */
	[[nodiscard]] std::expected<uint32_t, Error> ensureForwardLightBuffer(uint32_t capacity);
	/** @return 前向灯 storage 槽号（未领取 = 0xFFFFFFFF；fillSceneRegionSlots 烘 mapping 用）。 */
	[[nodiscard]] uint32_t forwardLightSlot() const { return forwardLightSlotValue; }
	/** @return 前向灯数组容量（槽数；未领取 = 0）。 */
	[[nodiscard]] uint32_t forwardLightCapacity() const { return forwardLightCapacityValue; }
	/** @return 前向灯 buffer 字节数（= capacity × sizeof(GpuLight)；未领取 = 0）。 */
	[[nodiscard]] vk::DeviceSize forwardLightBytes() const { return forwardLightBufferBytes; }
	/**
	 * 把本帧前向灯表写进 staging（先清零 capacity 槽再写 count 项；超容量 = 显式 Error，
	 * 不静默截断）。device buffer 写入走 `recordForwardLightCopy`（跨帧写前/写后屏障内部发）。
	 * @param lights 本帧灯数组（`FrameDrawList::lightArray`）
	 * @param count  有效灯数（`FrameDrawList::lightCount`，≤ forwardLightCapacity）
	 * @param staging 本帧槽的 host-visible staging（大小 ≥ `forwardLightBytes()`）
	 */
	[[nodiscard]] std::expected<void, Error> updateForwardLightBuffer(
		std::span<const GpuLight> lights, uint32_t count, Knodax::VmaBuffer& staging);
	/** 帧内把前向灯 staging 拷进 device buffer（前屏障 + copy + 写后屏障）。
	 *  @return true = 真发了命令（未领取/空 staging = false、零命令） */
	bool recordForwardLightCopy(vk::raii::CommandBuffer& cmd, const Knodax::VmaBuffer& staging);

	// ── P2-I I1：点光可见度 storage buffer（binding 63；定义在分区 vk_resources:lights）──
	/**
	 * 确保可见度 buffer 按 (extent, lightCapacity, active) 规格分配/更新并领槽（幂等；
	 * 尺寸/active 变化时 waitIdle 后换 buffer 并重写同一槽描述符）。active=false 时只持有
	 * 16B 合法占位 buffer（点光阴影关 = 门关零大分配；shader 由 header words=0 精确旁路）。
	 * 每像素 uint 数 = ceil(max(1, lightCapacity)/4)，每 uint 打包 4 盏灯（8-bit/灯）。
	 */
	[[nodiscard]] std::expected<uint32_t, Error> ensurePointVisibilityBuffer(
		vk::Extent2D extent, uint32_t lightCapacity, bool active);
	/** 按当前已存规格刷新可见度 buffer 尺寸（resize 时由 Renderer 每帧 ensure 调；幂等）。 */
	[[nodiscard]] std::expected<void, Error> refreshPointVisibilityBuffer(vk::Extent2D extent);
	/** @return 可见度 storage 槽号（未领取 = 0xFFFFFFFF）。 */
	[[nodiscard]] uint32_t pointVisibilitySlot() const { return pointVisibilitySlotValue; }
	/** @return 图事实：点光可见度 buffer 是否处于 active 规格（false = shader words=0 旁路）。 */
	[[nodiscard]] bool pointVisibilityActive() const { return pointVisibilityActiveValue; }
	/** @return 可见度 buffer 的当前设备句柄（供极少数诊断/对账；空 = 未分配）。 */
	[[nodiscard]] VkBuffer pointVisibilityBufferHandle() const;

	// ── 光栅直接光 Tiled 光源剔除列表（binding 81；定义在分区 vk_resources:di_tile）──
	/**
	 * 确保 `di_tile_lights` storage buffer 按 (active, renderExtent) 规格分配/更新并领持久
	 * Runtime 槽（幂等；规格变化时 waitIdle 后换 buffer 并重写同一槽描述符）。
	 *  · active=false（`di.restir`）：只持 16B 全零占位（`buf[0] == 0` ⟹ `diTileListActive()`
	 *    精确返回 false，shader 走原全灯循环）；`diTileLightActive()` 精确反映当前档；
	 *  · active=true（`di.raster`）：`diTileBufferWordCount(width, height) × sizeof(DiTileWord)`
	 *    设备本地 storage buffer，创建期清零防首帧前杂值。
	 * 槽号终身稳定（`di_tile_cull` / `light` / `transparent` 的 binding 81 烘 mapping 依赖）。
	 * @param active       是否处于真实 tiled 剔除档（false = 16B 全零占位）
	 * @param renderExtent 当前渲染网格（tile 网格与 buffer 字数的尺寸来源）
	 * @return 持久 Runtime 槽号；Error = 槽段耗尽 / buffer 分配或清零/提交失败 / 描述符写失败
	 */
	[[nodiscard]] std::expected<uint32_t, Error> ensureDiTileLightBuffer(
		bool active, vk::Extent2D renderExtent);
	/** 按当前已存 active 规格刷新 `di_tile_lights` 尺寸（resize 时由 Renderer 每帧 ensure 调；幂等）。 */
	[[nodiscard]] std::expected<void, Error> refreshDiTileLightBuffer(vk::Extent2D renderExtent);
	/** @return `di_tile_lights` 的 storage 槽号（未领取 = 0xFFFFFFFF；binding 81 烘 mapping 用）。 */
	[[nodiscard]] uint32_t diTileLightSlot() const { return diTileLightSlotValue; }
	/** @return `di_tile_lights` 当前设备句柄（未创建 = 空；供 offgraph_sync buffer 边与诊断）。 */
	[[nodiscard]] vk::Buffer diTileLightBuffer() const;
	/** @return 当前是否处于 active 规格（false = 占位 buffer，shader `diTileListActive()` 为 false）。 */
	[[nodiscard]] bool diTileLightActive() const { return diTileLightActiveValue; }

	// ── 静态点光八面体阴影图集（docs/raster_di_plan.md 阶段 2 批 2B；binding 82/83/84；
	//    定义在分区 vk_resources:static_point_shadow）──
	/**
	 * 确保静态点光阴影三槽已发放并写合法占位（1×1×1 eR16Unorm 值 1.0 图 + eNearest/
	 * eClampToEdge sampler + 1 项 {layer=-1} 元数据 buffer）。幂等；槽号终身稳定，
	 * `installStaticPointShadowAtlas` 原地覆写同槽（已烘 mapping 不失效）。
	 * 装配早期（管线构建前）调用：`di.restir` / 无静态点光时零烘焙、shader 采样恒 1.0 旁路。
	 * @return void；Error = 槽段耗尽 / 分配 / 布局转换 / 描述符写入失败
	 */
	[[nodiscard]] std::expected<void, Error> ensureStaticPointShadowFallback();

	/**
	 * 用烘焙/缓存结果替换占位：创建 Texture2DArray(eR16Unorm, atlasRes×atlasRes×layerCount)
	 * + staging 上传 + ShaderReadOnlyOptimal 布局；上传 meta storage buffer（空时保底 1 项
	 * {layer=-1}）并原地重写 82/84 描述符（不换槽号）。
	 * 模板参数 T = 元数据元素（生产用反射生成物 StaticPointShadowEntry，16B；模板化避免本
	 * 接口单元 import 生成物模块，守 vkresources.cppm 的 import 闭包预算）。
	 * @param atlasRes   单层分辨率（偶数；texels 字符主序 × layerCount）
	 * @param layerCount 图集层数
	 * @param texels     layerCount × atlasRes² 个 uint16 归一化深度（层主序）
	 * @param meta       按前向灯下标排布的元数据元素（16B 元素；空 = 保底 {layer=-1}）
	 * @return void；Error = 槽未领取 / 参数不符 / 分配 / 上传 / 描述符写入失败
	 */
	template <typename T>
	[[nodiscard]] std::expected<void, Error> installStaticPointShadowAtlas(uint32_t atlasRes,
		uint32_t layerCount, std::span<const uint16_t> texels, std::span<const T> meta) {
		static_assert(sizeof(T) == 16u,
			"静态点光元数据元素必须与 GPU StaticPointShadowEntry 同为 16B");
		return installStaticPointShadowAtlasBytes(atlasRes, layerCount, texels,
			std::span<const std::byte>(reinterpret_cast<const std::byte*>(meta.data()),
				meta.size() * sizeof(T)), meta.size());
	}
	/** @return 静态点光阴影图集（binding 82）槽号（未领取 = 0xFFFFFFFF）。 */
	[[nodiscard]] uint32_t staticPointShadowAtlasSlot() const {
		return staticPointShadowAtlasSlotValue;
	}
	/** @return 静态点光阴影 sampler（binding 83）槽号（未领取 = 0xFFFFFFFF）。 */
	[[nodiscard]] uint32_t staticPointShadowSamplerSlot() const {
		return staticPointShadowSamplerSlotValue;
	}
	/** @return 静态点光阴影元数据（binding 84）槽号（未领取 = 0xFFFFFFFF）。 */
	[[nodiscard]] uint32_t staticPointShadowMetaSlot() const {
		return staticPointShadowMetaSlotValue;
	}

	// ── D 批（债-35 ②）上一帧动画历史 buffer（门 velocity.object_motion；定义在分区
	//    vk_resources:velocity_history，同 di_lights 形态）──
	/**
	 * 领取上一帧调色板/对象矩阵 buffer + 两枚描述符槽（幂等）。门关 = 装配层根本不调 ⟹
	 * 零分配、零槽、零命令（构造性保证，同 ensureDiLightSlot）。
	 */
	[[nodiscard]] std::expected<VelocityHistorySlots, Error> ensureVelocityHistorySlots();
	/** 帧内把本帧槽 staging 拷进历史 buffer（前 barrier + vkCmdCopyBuffer + 后 barrier）。
	 *  门关 / 未领取 = 返回 false、零命令。调用点 = recordFixedDataPath。 */
	bool recordVelocityHistoryCopy(vk::raii::CommandBuffer& cmd, const Knodax::VmaBuffer& staging);
	/** 历史 buffer 字节数（门关 = 0）；staging 分配 / 拷贝区间同源。 */
	[[nodiscard]] vk::DeviceSize velocityHistoryBytes() const {
		return velocityPaletteSlotValue == kNoVelocityHistorySlot ? 0 : kVelocityHistoryBytes;
	}

	/**
	 * 上一帧 DI 灯**身份** hash（每次 `updateDiLightBuffer` 用 `diLightIdentityHash` 重算）。
	 *
	 * 用途 = `RtgiDiTemporal` 判"灯集合/顺序变了"：本仓的 reservoir 存灯**索引**、没有
	 * 灯索引翻译表（规格 §9 第 13 行）⟹ 身份一变旧索引可能指到别的灯，兜底是丢
	 * 一帧历史。**身份 = count + color + range + type**，不含 position/direction（见
	 * `diLightIdentityHash` 的注释：render-origin snap 不该误触发）。
	 *
	 * @return 0 = 还没有任何一次写入（门关 / 首帧前）；调用点把它当"没有上一帧"而不是"内容变了"。
	 */
	[[nodiscard]] uint32_t diLightContentHash() const { return diLightContentHashValue; }

	/**
	 * 本帧的灯**位置**相对上一帧位移是否超过阈值（`updateDiLightBuffer` 每次现算）。
	 *
	 * 与 `diLightContentHash` 分开的原因：那个 hash 刻意只认身份（颜色/范围/类型），
	 * 位置不进它——灯集合没变、只是灯挪了，索引仍然指着同一盏灯。但 DI 的 reservoir 里存的是
	 * **上一帧那盏灯位置上选出的样本**，灯挪了之后这份历史就不是"同一个光照"的历史了。
	 * 2026-11-23 实测：移动点光下 DI 亮区 p95 稳定少 3.1%（186.6 vs 静止 192.6），
	 * 而 `historyValid` 只吃身份 hash ⟹ 灯位变化从不触发重置。
	 * 这里给一条**只为"历史还算不算数"服务**的独立判据，不改变身份语义。
	 */
	[[nodiscard]] bool diLightsMoved() const { return diLightsMovedValue; }

	/**
	 * 灯位位移的**置信权重**（1 = 完全信历史，0 = 历史作废；`updateDiLightBuffer` 每帧现算）。
	 *
	 * 为什么不是布尔：灯一挪就整段作废 = 只有蜗牛爬的灯能享受时域复用（实测 1 mm 阈值下
	 * 0.1× 与 1.9× 都触发）。为什么不是"缩窗长"：实测把 `maxHistoryLength` 按位移缩到 3 帧
	 * 完全无效——缺口不是"历史太长"，而是"混用了在别的 target 下选出的样本"
	 * （→ docs/在飞帧_plan.md §3.3.6b）。所以按位移直接缩放**合并前的历史 M**，连续衰减。
	 */
	[[nodiscard]] float diLightHistoryWeight() const;

	/**
	 * 🔴 **debug-only**（门 `rtgi.direct_gt`）：direct-GT 屏幕纹理（RGBA32F，**渲染** extent）
	 * + 采样堆槽（light.frag binding 47）。形态照 ensureAoSlot / ensureSceneHdrSlot
	 * （ensure + heapSlot + 回显行），两段式照 ensureRtgiGridSlots（本函数建的图**立即**
	 * 转 ShaderReadOnlyOptimal + 清黑——描述符声明的就是这个布局，而 light pass 每帧都绑
	 * 这个槽，门关时也必须处于合法布局）。
	 *
	 * 🔴 **门关也必须在 addLightEntry 之前调用**：binding 47 在 light.frag SPV 里恒声明
	 * （VVL 静态活性 = 恒绑定），槽号一经烘进管线条目终身稳定。内容只由
	 * `copyToDirectGtImage`（`/gt-direct` 帧边界）更新；没更新过 = 全黑（门开时 GI 项 = 0，
	 * 阳性锚点靠它）。extent 漂移（resize）= waitIdle 后重建同槽重清黑——已烘 mapping 不失效。
	 * 幂等：同 extent 二次调用返回既有槽号。
	 * @param extent 当前**渲染** extent（= `Swapchain::getRenderExtent()`，与 G-buffer 同网格）
	 * @return 槽号；Error = 槽段耗尽 / 分配 / 布局转换提交 / 描述符写入失败
	 */
	[[nodiscard]] std::expected<uint32_t, Error> ensureDirectGtSlot(vk::Extent2D extent);

	/**
	 * direct-GT 屏幕纹理句柄（`ensureDirectGtSlot` 未跑 = 空句柄）。
	 * @return 只读查询（`RtGtPixel::installDirectGt` 据此判「有没有消费者」）
	 */
	[[nodiscard]] vk::Image directGtImage() const {
		return directGtTexture ? static_cast<vk::Image>(directGtTexture->image) : vk::Image{};
	}

	/**
	 * 把逐像素 direct 的 out buffer（**4 float/像素** RGBA32F 块布局、像素主序 top-down）拷进
	 * direct-GT 纹理（`/gt-direct` 成功后的帧边界，渲染线程；自录命令缓冲 + submit+wait，
	 * 布局 SRO→TD→copy→SRO barrier 齐全）。
	 * @param src 源 buffer（usage 须含 eTransferSrc）
	 * @param pixelCount 源像素数（必须 == 纹理 width*height——尺寸不符 = 两份不是同一次采集，
	 *                   出声拒拷，不许静默拷子集）
	 * @return void；Error = 纹理未创建 / 尺寸不符 / 提交失败
	 */
	[[nodiscard]] std::expected<void, Error> copyToDirectGtImage(const Knodax::VmaBuffer& src,
		uint32_t pixelCount);

	/** @return resource heap const 引用（VmaDescriptorHeap：BDA buffer 视为连续描述符槽
	 * 数组，步长 = max(buffer, image) descriptorSize 运行时查询）；Renderer 每帧绑定，
	 * 内容层经 allocSlot + getSlotCpuAddress 写描述符。 */
	const Knodax::VmaDescriptorHeap& getDescriptorHeap() const { return descriptorHeap; }
	/** @return sampler heap const 引用（OpTypeSampler 独立 heap，Renderer 每帧经
	 * vkCmdBindSamplerHeapEXT 绑定）；共享 sampler（SamplerLibrary）/ sky sampler
	 *（Environment）槽位在其中。 */
	const Knodax::VmaDescriptorHeap& getSamplerHeap() const { return samplerHeap; }
	/**
	 * compute 访问日志（B2-2：hazard 派生 + 与 `offgraph_sync` 的 hazard 表对账的账本）。
	 *
	 * 挂在 `Resources` 的理由 = 它本来就持有那座 descriptor heap，而 hazard 的**资源身份就是
	 * 槽号**（「哪个槽被哪个 dispatch 碰过」是它的话题）；7 处 `makeMappedCompute` 调用点分属
	 * 四个模块，但都持有同一个 `Resources` ⟹ 跨模块的那条 hazard（cull 写 → fanout 读）才
	 * 看得见。换宿主（DeviceContext）也能跑，但那会把「heap 的账」挂到「设备的账」上。
	 *
	 * 🔴 只在 shader object 创建期由工厂追加；无每帧路径、无清空口（有清空口 = 允许每帧重算，
	 * 那是本刀明确不要的形态）。
	 * @return 日志本体（可写——工厂要 add）
	 */
	Knodax::ComputeAccessLog& computeAccessLog() { return accessLog; }
	/** @return VMA 分配器 const 引用（const 重载，与下方非 const 重载同一对象）；
	 * 创建 GPU 资源走非 const 重载。 */
	const Knodax::VmaAllocatorRAII& getAllocator() const { return allocator; }
	/**
	 * 显存账（批 9.5 观测面）：把"谁吃了多少显存"打成**可回归的启动日志**，而不是散在
	 * 四份文档注释里的预算数字（EVSSM 44.7MB / 阴影图集 16MB / …）。
	 *
	 * 四行：① 总量（VkDeviceMemory 块数 / 块字节 / 分配字节 / 空洞）② 逐 heap
	 * （含 VK_EXT_memory_budget 的 usage/budget，缺扩展时为 0）③ 逐内存类型
	 * （只打非空类型，带 property flags 位）④ 逐分配归因（债-31：按**分配点挂号名**聚合的
	 * 点名表，按字节降序 + 名称升序稳定排序，末行带"台账合计 vs ① 的 allocationBytes"自检，
	 * 差值非 0 = 有分配点绕过了登记面；数据源 = VmaRaii 的存活分配台账，见
	 * `VmaAllocatorRAII::allocations`）。①–③ 数据源 = `vmaCalculateStatistics`
	 * （比 `vmaBuildStatsString` 的整棵 JSON 树紧凑，且无需 vmaFreeStatsString）。
	 *
	 * 成本：VMA 侧全块遍历（"slower to calculate"），**只准启动期/显式诊断调用，
	 * 禁止进帧循环**。
	 * @param stage 标签（进日志前缀，如 "startup" / "after-frame1"）
	 */
	void logMemoryStats(std::string_view stage) const;
	/** @return resource heap 保留区偏移，恒 0：reserved 槽始终在 heap 头部
	 * [0, reservedSlots)（VmaDescriptorHeap 布局，docs/DESCRIPTOR_HEAP_SPEC.md §九.2）。 */
	vk::DeviceSize getReservedRangeOffset() const { return 0; }
	/** @return resource heap 保留区字节数 = reservedSlots × descriptorSize（≥ 设备
	 * minResourceHeapReservedRange；vkCmdBindResourceHeapEXT 的 reservedRange 声明为
	 * 不可用；如闭源驱动 96768 B）。 */
	vk::DeviceSize getReservedRangeSize() const { return descriptorHeap.getReservedSlots() * descriptorHeap.getDescriptorSize(); }
	/** @return sampler heap 绑定的保留区字节数 = reservedSlots × samplerDescriptorSize
	 *（同 resource heap 语义：reserved 槽声明为不可用，vkCmdBindSamplerHeapEXT 用）。 */
	vk::DeviceSize getSamplerReservedRangeSize() const { return samplerHeap.getReservedSlots() * samplerHeap.getDescriptorSize(); }

	/** @return VMA 分配器引用（非 const 重载，与上方 const 重载同一对象）；内容层上传
	 * 路径经它创建 buffer/image（model_importer / texture_upload / gpu_canary /
	 * Renderer staging）。 */
	/**
	 * 分用途段 slot 分配器：每个 SlotSegment 在 descriptor heap 内拥有独立连续段，
	 * 段内**归还者优先（最小号优先，确定性）**，无归还则段内单调分配（= 旧行为逐位不变）；
	 * 跨段互不抢占，避免运行时辅助槽插入几何/纹理契约段。
	 * @param segment 槽用途段
	 * @param name 槽用途名（仅日志，如 "scene.data" / RT 名）
	 * @return 槽号；段容量越界 → DescriptorSlotOutOfBounds 错误
	 */
	[[nodiscard]] std::expected<uint32_t, Error> allocSlot(SlotSegment segment, const char* name) {
		auto slot = allocSlotPersistent(segment, name);
		// 场景作用域：记进场景账，卸载时一次性归还（默认单场景从不 end ⟹ 发号序列不变）。
		if (slot && sceneSlotScopeDepth > 0)
			sceneOwnedSlots[segmentIndex(segment)].insert(*slot);
		return slot;
	}

	/**
	 * 进入**场景槽作用域**（runEngine 在初始场景装配前开；每次换场销毁旧世界后再开）。
	 *
	 * 作用域内经 `allocSlot` 领到的槽记进场景账，`endSceneScope` 一次性还回各段 free-list
	 * ——否则每次重建场景都会重新领几何/纹理/运行时槽，单调游标几步就耗尽。
	 * `Resources` 自己的**持久缓存槽**（ensure* 那一族：深度采样 / IZB / EVSSM / FSR /
	 * RTGI 网格与表面表 / DI 灯 / velocity 历史 / direct-GT）走 `allocSlotPersistent`，
	 * **不进**场景账：它们的背身 image/buffer 是 Resources 成员，跨场景存活。
	 * 可嵌套（深度计数）；默认单场景路径只开不关 ⟹ 零回收、零日志、发号逐位不变。
	 */
	void beginSceneScope() { ++sceneSlotScopeDepth; }

	/**
	 * 结束场景槽作用域：深度归零且 recycle=true 时把场景账里的槽全部还进段内 free-list，
	 * 并打一行汇总（debug 逐槽归还 + info 一行总数）。
	 *
	 * 🔴 调用方义务：必须已 waitIdle 且场景世界（含所有引用这些槽的 Renderer/RT）已析构。
	 * 本函数不查在飞帧——与 `freeSlot` 同一条纪律，只是批量。
	 * recycle=false = 进程退出的最后一代：什么都不还（不需要，也避免给默认路径加日志）。
	 * @param recycle true = 归还并记日志（换场/卸载）；false = 只丢弃账本（最终退出）
	 */
	void endSceneScope(bool recycle = true) {
		if (sceneSlotScopeDepth == 0)
			return;
		if (--sceneSlotScopeDepth > 0)
			return;
		std::array<size_t, kSlotSegmentCount> counts{};
		for (size_t i = 0; i < kSlotSegmentCount; ++i) {
			counts[i] = sceneOwnedSlots[i].size();
			if (recycle)
				for (uint32_t slot : sceneOwnedSlots[i])
					freeSlots[i].push_back(slot);
			sceneOwnedSlots[i].clear();
		}
		if (!recycle)
			return;
		const size_t total = counts[0] + counts[1] + counts[2];
		if (total == 0)
			return;
		if (auto* logger = KDXLogger::getInstance())
			logger->info("scene slot scope: 回收 geometry={} texture={} runtime={}（共 {}）",
				counts[0], counts[1], counts[2], total);
	}

	/** @return 场景作用域深度（0 = 未开；默认单场景路径最终停在 1 = 只开不关）。 */
	[[nodiscard]] uint32_t sceneScopeDepth() const { return sceneSlotScopeDepth; }
	/** @return 场景账里尚未归还的槽数（按段求和；判据/日志用）。 */
	[[nodiscard]] size_t sceneOwnedSlotCount() const {
		size_t n = 0;
		for (const auto& owned : sceneOwnedSlots)
			n += owned.size();
		return n;
	}

	/**
	 * 归还一个槽（B2-4③′ 债-124：RT 缓存逐出时归还**自有**的 Runtime 段槽）。
	 *
	 * 🔴 调用方义务（本函数无法机器核对的那半）：归还时刻起不得再有 in-flight 帧的
	 * 描述符集引用该槽——正确路径是 `RenderTargetCache::processRetired` 在
	 * 「发现帧 + frames-in-flight」的**安全点**销毁 RT 时调用（PendingEvictions 台账
	 * 守的就是这条）。槽进段内 free-list，allocSlot 最小号优先复用。
	 * @param segment 槽所属用途段
	 * @param slot    此前由 allocSlot 发出的槽号
	 */
	void freeSlot(SlotSegment segment, uint32_t slot) {
		// 场景账同步：该槽若还是场景自有，从这里移除（卸载时不得二次归还）。
		if (auto& owned = sceneOwnedSlots[segmentIndex(segment)]; !owned.empty())
			owned.erase(slot);
		freeSlots[segmentIndex(segment)].push_back(slot);
		if (auto* logger = KDXLogger::getInstance())
			logger->debug("descriptor heap slot {} freed ({})", slot, segmentName(segment));
	}

	/** @return 指定用途段的起始槽号（如纹理段首槽 = 白纹理契约槽）。 */
	[[nodiscard]] uint32_t segmentBegin(SlotSegment segment) const { return segmentBegins[segmentIndex(segment)]; }

	/**
	 * sampler heap 用户槽**申报制**领槽（2026-10-04 env sampler 槽相撞事故的护栏）。
	 *
	 * 旧形态是各使用者自己算 `reservedSlots + N`：`Environment::ensureSkySampler` 与
	 * `SamplerLibrary::ensurePointSampler` 双双算出 `+1`，两处注释都自称"共享 sampler 之后
	 * 第二槽"，谁都没错、撞了没人管；而两个 ensure* 的幂等守卫让**后写者永久赢** ⟹ env
	 * 镜面项拿到 AO 的 NEAREST + maxLod=0 sampler，GGX 预滤波 mip 链从未被采样（判据：
	 * `env.mipRange` 扫 0..20 画面逐字节不变，而同一次 memcpy 里的 `env.intensity` 活得好
	 * 好的）。根因是形态不是笔误，所以这里换机制：**归属者只报名字，槽号由台账发**，
	 * 不同 owner 结构上不可能拿到同一个槽。台账本体 = `slot_ledger`（kdxbase，有单测）。
	 *
	 * 幂等：同一 owner 重复领返回同一槽（调用方的 `if (ready) return slot;` 守卫因此
	 * 只是省一次描述符写入，不再承担防相撞职责）。
	 * @param owner 归属者名（进日志、区分大小写整串比较，如 "sampler.skyEnv"）
	 * @return 绝对槽号；容量耗尽 → DescriptorSlotOutOfBounds 并打 error 日志（**不静默**）
	 */
	[[nodiscard]] std::expected<uint32_t, Error> claimSamplerSlot(std::string_view owner) {
		auto slot = samplerSlots.claimSlot(owner);
		if (!slot) {
			if (auto* logger = KDXLogger::getInstance())
				logger->error("sampler heap 领槽失败（owner={}，已发放 {} / 容量 {}）：{}",
					owner, samplerSlots.used(), samplerSlots.capacity(), slot.error().message);
			return slot;
		}
		if (auto* logger = KDXLogger::getInstance())
			logger->info("sampler heap slot {} := {}（台账现 {} 项：{}）",
				*slot, owner, samplerSlots.used(), samplerSlots.describe());
		return slot;
	}

	/** @return sampler heap 槽位台账全表摘要（启动末尾回归比对用；"shared→0 skyEnv→1 …"）。 */
	[[nodiscard]] std::string samplerSlotTable() const { return samplerSlots.describe(); }

   private:
	/** @return 驱动保留槽位数（用户槽起点，三段分配器基址；闭源驱动 3024 /
	 * RADV·Intel 0，见 createDescriptorHeap）。 */
	uint32_t reservedSlots() const { return descriptorHeap.getReservedSlots(); }

	/**
	 * 持久槽分配口 = 原 `allocSlot` 本体（段内 free-list 最小号优先 → 段内单调）。
	 *
	 * 只给 **Resources 自己的持久缓存槽**（ensure* 那一族）用：它们的槽号与背身
	 * image/buffer 都跨场景存活。内容层的场景槽一律走公开的 `allocSlot`（场景作用域内
	 * 自动入账、卸载归还）——在内容层调本函数 = 该槽永不回收，几轮换场后段耗尽。
	 * @param segment 槽用途段
	 * @param name 槽用途名（仅日志）
	 * @return 槽号；段容量越界 → DescriptorSlotOutOfBounds
	 */
	[[nodiscard]] std::expected<uint32_t, Error> allocSlotPersistent(SlotSegment segment,
		const char* name) {
		const size_t i = segmentIndex(segment);
		auto* logger = KDXLogger::getInstance();
		// B2-4③′ 债-124：free-list 归还者优先（最小号优先 = 确定性；出厂档无任何归还，
		// 发号序列与旧行为逐位相同）。
		auto& frees = freeSlots[i];
		auto best = frees.begin();
		for (auto it = frees.begin(); it != frees.end(); ++it)
			if (best == frees.end() || *it < *best)
				best = it;
		if (best != frees.end()) {
			const uint32_t slot = *best;
			frees.erase(best);
			if (logger)
				logger->debug("descriptor heap slot {}: {} ({}, reused)", slot, name,
					segmentName(segment));
			return slot;
		}
		if (nextSlots[i] >= segmentEnds[i])
			return std::unexpected(Error{ErrorCode::DescriptorSlotOutOfBounds,
				fmt::format("{} slot capacity exceeded ({} >= {}): {}",
					segmentName(segment), nextSlots[i], segmentEnds[i], name)});
		const uint32_t slot = nextSlots[i]++;
		if (logger) logger->debug("descriptor heap slot {}: {} ({})", slot, name, segmentName(segment));
		return slot;
	}

	/** @return SlotSegment 的稳定数组下标（与 enum class 定义顺序一致）。 */
	static constexpr size_t segmentIndex(SlotSegment segment) { return static_cast<size_t>(segment); }

	/** @return 用途段的日志名。 */
	static constexpr const char* segmentName(SlotSegment segment) {
		switch (segment) {
			case SlotSegment::Geometry: return "geometry";
			case SlotSegment::Texture: return "texture";
			case SlotSegment::Runtime: return "runtime";
		}
		return "unknown";
	}

	/** 初始化三段槽位（reserved 之后连续排列；容量 = 段容量常量之和）。 */
	void initializeSlotSegments(uint32_t reserved) {
		segmentBegins[segmentIndex(SlotSegment::Geometry)] = reserved;
		segmentEnds[segmentIndex(SlotSegment::Geometry)] = reserved + kGeometrySlotCapacity;
		segmentBegins[segmentIndex(SlotSegment::Texture)] = segmentEnds[segmentIndex(SlotSegment::Geometry)];
		segmentEnds[segmentIndex(SlotSegment::Texture)] =
			segmentBegins[segmentIndex(SlotSegment::Texture)] + kTextureSlotCapacity;
		segmentBegins[segmentIndex(SlotSegment::Runtime)] = segmentEnds[segmentIndex(SlotSegment::Texture)];
		segmentEnds[segmentIndex(SlotSegment::Runtime)] =
			segmentBegins[segmentIndex(SlotSegment::Runtime)] + kRuntimeSlotCapacity;
		for (size_t i = 0; i < kSlotSegmentCount; ++i) nextSlots[i] = segmentBegins[i];
		if (segmentEnds[segmentIndex(SlotSegment::Runtime)] > descriptorHeap.getCapacity())
			throw std::runtime_error(fmt::format(
				"descriptor heap segment overflow: segment end {} > capacity {}",
				segmentEnds[segmentIndex(SlotSegment::Runtime)], descriptorHeap.getCapacity()));
		if (auto* logger = KDXLogger::getInstance())
			logger->debug("descriptor heap segments: geometry [{}, {}) texture [{}, {}) runtime [{}, {})",
				segmentBegins[segmentIndex(SlotSegment::Geometry)], segmentEnds[segmentIndex(SlotSegment::Geometry)],
				segmentBegins[segmentIndex(SlotSegment::Texture)], segmentEnds[segmentIndex(SlotSegment::Texture)],
				segmentBegins[segmentIndex(SlotSegment::Runtime)], segmentEnds[segmentIndex(SlotSegment::Runtime)]);
	}

   private:
	/** 深度图采样槽"未领取"哨兵（kNoDepthSampleSlot 与 allocSlot 段容量无关的独立值）。 */
	static constexpr uint32_t kNoDepthSampleSlot = 0xFFFFFFFFu;
	/** EVSSM 矩图采样槽"未领取"哨兵（批 11.6d-2，同 kNoDepthSampleSlot 惯例）。 */
	static constexpr uint32_t kNoEvssmSampleSlot = 0xFFFFFFFFu;
	static constexpr uint32_t kNoFsrSampleSlot = 0xFFFFFFFFu;

	/**
	 * 把当前深度图写进 depthSampleSlot 槽（SAMPLED_IMAGE / eDepth aspect）。
	 * 指针链（pView 指 create info，v341 契约）住成员 `depthSampleChain`，随 recreateDepthImage
	 * 换图后重写——槽号不变，故已 bake 的管线 binding 永久有效。
	 * 🔴 槽地址解析失败**必须**出声（返回 unexpected 由调用点传播）：原先这里是
	 *   `if (!addr) return;`（函数返回 void ⟹ 结构上无法报错），槽会保留上一次/未初始化的
	 *   描述符而调用方看不到任何信号，症状 = 深度采样读到脏值，与真渲染 bug 无法区分。
	 * @return void（成功）；Error = 槽地址解析失败（heap 契约破损 / 槽越界）
	 */
	[[nodiscard]] std::expected<void, Error> writeDepthSampleDescriptor() {
		return writeImageDescriptorToHeap(vkDevice.getDevice(), descriptorHeap, depthSampleChain,
			depthSampleSlot, *depthImage, vk::Format::eD32Sfloat, vk::ImageViewType::e2D,
			0, 1, 0, 1, vk::ImageAspectFlagBits::eDepth, vk::DescriptorType::eSampledImage,
			vk::ImageLayout::eShaderReadOnlyOptimal);
	}

	/**
	 * 创建深度图（eD32Sfloat，单采样，eDepthStencilAttachment，VMA 专用内存）。
	 * @param allocator VMA 分配器
	 * @param extent 图 extent（= swapchain extent）
	 * @return VmaImage；VMA 失败 = VMASuccessFailed
	 */
	static std::expected<Knodax::VmaImage, Error> createDepthImage(Knodax::VmaAllocatorRAII& allocator, vk::Extent2D extent);

	/**
	 * 建 direct-GT 屏幕纹理（RGBA32F 2D，SAMPLED|TRANSFER_DST，收尾布局 = ShaderReadOnlyOptimal
	 * + 清黑，一次性提交 + fence）。`ensureDirectGtSlot` 的私有步骤（首建与 resize 重建共用），
	 * 布局与清黑的理由 → 定义处注释。
	 * @param extent 纹理 extent（= 渲染 extent）
	 * @return 已清黑、处于 SRO 的图；Error = 分配 / 提交 / fence 失败
	 */
	std::expected<Knodax::VmaImage, Error> makeDirectGtImage(vk::Extent2D extent);

	/**
	 * 静态点光阴影图集安装的字节形态实现（`installStaticPointShadowAtlas` 模板去掉类型后的
	 * 落点；元数据按 16B 元素字节传入，空 meta = 保底 1 项 {layer=-1}）。定义在分区
	 * `vk_resources:static_point_shadow`。
	 * @param atlasRes    单层分辨率
	 * @param layerCount  图集层数
	 * @param texels      层主序 uint16 texel 数组
	 * @param metaBytes   meta 原始字节（空 = 保底）
	 * @param metaCount   meta 元素数（0 = 保底）
	 * @return void；Error = 参数不符 / 分配 / 上传 / 描述符写入失败
	 */
	[[nodiscard]] std::expected<void, Error> installStaticPointShadowAtlasBytes(uint32_t atlasRes,
		uint32_t layerCount, std::span<const uint16_t> texels,
		std::span<const std::byte> metaBytes, size_t metaCount);

	/**
	 * 组装深度图 view create info（e2D / eD32Sfloat / eDepth aspect / levelCount =
	 * layerCount = 1）。
	 * @param image 深度图句柄
	 * @return 填好的 ImageViewCreateInfo（局部临时，仅供 raii ImageView 构造消费）
	 */
	static vk::ImageViewCreateInfo buildDepthView(VkImage image);

	/**
	 * 创建 resource descriptor heap。容量 = reserved + 三个用户段容量之和。用户槽位 =
	 * allocSlot 按用途段分配：几何段（模型顶点块，AssetTable::geometrySlotCount
	 * 计数）→ 纹理段（首槽 = 白，texture_pool.cppm）→ 运行时段（scene data / RT 采样槽 /
	 * mip-gen / env-prefilter / cull）。内核不预留任何具体资产专属槽位，只按用途划分段。
	 * @return VmaDescriptorHeap（步长 = max(buffer, image) descriptorSize，运行时查询，
	 *   见 impl）；底层 buffer 创建失败 = VMASuccessFailed
	 */
	std::expected<Knodax::VmaDescriptorHeap, Error> createDescriptorHeap();

	/**
	 * 创建 sampler heap（Phase 3）：OpTypeSampler 的独立 heap（vkCmdBindSamplerHeapEXT
	 * 每帧绑定）。背景：pEmbeddedSampler 对 Slang 的 OpTypeImage+OpTypeSampler 分离对
	 * 未获 RADV 采纳（spec 声称同等适用，实测采样恒 0；spike 只验证了 GLSL 组合
	 * sampler2D=OpTypeSampledImage），回退链（git:phase3_plan.md R1）= 真
	 * sampler heap。容量 = reserved + 固定小裕量（共享一份 sampler 描述符，全模型管线
	 * 映射指向同一槽）。
	 * @return VmaDescriptorHeap（步长 = samplerDescriptorSize，运行时查询，见 impl）；
	 *   底层 buffer 创建失败 = VMASuccessFailed
	 */
	std::expected<Knodax::VmaDescriptorHeap, Error> createSamplerHeap();

	Knodax::AppContext& vkInstance;  // 实例层引用（最先初始化）；allocator 创建依赖其 raii Instance
	Knodax::DeviceContext& vkDevice;  // 设备层引用；heap 属性查询 / 描述符写入 / 深度图创建
	Knodax::Swapchain& vkSwapchain;  // 交换链层引用；构造期深度图 extent（resize 后重建经 recreateDepthImage）
	Knodax::VmaAllocatorRAII allocator;  // VMA 分配器（BDA flag，见 impl 构造器）；全部 buffer/image/heap 经它创建
	Knodax::VmaImage depthImage;  // 深度图（eD32Sfloat；swapchain resize 后重建，重建前 waitIdle）
	vk::raii::ImageView depthImageView;  // 深度图 view（raii，不可拷贝——成员初始化列表构造；与 depthImage 同步重建）
	/** SSAO 深度采样槽（Runtime 段，kNoDepthSampleSlot = 未领）；槽号终身有效，
	 * recreateDepthImage 后经 writeDepthSampleDescriptor 重写指向新 view。 */
	uint32_t depthSampleSlot = kNoDepthSampleSlot;
	/** IZB 四槽号（批 11.3-1d 后半，ensureIzbSlots 发号；内容描述符由 IzbShadow 写）。 */
	IzbSlots izbSlots{};
	/** EVSSM 矩图采样槽号（批 11.6d-2，ensureEvssmSampleSlot 发号；binding 15 无条件
	 * 传入，批 M 按声明过滤烘焙；真描述符由 EvssmShadow 构造时覆写，门关 = variant
	 * 不声明 = 不烘）。 */
	uint32_t evssmSampleSlot = kNoEvssmSampleSlot;
	/** 点光 EVSSM 矩图采样槽（I2 Phase 3b，ensurePointEvssmSampleSlot 发号；与方向光的
	 *  evssmSampleSlot 刻意分开：两条矩链各自构造，共用一槽 = 一方的图覆写另一方）。
	 *  定义在分区 vk_resources:point_evssm。 */
	uint32_t pointEvssmSampleSlot = kNoEvssmSampleSlot;
	uint32_t fsrSampleSlot = kNoFsrSampleSlot;  ///< 批 14.5：FSR 输出采样槽（ensureFsrSampleSlot 发号）
	/** EVSSM 矩图槽 fallback 1×1 RGBA16F 零图（批 11.6d-2，发号时创建，同
	 * izbMaskFallback 思路：variant 静态活性 vs EvssmShadow 条件构造的缺口兜底）。 */
	std::optional<Knodax::VmaImage> evssmFallback;
	/** 点光矩图槽 fallback 1×1 RGBA16F far 最大矩图（I2 Phase 3b，定义在分区
	 *  vk_resources:point_evssm；与 evssmFallback 是两张图两个槽）。 */
	std::optional<Knodax::VmaImage> pointEvssmFallback;
	/** 点光 fallback 描述符指针链的稳定存储（spec 允许延迟解释 ⟹ 地址必须活到运行期；
	 *  类型单点 = vulkan_utils 的 ImageDescChain）。 */
	ImageDescChain pointEvssmFallbackChain{};
	/** mask 槽 fallback 零 buffer（批 11.3-1e，ensureIzbSlots 发号时创建；
	 *  light.frag binding 14 无条件绑定的兜底，IzbShadow 构造后覆写同槽描述符）。 */
	std::optional<Knodax::VmaBuffer> izbMaskFallback;
	/** 深度采样描述符指针链的稳定存储（pView 指 create info，v341 契约——故存值不存指针；
	 *  类型单点 = `vulkan_utils::ImageDescChain`）。 */
	ImageDescChain depthSampleChain{};
	Knodax::VmaDescriptorHeap descriptorHeap;  // resource heap（用户槽 = 三段 allocSlot，布局契约见构造器注释）
	Knodax::VmaDescriptorHeap samplerHeap;  // Phase 3：OpTypeSampler 独立 heap
	/** sampler heap 用户槽申报制台账（2026-10-04 槽相撞护栏）。基址/容量在构造期从
	 * samplerHeap 取（reserved 区不可用），此后只由 claimSamplerSlot 追加。 */
	Knodax::SlotLedger samplerSlots;
	/** compute 访问日志（B2-2，工厂在 createShadersEXT 之前 add；纯值、零设备，见
	 * compute_access_log.cppm 的头注释）。与 samplerSlots 同族：都是「heap 的账」。 */
	Knodax::ComputeAccessLog accessLog;
	/** RTGI 网格 9 枚 3D 纹理的采样槽（kRtgiGridImageCount，binding 36..44）。未领取 = 全
	 *  kNoRtgiGridSlot；门关态停在 1×1×1 零占位图（shader 按 grid.x=0 早退，不采样）。 */
	std::array<uint32_t, kRtgiGridImageCount> rtgiGridSlots = [] {
		std::array<uint32_t, kRtgiGridImageCount> a{};
		a.fill(kNoRtgiGridSlot);
		return a;
	}();
	/** 占位 3D 图（1×1×1 RGBA32F；门关 / 烘焙前）。 */
	VmaImage rtgiGridDummy;
	/** 自发光烘焙网格槽（binding 64..72；与主网格同规格，未领取 = 全 kNoRtgiGridSlot）。 */
	std::array<uint32_t, kRtgiGridImageCount> rtgiEmissiveGridSlots = [] {
		std::array<uint32_t, kRtgiGridImageCount> a{};
		a.fill(kNoRtgiGridSlot);
		return a;
	}();
	std::array<vk::ImageViewCreateInfo, kRtgiGridImageCount> rtgiEmissiveGridViewCreates{};
	std::array<vk::ImageDescriptorInfoEXT, kRtgiGridImageCount> rtgiEmissiveGridImageDescs{};
	std::array<vk::ResourceDescriptorInfoEXT, kRtgiGridImageCount> rtgiEmissiveGridResDescs{};
	/** 自发光网格图像本体（装槽后由 Resources 持有，生命周期覆盖所有使用它的条目的映射）。 */
	std::vector<VmaImage> rtgiEmissiveGridImages;
	// ── 统一场景辐亮度场（C2c）槽／占位／视图链（定义全在分区 vk_resources:scene_field）──
	static constexpr uint32_t kNoSceneFieldSlot = 0xFFFFFFFFu;
	SceneRadianceFieldSlots sceneFieldSlotsValue{};
	std::optional<VmaImage> sceneFieldDummyAtlas;
	std::optional<VmaBuffer> sceneFieldHeaderBuffer, sceneFieldProbesBuffer;
	VmaBuffer sceneFieldFallbackBuffer;
	ImageDescChain sceneFieldAtlasChain{}, sceneFieldAtlas1Chain{};
	vk::SamplerCreateInfo sceneFieldSamplerCreateInfo{};
	bool sceneFieldInstalled = false;
	// ── RTGI 表面探针消费端（阶段 3，binding 48..51；成员生命周期契约 = 随 Resources，
	//    light/transparent 描述符引用这些 buffer，AGENTS 生命周期红线；定义全在分区
	//    vk_resources:rtgi_surface）──
	/** 表面探针消费"槽未领取"哨兵（同 kNoRtgiGridSlot 惯例）。 */
	static constexpr uint32_t kNoRtgiSurfaceSlot = 0xFFFFFFFFu;
	/** 四枚槽号（记录/格/参数/计数；未领取 = 全哨兵）。 */
	std::array<uint32_t, 4> rtgiSurfaceSlots = [] {
		std::array<uint32_t, 4> a{};
		a.fill(kNoRtgiSurfaceSlot);
		return a;
	}();
	/** fallback 描述符的 16B 零 buffer（门关 = 四槽指它，shader 一次读都不发；
	 *  std::optional 形态同 izbMaskFallback——VmaBuffer 无 bool 转换，"建没建"要问 optional）。 */
	std::optional<VmaBuffer> rtgiSurfaceFallbackDummy;
	/** 真表三块（installRtgiSurfaceBuffers 分配；门关 = 空）。 */
	VmaBuffer rtgiSurfaceRecords, rtgiSurfaceCells, rtgiSurfaceMeta;
	/** 回退计数（GPU_TO_CPU 常驻映射，创建期归零；退出收口读它打汇总）。 */
	VmaBuffer rtgiSurfaceCounter;
	/** 是否已装表（一次性契约 + 退出汇总行「装过才打」判据）。 */
	bool rtgiSurfaceInstalled = false;
	// ── ReSTIR DI 独立灯 buffer（Stage 2，门 `rtgi.di`；定义全在分区 vk_resources:di_lights）──
	/** 「槽未领取」哨兵（同 kNoRtgiSurfaceSlot 惯例）。 */
	static constexpr uint32_t kNoDiLightSlot = 0xFFFFFFFFu;
	/** DI 灯 buffer 的 storage 槽号（未领取 = 哨兵；门关恒哨兵）。 */
	uint32_t diLightSlotValue = kNoDiLightSlot;
	/** DI 灯身份 hash（0 = 未写过；Stage 4c-2 历史判据；语义见 `diLightIdentityHash`）。 */
	uint32_t diLightContentHashValue = 0;
	/** 本帧是否有灯的位置位移超过 `kDiLightMoveEpsilon`（门关恒 false）。 */
	bool diLightsMovedValue = false;
	/** 本帧最大灯位位移（米；首次写入 = 0）。历史置信权重由它算。
	 *  ⚠ 测的是**绝对层世界位移**（相对位置 + 两帧渲染原点作差）：只比 `GpuLight.position`
	 *  会把渲染原点 snap 当成灯整体平移（相机一动就误判灯位移动 ⟹ `diLightHistoryWeight()`
	 *  掉 0 ⟹ DI 时域历史每隔几帧被清零）。 */
	float diLightMaxMoveValue = 0.0f;
	/** 上一帧 DI 灯表换算相对位置时用的渲染原点（与 `lastDiLights` 配套）。 */
	glm::dvec3 lastDiLightOrigin{0.0};
	/** DI 灯 buffer 运行期容量（槽数；门关 = 0）。 */
	uint32_t diLightCapacityValue = 0;
	/** 上一帧整份灯表（只读 position 做位移比较；容量随 diLightCapacityValue）。 */
	std::vector<GpuLight> lastDiLights;
	uint32_t lastDiLightPositionCount = 0;
	/** host-visible storage buffer（`diLightCapacityValue × sizeof(GpuLight)`；门关 = 空）。 */
	std::optional<VmaBuffer> diLightBuffer;
	/** DI 灯 buffer 字节数（ensure 时写；门关 = 0）。帧层据此分配 staging 与拷贝区间。 */
	vk::DeviceSize diLightBufferBytes = 0;
	// ── VFX 粒子池的持久槽（门 vfx.enabled；定义全在分区 vk_resources:vfx）──
	/** 「槽未领取」哨兵（同 kNoDiLightSlot 惯例）。 */
	static constexpr uint32_t kNoVfxPoolSlot = 0xFFFFFFFFu;
	/** 四张 VFX buffer 的 storage 槽（下标 = VfxPoolBuffer；未领取 = 哨兵）。 */
	std::array<uint32_t, static_cast<size_t>(VfxPoolBuffer::count)> vfxPoolSlots{
		kNoVfxPoolSlot, kNoVfxPoolSlot, kNoVfxPoolSlot, kNoVfxPoolSlot};
	// ── P2-I I1：前向灯 + 点光可见度 buffer（定义全在分区 vk_resources:lights）──
	static constexpr uint32_t kNoForwardLightSlot = 0xFFFFFFFFu;
	uint32_t forwardLightSlotValue = kNoForwardLightSlot;
	uint32_t forwardLightCapacityValue = 0;
	vk::DeviceSize forwardLightBufferBytes = 0;
	std::optional<VmaBuffer> forwardLightBuffer;
	static constexpr uint32_t kNoPointVisibilitySlot = 0xFFFFFFFFu;
	uint32_t pointVisibilitySlotValue = kNoPointVisibilitySlot;
	vk::DeviceSize pointVisibilityBufferBytes = 0;
	vk::Extent2D pointVisibilityExtent{};
	uint32_t pointVisibilityCapacityWords = 0;
	uint32_t pointVisibilityLightCapacity = 0;
	bool pointVisibilityActiveValue = false;
	std::optional<VmaBuffer> pointVisibilityBuffer;
	// ── 光栅直接光 Tiled 光源剔除列表（binding 81；定义在分区 vk_resources:di_tile）──
	static constexpr uint32_t kNoDiTileLightSlot = 0xFFFFFFFFu;
	uint32_t diTileLightSlotValue = kNoDiTileLightSlot;
	vk::Extent2D diTileLightExtentValue{};
	bool diTileLightActiveValue = false;
	std::optional<VmaBuffer> diTileLightBufferValue;
	// ── 静态点光八面体阴影图集（binding 82/83/84；定义全在分区 vk_resources:static_point_shadow）──
	static constexpr uint32_t kNoStaticPointShadowSlot = 0xFFFFFFFFu;
	uint32_t staticPointShadowAtlasSlotValue = kNoStaticPointShadowSlot;
	uint32_t staticPointShadowSamplerSlotValue = kNoStaticPointShadowSlot;
	uint32_t staticPointShadowMetaSlotValue = kNoStaticPointShadowSlot;
	std::optional<VmaImage> staticPointShadowAtlasImage;
	std::optional<VmaBuffer> staticPointShadowMetaBuffer;
	ImageDescChain staticPointShadowAtlasChain{};
	vk::SamplerCreateInfo staticPointShadowSamplerCreateInfo{};
	// ── D 批上一帧历史 buffer（门 velocity.object_motion；定义全在分区 vk_resources:velocity_history）──
	static constexpr uint32_t kNoVelocityHistorySlot = 0xFFFFFFFFu;
	uint32_t velocityPaletteSlotValue = kNoVelocityHistorySlot;
	uint32_t velocityMatrixSlotValue = kNoVelocityHistorySlot;
	std::optional<VmaBuffer> velocityHistoryBuffer;
	/** direct-GT 采样槽"未领取"哨兵（debug-only 门 rtgi.direct_gt，同 kNoRtgiGridSlot 惯例）。 */
	static constexpr uint32_t kNoDirectGtSlot = 0xFFFFFFFFu;
	/** direct-GT 屏幕纹理的采样槽（light.frag binding 47；ensureDirectGtSlot 发号，终身稳定）。 */
	uint32_t directGtSlot = kNoDirectGtSlot;
	/** direct-GT 屏幕纹理（RGBA32F，渲染 extent；未创建 = 空）。🔴 随 Resources 生命周期——
	 *  light 描述符引用它，不得放进会先析构的局部块（AGENTS 生命周期红线）。 */
	std::optional<Knodax::VmaImage> directGtTexture;
	/** direct-GT 纹理当前 extent（0×0 = 未创建；漂移 = 重建同槽）。 */
	vk::Extent2D directGtExtentValue{};
	// direct-GT 描述符指针链的稳定存储（spec 允许延迟解释 ⟹ 地址必须活到运行期，同 rtgiGrid*；
	// 类型单点 = vulkan_utils 的 ImageDescChain）
	ImageDescChain directGtChain{};
	// 描述符指针链的稳定存储（spec 允许延迟解释 ⟹ 地址必须活到运行期；先例 asset_table）
	std::array<vk::ImageViewCreateInfo, kRtgiGridImageCount> rtgiGridViewCreates{};
	std::array<vk::ImageDescriptorInfoEXT, kRtgiGridImageCount> rtgiGridImageDescs{};
	std::array<vk::ResourceDescriptorInfoEXT, kRtgiGridImageCount> rtgiGridResDescs{};

	/** 三段 slot 分配器：每段独立 [begin, next, end) 游标，跨段不抢占。 */
	static constexpr size_t kSlotSegmentCount = 3;
	std::array<uint32_t, kSlotSegmentCount> segmentBegins{};
	std::array<uint32_t, kSlotSegmentCount> segmentEnds{};
	std::array<uint32_t, kSlotSegmentCount> nextSlots{};
	/** 段内 free-list（B2-4③′ 债-124）：freeSlot 归还进账，allocSlot 最小号优先复用；
	 *  出厂档无归还 = 恒空 = 发号序列与旧行为逐位相同。 */
	std::array<std::vector<uint32_t>, kSlotSegmentCount> freeSlots{};
	/** 用户段固定容量（与场景内容解耦；统一步长 = max(buffer, image) descriptorSize，
	 * 运行时查询）。纹理段保留 4096 以容纳 Phase 8 ③a 四元组去重后的 bistro 纹理槽。 */
	static constexpr uint32_t kGeometrySlotCapacity = 4096;
	static constexpr uint32_t kTextureSlotCapacity = 4096;
	static constexpr uint32_t kRuntimeSlotCapacity = 1024;
	// ── 场景槽作用域（运行期换场的槽回收；默认单场景路径只开不关 = 零行为变化）──
	/** 作用域深度：beginSceneScope 加、endSceneScope 减；>0 时 allocSlot 入场景账。 */
	uint32_t sceneSlotScopeDepth = 0;
	/** 场景账：每段一份「尚未归还」的槽集合（freeSlot 即时移除；endSceneScope 批量归还）。 */
	std::array<std::set<uint32_t>, kSlotSegmentCount> sceneOwnedSlots{};
};

/**
 * 退出收口的**表面探针回退汇总行**（ShutdownLedger reporter，登记点
 * `registerDiagnosticReporters`；签名 = 账本要求的无参形态，状态经分区文件内 static 的
 * 常驻映射指针到达——先例 bindGpuProfiler 的进程级挂点）。
 *
 * 🔴 门关 / 未装表 = **一行都不打**（门关零行的纪律，同 runRtgiSurfaceProbe 的汇总行判据）。
 * 读数口径 = fragment 原子**累计上界**（跨帧累加；多重采样/重绘可重复计数）——debug 读数
 * 只问「有没有洞、洞多大」，不当逐像素精确账用；启动期 CPU 镜像自检（`rtgi: surface consume`
 * 汇总行的「无候选自检」）给的是结构下界，两条一起读才闭合。
 * 定义在分区 `vk_resources:rtgi_surface`。
 */
export void reportRtgiSurfaceFallback();

/**
 * 退出收口的**统一场景辐亮度场**运行期回退汇总（binding 79 原子计数；有查询才出声；
 * coverageMiss/notReady 非零 WARN）。定义在分区 `vk_resources:scene_field`。
 */
export void reportSceneRadianceFieldFallback();

}  // namespace Knodax
