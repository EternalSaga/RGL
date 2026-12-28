module;
#include <vulkan/vulkan.h>  // vk::ImageLayout / vk::raii 句柄类型的 C 面
export module point_evssm_shadow;

/**
 * point_evssm_shadow —— 点光 EVSSM 的 GPU 侧：**立方体面深度图集 → 透视线性距离矩 mip 链**
 *（I2 Phase 3b；docs/I2_混合阴影_plan.md §3.3 第 2/3 条）。
 *
 * ## 为什么是一个独立模块（拆的判据 = 职责边界）
 * 本模块只拥有「点光矩图这条链」：深度图集的渲染、布局转移、矩派生、逐级降采样。它不选灯
 * （render_list_point_shadow 的事）、不决定策略（PointShadowPolicy 的事）、不采样阴影
 * （E3 的采样 helper 的事）。失效形态 = 矩图错（半影系统性偏亮/偏暗、面接缝），与选灯错
 * （灯影整个错位）不同轴。
 *
 * ## 资源形态（图属 RT，RT 缓存托管；本模块不私有图）
 * · `point_evssm_depth`：图属 depthOffscreen（D32 单 mip 图集，默认 sampled 描述符 SRO），
 *   由 face graphics pass 写、矩链 compute 读；图产布局链/barrier 与 beginRendering depth 条目。
 * · `point_evssm_moments`：图属多 mip offscreen（RGBA16F，每 mip 一枚 storage 描述符 +
 *   全 mip 采样预发号槽）；图产 compute General → point_shadow 采样 SRO 的 barrier。
 * 两枚附件规格来自共享工厂（`pointEvssm*AttachmentDesc`，按策略参数算 atlas/extent/mip）；
 * 构造期用 `compiledAttachmentFromDesc` + `graph_rt_spec::rtSpecFor` 转成 RT 缓存规格 ensure
 * 拿到描述符槽，不自拼第二份规格、不做一次性 layout 转移。
 * 两枚 RT 缓存 key = `pass_vocabulary` 的图附件名常量（同一枚字符串，不各写一份）。
 *
 * ## 门与生命周期（下一批渲染图收口第 3 刀起）
 * 本对象不再是 Renderer 的成员：两个图内节点体（face graphics / 矩 compute）以
 * `std::shared_ptr` 共享它，构造发生在装配期 `registerPointEvssmPasses`，判据 = **终图里
 * 真有两条 point EVSSM pass**。off/rt/rt_ssp 档 = 节点不存在 = 不构造 = 零分配零命令
 * （逐位红线）。对象析构随最后一个节点体（注册表），晚于 Renderer、早于它引用的设备/资源/
 * RT 缓存/同步账。
 */
import kdxstd;
import kdxvk;
import vk_device;
import vk_resources;      // kEvssmExponent 默认值 / 描述符堆
import render_target_cache;  // RtAttachment（深度图集句柄与逐 mip 描述符）
import scene_data;        // SceneDataService::pointShadowFaceSlot（binding 74）
import shader_registry;   // recordFaceTiles 的管线映射（pointFaceEntryFor）
import state_kit;         // 阴影 pass 的动态状态
import frame_draw_list;   // FrameDrawList（face 段 + PointShadowFaceBlock）
import graphics_registry; // GraphicsPassTargets::depth（图解析好的深度目标）
import offgraph_sync;     // 矩链级间边的发射账
import point_evssm_layout;  // pointEvssmAtlasLayout
import pass_vocabulary;   // kPointEvssm* 名字常量（图附件名 = RT 缓存 key，单一来源）
import render_graph;      // RgPassPlan + graphHasPassState（帧末同步门位）

namespace Knodax {

/**
 * 本帧是否有灯进了点光 EVSSM 图集（= 矩链该不该跑）。
 *
 * 判据 = `PointShadowFaceBlock::lightParams[slot].w > 0.5`（选灯端写下的 selected 标志，
 * 是**输入事实**而不是"刚才录过没有"）。face / 矩两个节点体与帧末同步对账的 `pointEvssm`
 * 门位**同吃这一条**：各写一份时"门开着却 0 次发射"与"真的没灯"分不开，护栏会假阳性。
 *
 * 为什么是自由函数而不是成员：帧末门位由 Renderer 求值，它不再持有本对象；灯预算来自
 * 策略（`PointShadowPolicy::evssmMaxLights`，解析期已校验 ≤ 契约上限）。
 * @param list 本帧绘制列表
 * @param maxLights 图集灯预算
 * @return true = 至少一盏灯的 6 个面要渲
 */
export [[nodiscard]] bool pointShadowHasSelectedLights(const FrameDrawList& list,
	uint32_t maxLights);

/**
 * 帧末 `RgSyncGate::pointEvssm` 门位：**图事实 ∧ 输入事实**。
 *
 * 图事实 = 终图里有 `point_evssm_moments` compute pass（两枚节点体只在它成立时登记）；
 * 输入事实 = 本帧有点光灯入选图集（`pointShadowHasSelectedLights`，与两枚节点体的早退
 * 同一条表达式）。刻意**不**判「对象在不在场」或「刚才录过没有」：前者在运行期撤 pass 后
 * 仍为真（假阳性），后者让对账自证。
 * @param passes 终图 pass 计划
 * @param list 本帧绘制列表
 * @param maxLights 图集灯预算（策略值）
 * @return true = 矩链边本帧应有发射
 */
export [[nodiscard]] bool pointEvssmSyncActive(std::span<const RgPassPlan> passes,
	const FrameDrawList& list, uint32_t maxLights);

/**
 * 点光 EVSSM 的数据层（深度图集 + 矩图 + compute shader objects）。
 *
 * 由 `PointEvssmFaceBody`（graphics）与 `PointEvssmMomentsBody`（compute）共享；
 * 两段录制各是本类的一枚公开成员函数，图只拥有两条 pass 的位置与附件依赖。
 */
export class PointEvssmShadow {
   public:
	/**
	 * 构造 = 用共享工厂的图附件规格转 `rtSpecFor`，向 RT 缓存按规格 ensure 两张图（启动期
	 * 首建拿到描述符槽）+ 建 compute shader object（不做一次性 layout 转移；布局链归图）。
	 *
	 * @param vkDevice 设备层（命令池 / 队列）
	 * @param resources descriptor heap（槽 / compute 访问日志）
	 * @param rtCache  offscreen RT 缓存（深度图集与矩图的持有者；本模块只有槽号）
	 * @param sceneData scene data 服务（binding 74 的子范围槽）
	 * @param maxLights 图集灯预算（调用方已取策略值；内部再夹到契约上限）
	 * @param faceResolution 单面边长（2 的幂，配置层已校验）
	 * @param exponent EVSM 指数 c（策略 evssm_exponent；无字面量）
	 * @param momentsSampleSlot 矩图全 mip 采样槽（`Resources::ensurePointEvssmSampleSlot`
	 *        预发号；缓存只往同槽写真描述符）
	 * @param sync 图外同步发射账（构造期申报矩链级间边的应发次数 = mipLevels−1）
	 */
	PointEvssmShadow(Knodax::DeviceContext& vkDevice, Knodax::Resources& resources,
		Knodax::RenderTargetCache& rtCache, Knodax::SceneDataService& sceneData, uint32_t maxLights,
		uint32_t faceResolution, float exponent, uint32_t momentsSampleSlot,
		OffGraphSync& sync);

	/**
	 * **face 深度图集半边**（`point_evssm_face` graphics 节点体调；图 barrier 之后）：
	 * 用图解析好的 `GraphicsDepthTarget`（view/layout/loadOp/storeOp/clear）开**唯一一个**
	 * 整幅 dynamic rendering 实例（renderArea = 整幅图集；loadOp clear 清整幅），在实例内
	 * 逐选中灯×6 面设 tile 动态态（`point_evssm_face`，值 = shadow 状态拷贝）+ 重放 face 管线。
	 * 不再自己开合逐 tile render pass、不再手发整幅 clear→面 / 深度→SRO 的 barrier。
	 * 无选中灯 = 一条命令都不发（采样端回退 RT）。
	 * @param cmd 本帧命令缓冲（heap 已绑定）
	 * @param list 本帧绘制列表（`pointShadowFaces` / `pointShadowSegment`）
	 * @param registry 管线条目表（face 克隆映射）
	 * @param stateKit pass 动态状态（face 状态 + edS3 能力门）
	 * @param depthTarget 图解析好的深度附件目标（view/layout/load/store/clear）
	 */
	void recordFaceTiles(vk::raii::CommandBuffer& cmd, const FrameDrawList& list,
		ShaderRegistry& registry, const StateKit& stateKit, const GraphicsDepthTarget& depthTarget);

	/**
	 * **矩链半边**（`point_evssm_moments` compute 节点体调）：scene data copy→本 compute
	 * 读 barrier + mip0 矩派生 dispatch + 逐级降采样（级间边 `point_evssm_moments_chain`）。
	 * depth→SRO、moments General→SRO 的布局/同步由图在 pass 前后发。无选中灯 = 零命令。
	 * @param cmd 本帧命令缓冲
	 * @param list 本帧绘制列表（早退判据与 face 半边同源）
	 */
	void recordMomentsChain(vk::raii::CommandBuffer& cmd, const FrameDrawList& list);

	/**
	 * 本帧是否有灯进了图集（= 上面的自由函数，灯预算取本对象夹过的值）。
	 * @param list 本帧绘制列表
	 * @return true = 至少一盏灯入选
	 */
	[[nodiscard]] bool hasSelectedLights(const FrameDrawList& list) const;

	/** @return 矩链级数（含 mip0；消费端 maxMipLevel = 本值−1）。 */
	[[nodiscard]] uint32_t getMipLevels() const { return mipLevels; }
	/** @return 矩图全 mip 采样槽（构造前由调用点发号；见 ensurePointEvssmSampleSlot）。 */
	[[nodiscard]] uint32_t getMomentsSlot() const { return sampleSlot; }

   private:
	/// 图外同步发射账（装配层持有，生命周期覆盖本模块）
	OffGraphSync& sync;
	DeviceContext* deviceCtx = nullptr;
	Resources* resources = nullptr;
	SceneDataService* sceneData = nullptr;  ///< binding 74 的 UBO 子范围（矩派生读）
	uint32_t maxLights = 0;   ///< 图集灯预算（已夹到契约上限）
	uint32_t faceRes = 0;     ///< 单面边长
	uint32_t cols = 0;        ///< tile 网格列数
	uint32_t atlasSize = 0;   ///< 图集整幅边长 = cols × faceRes
	uint32_t mipLevels = 0;   ///< 矩链级数
	float exponent = kEvssmExponent;  ///< EVSM 指数（构造参数；默认仅作初值）
	uint32_t sampleSlot = 0;  ///< 矩图全 mip 采样槽（预发号）
	uint32_t depthSampleSlot = 0;  ///< 深度图集采样槽（矩派生 binding）
	std::optional<vk::raii::ShaderEXT> momentsShader;  ///< point_evssm_moments.comp
	std::vector<vk::raii::ShaderEXT> downShaders;  ///< index = level−1（复用的 evssm_downsample.comp）
};

}  // namespace Knodax
