module;
// 本模块无 GMF 头：Vulkan 类型经 rlvk，NRD 后端类型经 nrd_backend。
export module rtgi_nrd_external;

/**
 * rtgi_nrd_external —— **真 NRD（descriptor-set vendor）** 在图里的三条节点体（门
 * `rtgi.nrd_external`，蕴含 `rtgi.restir` / `rtgi.nrd_shape`）。
 *
 * 三条的分工：
 *  ① `RtgiNrdAdapter`：自研 resolve 的两路 **demodulated** 信号（diffuse/specular）
 *     → NRD ABI（viewZ / R10G10B10A2 normal+roughness / 两路 YCoCg radiance）；
 *     motion 直接复用 pack 那张。G-buffer 材质只在 `external_unpack` 的 remod 里读。
 *  ② `RtgiNrdExternal`：一条图 pass 内部发 NRD 后端的多条 dispatch（资源池 / 描述符 /
 *     constants / barrier 全在 `NrdBackend` 里），写两路 `rtgi_nrd_out` / `rtgi_nrd_spec_out`。
 *  ③ `RtgiNrdExternalUnpack`：NRD 的两路 YCoCg 输出解回线性、乘回 albedo / F0 合并，写
 *     `rtgi_nrd_diffuse` 给 `rtgi_upsample` 的 `g_diffuse` 读。
 *
 * 🔴 与自研尾的分工：`rtgi.nrd_external=false` 时本模块三个类**一个都不构造**（门关 = 零
 * 设备调用、零 shader object），图里仍是 pack → temporal → à-trous×3 → unpack。门开时
 * 图换成 pack → adapter → external → external_unpack → upsample；这是两条**不同形态**的尾，
 * 不是同一个尾里的两个开关。
 */

import rlstd;
import rlvk;
import vk_device;
import vk_resources;
import scene_data;
import render_target_cache;
import render_graph;
import compute_registry;
import nrd_backend;  // 真 NRD 后端（本模块的 external 节点持有 unique_ptr）

namespace RGL {

/**
 * `rtgi_nrd_adapter` 的节点体：把自研尾的四张半分辨率图转成 NRD v4.18 的 ABI。
 *
 * 判据：每个 texel 必写（含天空）；`normalrough` 用 `rtgi_nrd_shape.slang` 的
 * R10G10B10A2 编码、viewZ 用 `dot(P − eye, viewForward)`（不是欧氏距离），两者都与
 * `NrdBackend` 构造期复核的 NRD 编码档同源。
 */
export class RtgiNrdAdapter final : public ComputePassBody {
   public:
	/**
	 * @param device       设备层
	 * @param resources    资源层（descriptor heap + 分配器）
	 * @param rtCache       RT 缓存（pack 三张 + specular/fixed2 + 四张 ABI 输出）
	 * @param sceneData     scene data 服务（adapter 的 `worldFromDepth` / viewForward 读头区）
	 * @param depthSlot     主深度图 SAMPLED_IMAGE 槽
	 * @param specularSlot  `rtgi_fixed2` 的 SAMPLED_IMAGE 槽（外部尾里装**demodulated specular**）
	 * @param renderExtent  渲染网格（半分辨率由 `resolvedRtExtent` 现算）
	 * @param enabled       门位（= 图事实 `restir && nrd_shape && nrd_external`）
	 * @throw std::runtime_error 门开时：RT ensure / 槽缺失 / makeMappedCompute 失败
	 */
	RtgiNrdAdapter(DeviceContext& device, Resources& resources, RenderTargetCache& rtCache,
		SceneDataService& sceneData, uint32_t depthSlot, uint32_t specularSlot,
		vk::Extent2D renderExtent, bool enabled);

	/** 录一次 adapter dispatch（push 两对尺寸，组数由执行器给）。 */
	void record(vk::raii::CommandBuffer& cmd, const RgPassPlan& pass,
		const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
		vk::Extent2D renderExtent) override;

   private:
	/** 半分辨率输出尺寸（dispatch 覆盖的像素数；record 每帧更新）。 */
	vk::Extent2D halfExtent{};
	/** rtgi_nrd_adapter.comp 的 shader object（门关 = 空）。 */
	std::optional<vk::raii::ShaderEXT> shader;
};

/**
 * `rtgi_nrd_external` 的节点体：真正调用 NRD `REBLUR_DIFFUSE_SPECULAR`。
 *
 * 本类只做“图 pass ↔ NRD 后端”的转接：把 `SceneDataService` 的相机快照 + 七张图 view 填进
 * `NrdFrameParams`，`NrdBackend` 负责 set0/set1、资源池、constants UBO、dispatch 与 barrier。
 * 它持有**唯一**一份 `NrdBackend`；resize 改变半分辨率 extent 时就地重建（NRD 不支持 resize）。
 * 历史 reset = 首帧 / 上述重建 / `NrdCameraSnapshot::historyValid == false`（相机跳切、窗口
 * resize；判据在 `taaSystem`，**不看 aa 开关**）。
 *
 * 🔴 所有用户图必须处于 `eGeneral`（NRD descriptor-set 后端按 GENERAL 声明 sampled/storage
 * 两种绑定）。图里本 pass 的输入用 `storageImageRead` 声明、输出用 `storageImageWrite`。
 */
export class RtgiNrdExternal final : public ComputePassBody {
   public:
	/**
	 * @param device       设备层
	 * @param resources    资源层（NRD 后端从这里取 VMA 分配器）
	 * @param rtCache      RT 缓存（ABI 六张 + motion 的 view）
	 * @param sceneData    相机快照来源（未抖矩阵 + 独立 jitter）
	 * @param renderExtent 渲染网格（半分辨率由 `resolvedRtExtent` 现算）
	 * @param enabled      门位（= 图事实 `restir && nrd_shape && nrd_external`）
	 * @throw std::runtime_error 门开时：RT ensure / view 缺失 / NrdBackend 构造失败
	 */
	RtgiNrdExternal(DeviceContext& device, Resources& resources, RenderTargetCache& rtCache,
		SceneDataService& sceneData, vk::Extent2D renderExtent, bool enabled);

	/** 销毁 NrdBackend（其析构会销毁 NRD 实例与池纹理）。 */
	~RtgiNrdExternal();

	/** 录一帧 NRD：填 NrdFrameParams → NrdBackend::record（内部会发多条 dispatch）。 */
	void record(vk::raii::CommandBuffer& cmd, const RgPassPlan& pass,
		const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
		vk::Extent2D renderExtent) override;

   private:
	DeviceContext& device;
	Resources& resources;
	RenderTargetCache& rtCache;
	SceneDataService& sceneData;
	vk::Extent2D halfExtent{};
	std::unique_ptr<NrdBackend> backend;
	uint32_t frameSlot = 0;  ///< NrdBackend 的双帧槽（与 RGL 双帧在飞对齐）
	bool firstFrame = true;
};

/**
 * `rtgi_nrd_external_unpack` 的节点体：NRD 的 YCoCg 输出 → 线性 L，写 `rtgi_nrd_diffuse`。
 * 形态与自研尾的 unpack 同（一入一出、半分辨率），只多一次 YCoCg 逆变换。
 */
export class RtgiNrdExternalUnpack final : public ComputePassBody {
   public:
	/**
	 * @param device       设备层
	 * @param resources    资源层
	 * @param rtCache       RT 缓存（两路 NRD 输出 + `rtgi_nrd_diffuse`）
	 * @param albedoSlot    `gbuffer_albedo` 采样槽（remodulation）
	 * @param metalroughSlot `gbuffer_metalrough` 采样槽（metallic）
	 * @param renderExtent  渲染网格
	 * @param enabled       门位
	 * @throw std::runtime_error 门开时：RT ensure / 槽缺失 / makeMappedCompute 失败
	 */
	RtgiNrdExternalUnpack(DeviceContext& device, Resources& resources, RenderTargetCache& rtCache,
		uint32_t albedoSlot, uint32_t metalroughSlot, vk::Extent2D renderExtent, bool enabled);

	/** 录一次 unpack dispatch。 */
	void record(vk::raii::CommandBuffer& cmd, const RgPassPlan& pass,
		const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
		vk::Extent2D renderExtent) override;

   private:
	/** 半分辨率尺寸（record 每帧更新）。 */
	vk::Extent2D halfExtent{};
	/** rtgi_nrd_external_unpack.comp 的 shader object（门关 = 空）。 */
	std::optional<vk::raii::ShaderEXT> shader;
};

}  // namespace RGL
