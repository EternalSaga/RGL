module;
// 本模块无 GMF 头：Vulkan 类型全部经 `import kdxvk;` 来（同 rtgi_restir / rtgi_realtime）。
export module rtgi_di;

/**
 * rtgi_di —— ReSTIR DI 的 **compute pass 节点体**（门 `rtgi.di`，kdxframe）。
 *
 * ## pass 集合（Stage 4b 起四条；Stage 4c-1 不新增 pass/附件，只改 temporal 与表面历史打包）
 *
 * 四条 pass：
 *  · `RtgiDiInitial` = 每条 full-res 像素对 DI 灯 buffer 的 16 个槽做 RIS，对选中灯追一根
 *    初始可见性射线，`DiReservoirStream::Close` 收尾后写**两张 full-res reservoir**（`rtgi_di_res0/1`，
 *    `weightSum` = inverse PDF），并写**两张本帧表面历史**（`rtgi_di_surf0/1`）；**不算最终 O**。
 *  · `RtgiDiTemporal` = temporal resampling：重投影 + **单像素**表面匹配（论文口径，不搜索
 *    邻域）+ M 钳制 + 对上一帧 reservoir 做 `combine` + **basic bias correction**，写
 *    `rtgi_di_tmp_res0/1`；**0 射线**。
 *  · `RtgiDiSpatial` = 同帧空间复用（1 邻居 / 半径 32 / 材质相似）：邻居偏移表 +
 *    反射夹回 + 表面匹配 + `combine`/`finalize`，写 `rtgi_di_spatial_res0/1`；**0 射线**。
 *  · `RtgiDiFinal` = 读 spatial reservoir + DI 灯 buffer + G-buffer，重算 BRDF/样本，
 *    对最终选中样本追**一根** final visibility，写 `rtgi_di_out`。
 *
 * 🔴 **没有邻域搜索/permutation sampling、没有 ray-traced bias correction**（Stage 4c-3）——
 * final visibility reuse 与 spatial pairwise MIS 已接（4c-2 / 4c-3b，前者默认开、后者默认关）；
 * spatial 的 disocclusion boost 与 discountNaiveSamples 两条参考实现启发式**已删除**
 * （2026-11-13：邻居只按有效性筛选，规格 §9 第 26 行）。
 * `rtgi_di_out` 的消费者 = deferred `light` pass（binding 57，门 scene data `finalParams.y`）：
 * 它只加**点光源直接光**（方向光仍走 `shadeLights`），不写 `rtgi_fixed` / GI 的任何附件。
 * reservoir 是**五对**
 * （initial / tmp / spatial / shade / hist），跨帧历史走渲染图的 `history = true` 附件 + 帧末 commit
 * blit（不是 3 缓冲下标轮转那种复用；两种形态表达同一件事，见 `docs/restir_spec.md` §6.2）。
 * 所以本模块的失效形态是「灯采样/RIS 输出错」
 * 「reservoir 打包/解包错」「temporal 重投影/合并错」「spatial 邻域/材质判据错」四类，与
 * `rtgi_restir` 的 GI reservoir 记账不同轴。
 *
 * ## 与 GI 链共享的东西（就两样）
 *
 *  · TLAS：由启动期 RTGI 烘焙建立（RT 设备能力是硬前置），装配层按值给槽号（DI 不另建第二份，AGENTS 哲学 1）；
 *  · G-buffer 采样槽（depth / normal / albedo / metalrough）与 scene data 头区（`worldFromDepth`）。
 * DI 灯 buffer 是 Stage 2 的 `Resources::diLightSlot()`，只读、不重建。
 *
 * ## 门关 = 构造首行早退
 *
 * `enabled=false`（出厂默认）时一个 Vulkan 调用都不发：不 ensure RT、不领槽、不建 shader object、
 * 不打日志。图侧门关时也**不申报附件 / 不插 pass**（结构性逐位不变）。
 *
 * ## 生命周期
 *
 * 与 `rtgi_restir` 同一条：节点体由 `ComputeRegistry` 持有（`RenderBackEnd` 成员），
 * shader object 里烘的是堆槽号 ⟹ 必须比它引用的 RT / buffer 活得短；本类构造期只拷槽号，
 * 不持 `RtgiBake&`，也不持有灯 buffer（`Resources` 比 RenderBackEnd 活得久）。
 */

import kdxstd;
import kdxvk;
import vk_device;
import vk_resources;
import render_target_cache;
import render_graph;
import scene_data;
import history_events;  // B2：HistoryGenerationEpoch（历史 RT 世代的精确快照）
import compute_registry;
import rtgi_restir_offsets;  // RestirNeighborOffsetTable（spatial 的邻居表持有者）

namespace Knodax {

/** `rtgi_di_initial` 的节点体（Stage 4a：initial sampling → finalized reservoir + 表面历史）。 */
export class RtgiDiInitial final : public ComputePassBody {
public:
	/**
	 * @param device       设备层（raii device）
	 * @param resources    资源层（descriptor heap 尺寸 + compute 访问日志）
	 * @param rtCache      RT 缓存（reservoir / 表面历史两张图的 ensure / storage 槽）
	 * @param sceneData    scene data 服务（binding 22 头区，`worldFromDepth` 吃 skyInvVP）
	 * @param tlasSlot     TLAS 的堆槽（由启动期 RTGI 烘焙给；DI 不另建）
	 * @param depthSlot    主深度图采样槽
	 * @param normalSlot   gbuffer_normal 采样槽
	 * @param albedoSlot   gbuffer_albedo 采样槽
	 * @param metalroughSlot gbuffer_metalrough 采样槽
	 * @param diLightSlot  Stage 2 的 DI 灯 buffer storage 槽（`Resources::diLightSlot()`）
	 * @param renderExtent 渲染网格（本 pass 全分辨率）
	 * @param enabled      门位（= 配置 `rtgi.di` **且**图事实 `rtgiDiDecorated`）。false = 首行早退
	 * @throw std::runtime_error 门开时：RT ensure 失败、槽缺失、`makeMappedCompute` 构造期抛
	 */
	RtgiDiInitial(DeviceContext& device, Resources& resources, RenderTargetCache& rtCache,
		SceneDataService& sceneData, uint32_t tlasSlot, uint32_t depthSlot,
		uint32_t normalSlot, uint32_t albedoSlot, uint32_t metalroughSlot,
		uint32_t positionSlot, uint32_t diLightSlot, vk::Extent2D renderExtent, bool enabled);

	/** 录一次 `rtgi_di_initial` dispatch。 */
	void record(vk::raii::CommandBuffer& cmd, const RgPassPlan& pass,
		const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
		vk::Extent2D renderExtent) override;

private:
	/** 全分辨率输出尺寸（dispatch 覆盖的像素数 / push 越界守卫）。 */
	vk::Extent2D fullExtent{};
	/** 自持帧号（随机数哈希的时间输入；不读 Renderer 帧号，同 rtgi_restir 的理由）。 */
	uint32_t frameIndex = 0;
	/** DI 灯 buffer 运行期容量（槽数；push.maxLights；构造期从 Resources::diLightCapacity 取）。 */
	uint32_t diLightCapacity = 1;
	/** `rtgi_di_initial.comp` 的 shader object（门关 = 空）。 */
	std::optional<vk::raii::ShaderEXT> shader;
};

/**
 * `rtgi_di_final` 的节点体（Stage 4b + 时域累积）：spatial reservoir → final shading +
 * 一根 final visibility，再与上一帧 `rtgi_di_out_hist` 做同表面重投影 EMA，写 `rtgi_di_out`。
 *
 * 与其余三条同一扇门、同一组 G-buffer/DI 灯槽；额外吃 TLAS（final visibility 那一根射线）、
 * 直出历史 + 上一帧表面历史 + TAA 区（重投影）。输出 = `rtgi_di_out` storage（已累积）。
 * 门关 = 构造首行早退。
 *
 * I2 Phase 2：`point_shadows = "rt_ssp"/"evssm"/"hybrid"` 时装配层选
 * `rtgi_di_final.comp_POINT_SHADOW_POLICY.spv` 并多烘 binding 73（PointShadowPolicyBlock）
 * 与 I2 Phase 3c 的点光 EVSSM 采样面（binding 15 矩图 / 16 sampler；见 point_shadow_evssm.slang）；
 * 旧 `"off"/"rt"` 仍选原版 SPV（构造性逐位不变）。
 */
export class RtgiDiFinal final : public ComputePassBody {
public:
	/**
	 * @param device      设备层
	 * @param resources   资源层（descriptor heap 尺寸 + compute 访问日志）
	 * @param rtCache     RT 缓存（`rtgi_di_out` 的 ensure + 两张 spatial reservoir 的 sampled 槽）
	 * @param sceneData   scene data 服务（binding 22 头区；策略变体另读 73/74）
	 * @param tlasSlot    TLAS 的堆槽（final visibility 那一根射线；由启动期 RTGI 烘焙给）
	 * @param depthSlot   主深度图采样槽
	 * @param normalSlot   gbuffer_normal 采样槽
	 * @param albedoSlot   gbuffer_albedo 采样槽
	 * @param metalroughSlot gbuffer_metalrough 采样槽
	 * @param diLightSlot Stage 2 的 DI 灯 buffer storage 槽（只读）
	 * @param pointEvssmSampleSlot 点光矩图 SAMPLED_IMAGE 堆槽（策略变体 binding 15；off/rt = 0 不读）
	 * @param pointEvssmSamplerSlot 线性 clamp sampler 的 sampler heap 槽（策略变体 binding 16；off/rt = 0）
	 * @param renderExtent 渲染网格（全分辨率）
	 * @param enabled     门位（= 配置 `rtgi.di` **且**图事实 `rtgiDiDecorated`）
	 * @throw std::runtime_error 门开时：RT ensure 失败 / 槽缺失 / makeMappedCompute 构造期抛
	 */
	RtgiDiFinal(DeviceContext& device, Resources& resources, RenderTargetCache& rtCache,
		SceneDataService& sceneData, uint32_t tlasSlot, uint32_t depthSlot,
		uint32_t normalSlot, uint32_t albedoSlot, uint32_t metalroughSlot,
		uint32_t positionSlot, uint32_t diLightSlot, uint32_t pointEvssmSampleSlot,
		uint32_t pointEvssmSamplerSlot, vk::Extent2D renderExtent, bool enabled);

	/** 录一次 `rtgi_di_final` dispatch。 */
	void record(vk::raii::CommandBuffer& cmd, const RgPassPlan& pass,
		const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
		vk::Extent2D renderExtent) override;

private:
	/** 资源层（逐帧读 DI 灯内容 hash 与位移置信权重）。 */
	Resources& resources;
	/** RT 缓存（逐帧读 `rtgi_di_out_hist` generation 判历史换代）。 */
	RenderTargetCache& rtCache;
	/**
	 * scene data 服务（`record` 每帧读 CPU 侧 `historyEvents()`：首帧 / resize / 相机跳切
	 * 与 TAA、去噪尾、FSR 同一份来源，B2 / V24）。只绑引用，不发 Vulkan 调用。
	 */
	SceneDataService& sceneData;
	vk::Extent2D fullExtent{};
	/** `rtgi_di_final.comp` 的 shader object（门关 = 空）。 */
	std::optional<vk::raii::ShaderEXT> shader;
	/** 自持帧号（首帧历史无效；与 temporal 同一套 generation 判据）。 */
	uint32_t frameIndex = 0;
	/** `rtgi_di_out_hist` 上一帧的 RT generation 快照（换代 ⟹ 历史无效；精确比较）。 */
	HistoryGenerationEpoch<1> outHistEpoch{};
	/** 上一帧灯内容 hash（灯集合变 ⟹ 历史无效）。 */
	uint32_t lastDiLightHash = 0;
};

/**
 * `rtgi_di_temporal` 的节点体：单像素重投影 temporal + M 钳制 + basic bias correction。
 *
 * 输入 = 本帧 initial reservoir（`rtgi_di_res0/1` sampled）+ 上一帧 reservoir
 * （`rtgi_di_hist_res0/1` sampled）+ depth/normal/albedo/metalrough + 上一帧表面历史
 * （`rtgi_di_surf_hist0/1` sampled；新契约 surf0=(P,valid) / surf1=(N,viewDepth)）+ DI 灯
 * buffer；输出 = `rtgi_di_tmp_res0/1` storage。
 *
 * 🔴 `historyValid` = 首帧/历史图换代 **与** DI 灯**身份** hash 未变 的合取（Stage 4c-2）：
 * 灯集合内容一变，历史 reservoir 的灯索引就可能指到别的灯 —— 标准用索引翻译表，本仓选择
 * **丢一帧历史**（已知偏离，规格 §9 第 13 行；见 `rtgi_di_temporal.comp.slang` 与
 * `docs/restir_di_plan.md`）。
 *
 * 🔴 **0 射线**（visibility 来自 reservoir）、无邻域搜索/permutation/MIS/ray-traced bias correction。
 * 重投影吃 `sceneData.taaSlot()` 的 `prevViewProj`（与 GI temporal 同一份 TAA 区）。
 * 门关 = 构造首行早退。
 */
export class RtgiDiTemporal final : public ComputePassBody {
public:
	/**
	 * @param device      设备层
	 * @param resources   资源层（descriptor heap 尺寸 + compute 访问日志 + DI 灯身份 hash）
	 * @param rtCache     RT 缓存（tmp 输出 storage + 两张历史 sampled + 本帧 reservoir sampled）
	 * @param sceneData   scene data 服务（binding 22 头区 + 30 TAA 区）
	 * @param depthSlot   主深度图采样槽
	 * @param normalSlot   gbuffer_normal 采样槽
	 * @param albedoSlot   gbuffer_albedo 采样槽（`tHist` 要在当前材质上算）
	 * @param metalroughSlot gbuffer_metalrough 采样槽
	 * @param diLightSlot Stage 2 的 DI 灯 buffer storage 槽（只读）
	 * @param renderExtent 渲染网格（全分辨率）
	 * @param maxHistoryLength 历史年龄上限（规格默认 20，§5.1；配置走装配层）
	 * @param prevTlasSlot0   previous ring 第 0 枚的 AS 描述符堆槽（C2b mode 2）
	 * @param prevTlasSlot1   previous ring 第 1 枚的 AS 描述符堆槽（C2b mode 2）
	 * @param raytraced       bias correction mode：false = Basic（默认），true = Raytraced（mode 2）
	 * @param enabled     门位（= 配置 `rtgi.di` **且**图事实 `rtgiDiDecorated`）
	 * @throw std::runtime_error 门开时：RT ensure 失败 / 槽缺失 / makeMappedCompute 构造期抛
	 */
	RtgiDiTemporal(DeviceContext& device, Resources& resources, RenderTargetCache& rtCache,
		SceneDataService& sceneData, uint32_t depthSlot, uint32_t normalSlot,
		uint32_t albedoSlot, uint32_t metalroughSlot, uint32_t positionSlot,
		uint32_t diLightSlot, vk::Extent2D renderExtent, uint32_t maxHistoryLength,
		uint32_t prevTlasSlot0, uint32_t prevTlasSlot1, bool raytraced, bool enabled);

	/** 录一次 `rtgi_di_temporal` dispatch。 */
	void record(vk::raii::CommandBuffer& cmd, const RgPassPlan& pass,
		const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
		vk::Extent2D renderExtent) override;

private:
	/** 资源层（逐帧读 DI 灯的**身份 hash**：灯集合/顺序变了 ⟹ 历史失效一帧）。 */
	Resources& resources;
	/** RT 缓存（逐帧读四张历史图的 generation 判换代；同 rtgi_restir 的 temporal）。 */
	RenderTargetCache& rtCache;
	/**
	 * scene data 服务（`record` 每帧读 CPU 侧 `historyEvents()`：首帧 / resize / 相机跳切
	 * 与 TAA、去噪尾、FSR 同一份来源，B2 / V24）。只绑引用，不发 Vulkan 调用。
	 */
	SceneDataService& sceneData;
	/** 全分辨率尺寸（dispatch 覆盖的像素数 / push 越界守卫）。 */
	vk::Extent2D fullExtent{};
	/** 上一帧四张历史图的 generation 快照（两张 reservoir + 两张表面历史；任一代变 = 换代；
	 *  精确逐元素比较，实现 = `history_events.cppm::historyGenerationAdvanced`）。 */
	HistoryGenerationEpoch<6> histEpoch{};
	/** 自持帧号（随机数哈希的时间输入；与 initial 的乘数分开）。 */
	uint32_t frameIndex = 0;
	/** 上一帧的 DI 灯身份 hash（0 = 还没有上一帧；变化 ⟹ 本帧 historyValid = 0）。 */
	uint32_t lastDiLightHash = 0u;
	/** 历史年龄上限（push；不读配置、不写默认值——唯一来源在装配层）。 */
	uint32_t maxHistoryLength = 20;
	/** C2b：bias correction mode（0 = Basic 默认，2 = Raytraced；pairwise 不适用本 pass）。 */
	uint32_t biasCorrectionMode = 0u;
	/** `rtgi_di_temporal.comp` 的 shader object（门关 = 空）。 */
	std::optional<vk::raii::ShaderEXT> shader;
};

/**
 * `rtgi_di_spatial` 的节点体（Stage 4b）：同帧空间复用（标准 DI 默认 1 邻居 / 半径 32）。
 *
 * 输入 = temporal 输出的 `rtgi_di_tmp_res0/1` sampled + depth/normal/albedo/metalrough +
 * DI 灯 buffer + **自有**邻居偏移表；输出 = `rtgi_di_spatial_res0/1` storage。
 *
 * 🔴 **0 射线**（可见性由 final 对最终样本追一根）；无 Jacobian / bias correction / MIS
 * （与 GI spatial 的几处刻意不同写在这个类的实现与 shader 文件头）。
 * 🔴 偏移表是**自有 GPU 资源**：`RestirNeighborOffsetTable` 成员必须声明在 `shader` 之前
 * （析构逆序 ⟹ 先毁 shader、再毁 buffer；反过来描述符里的 BDA 会指向已归还内存）。
 * 门关 = 构造首行早退（零分配、零偏移表）。
 */
export class RtgiDiSpatial final : public ComputePassBody {
public:
	/**
	 * @param device      设备层
	 * @param resources   资源层（descriptor heap 尺寸 + compute 访问日志 + 偏移表的槽）
	 * @param rtCache     RT 缓存（tmp 的 sampled 槽 + spatial 的 storage 槽）
	 * @param sceneData   scene data 服务（binding 22 头区）
	 * @param depthSlot   主深度图采样槽
	 * @param normalSlot   gbuffer_normal 采样槽
	 * @param albedoSlot   gbuffer_albedo 采样槽（材质相似 + target）
	 * @param metalroughSlot gbuffer_metalrough 采样槽
	 * @param diLightSlot Stage 2 的 DI 灯 buffer storage 槽（只读）
	 * @param renderExtent 渲染网格（全分辨率）
	 * @param tlasSlot     **当前** TLAS 的堆槽（C2b mode 2 的邻居面可见性；复用烘焙的 AS 描述符）
	 * @param pairwise     bias correction mode：false = Basic（规格默认，§5.1），true = Pairwise
	 *                     （配置 `rtgi.di_pairwise`；与 raytraced 互斥）
	 * @param raytraced    bias correction mode 2（配置 `rtgi.di_raytraced`；Basic 代数 + 当前 TLAS
	 *                     的邻居遮挡剔除）
	 * @param enabled     门位（= 配置 `rtgi.di` **且**图事实 `rtgiDiDecorated`）
	 * @throw std::runtime_error 门开时：RT ensure / 偏移表创建 / makeMappedCompute 失败
	 */
	RtgiDiSpatial(DeviceContext& device, Resources& resources, RenderTargetCache& rtCache,
		SceneDataService& sceneData, uint32_t tlasSlot, uint32_t depthSlot, uint32_t normalSlot,
		uint32_t albedoSlot, uint32_t metalroughSlot, uint32_t positionSlot,
		uint32_t diLightSlot, vk::Extent2D renderExtent, bool pairwise, bool raytraced,
		bool enabled);

	/** 录一次 `rtgi_di_spatial` dispatch。 */
	void record(vk::raii::CommandBuffer& cmd, const RgPassPlan& pass,
		const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
		vk::Extent2D renderExtent) override;

private:
	/** 全分辨率尺寸（dispatch 覆盖的像素数 / push 越界守卫）。 */
	vk::Extent2D fullExtent{};
	/** 自持帧号（邻居起点与选中随机数的哈希输入）。 */
	uint32_t frameIndex = 0;
	/** bias correction mode（0 = Basic 默认，1 = Pairwise；配置 `rtgi.di_pairwise`）。 */
	uint32_t biasCorrectionMode = 0u;
	/**
	 * 邻居偏移表（8192 项 = 64 KiB，host-visible + BDA + 堆槽号，构造期写一次）。
	 * 🔴 **必须声明在 `shader` 之前**：析构按声明逆序 ⟹ 先毁 shader object、再毁 buffer。
	 * 门关 = 默认构造的空持有者（零分配）。
	 */
	RestirNeighborOffsetTable neighborOffsets;
	/** `rtgi_di_spatial.comp` 的 shader object（门关 = 空）。 */
	std::optional<vk::raii::ShaderEXT> shader;
};

}  // namespace Knodax
