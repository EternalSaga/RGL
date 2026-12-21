module;
#include <vulkan/vulkan.h>  // vk::ImageLayout / vk::raii 句柄类型的 C 面
export module point_evssm_shadow;

/**
 * point_evssm_shadow —— 点光 EVSSM 的 GPU 侧：**立方体面深度图集 → 透视线性距离矩 mip 链**
 *（I2 Phase 3b；docs/I2_混合阴影_plan.md §3.3 第 2/3 条）。
 *
 * ## 为什么是一个独立模块（拆的判据 = 职责边界）
 * 本模块只拥有「点光矩图这条图外 compute 链」：深度图集的渲染、布局转移、矩派生、逐级
 * 降采样。它不选灯（render_list_point_shadow 的事）、不决定策略（PointShadowPolicy 的事）、
 * 不采样阴影（E3 的采样 helper 的事）。失效形态 = 矩图错（半影系统性偏亮/偏暗、面接缝），
 * 与选灯错（灯影整个错位）不同轴。
 *
 * ## 资源形态（RT 缓存托管，本模块不私有图）
 * · `point_evssm_depth`：D32 单 mip 图集，depth attachment + sampled（矩派生读）；
 * · `point_evssm_moments`：RGBA16F 多 mip，每 mip 一枚 storage 描述符 + 全 mip 采样的
 *   预发号槽（`momentsSampleSlot`，调用点在构造前发号；未来采样条目若在装配期烘它，
 *   发号必须提前到启动期）。矩图全程 GENERAL，帧内零布局转移。
 *
 * ## 门
 * Renderer 只在 `point_shadows` 为 evssm/hybrid、且编译图里有 `point_shadow` pass 时构造本
 * 对象（`pointEvssmPreFrame`）。off/rt/rt_ssp = 恒 nullptr ⟹ 零命令零分配（逐位红线）。
 */
import rlstd;
import rlvk;
import vk_device;
import vk_resources;      // kEvssmExponent 默认值 / 描述符堆
import render_target_cache;  // RtAttachment（深度图集句柄与逐 mip 描述符）
import scene_data;        // SceneDataService::pointShadowFaceSlot（binding 74）
import shader_registry;   // recordFrame 的管线映射（pointFaceEntryFor）
import state_kit;         // 阴影 pass 的动态状态
import frame_draw_list;   // FrameDrawList（face 段 + PointShadowFaceBlock）
import offgraph_sync;     // 矩链级间边的发射账
import point_evssm_layout;  // pointEvssmAtlasLayout
import render_graph;      // RgPassPlan（graphHasPointShadowPass 的入参）
import pass_vocabulary;   // kPointShadowState（挂点状态名，不写字面量）

namespace RGL {

/**
 * 编译图里有没有 `point_shadow` pass（点光 EVSSM 的唯一挂点）。
 *
 * 两个消费者**必须**同吃这一条：`Renderer::pointEvssmPreFrame`（构造判据）与帧末
 * `pointEvssm` 同步门位（对象在场但 pass 被动态撤掉时不能要求发射）。各写一份
 * `any_of(state == "point_shadow")` 时，图重编译撤掉 pass 会让门位每帧假阳性。
 * @param passes 编译图的 pass 计划
 * @return true = 至少一个 pass 的 state 是 point_shadow
 */
export [[nodiscard]] inline bool graphHasPointShadowPass(std::span<const RgPassPlan> passes) {
	return std::ranges::any_of(passes,
		[](const RgPassPlan& pass) { return pass.state == kPointShadowState; });
}

/**
 * 点光 EVSSM 矩链（图外 compute；构造于 `Renderer::pointEvssmPreFrame`，录制于
 * `Renderer::pointShadowPassPre` 的 point_shadow 挂点）。
 */
export class PointEvssmShadow {
   public:
	/**
	 * 构造 = 向 RT 缓存按规格 ensure 两张图 + 一次性矩图布局转移 + 建 compute shader object。
	 *
	 * @param vkDevice 设备层（命令池 / 队列 / 一次性提交）
	 * @param resources descriptor heap（槽 / compute 访问日志）
	 * @param rtCache  offscreen RT 缓存（深度图集与矩图的持有者；本模块只有句柄与槽号）
	 * @param sceneData scene data 服务（binding 74 的子范围槽）
	 * @param maxLights 图集灯预算（调用方已取策略值；内部再夹到契约上限）
	 * @param faceResolution 单面边长（2 的幂，配置层已校验）
	 * @param exponent EVSM 指数 c（策略 evssm_exponent；无字面量）
	 * @param momentsSampleSlot 矩图全 mip 采样槽（`Resources::ensurePointEvssmSampleSlot`
	 *        预发号；缓存只往同槽写真描述符）
	 * @param sync 图外同步发射账（构造期申报矩链级间边的应发次数 = mipLevels−1）
	 */
	PointEvssmShadow(RGL::DeviceContext& vkDevice, RGL::Resources& resources,
		RGL::RenderTargetCache& rtCache, RGL::SceneDataService& sceneData, uint32_t maxLights,
		uint32_t faceResolution, float exponent, uint32_t momentsSampleSlot,
		OffGraphSync& sync);

	/**
	 * 本帧录制（point_shadow pass 之前、pass 外）：选中灯非空时
	 * 深度图集布局转移 → 整幅 clear → 逐灯逐面 beginRendering + shadow 状态 + face draw
	 * → 深度转 SRO → 矩派生 dispatch → 逐级降采样 → 全局 compute→图读者屏障。
	 * 无选中灯 = 一条命令都不发（采样端回退 RT）。
	 * @param cmd 本帧命令缓冲（heap 已绑定）
	 * @param list 本帧绘制列表（`pointShadowFaces` / `pointShadowSegment`）
	 * @param registry 管线条目表（face 克隆映射）
	 * @param stateKit pass 动态状态（shadow 状态 + edS3 能力门）
	 */
	void recordFrame(vk::raii::CommandBuffer& cmd, const FrameDrawList& list,
		ShaderRegistry& registry, StateKit& stateKit);

	/**
	 * 本帧是否有灯进了图集（= 矩链该不该跑）。
	 *
	 * 判据 = `PointShadowFaceBlock::lightParams[slot].w > 0.5`（选灯端写下的 selected 标志，
	 * 是**输入事实**而不是"刚才录过没有"）。`recordFrame` 与帧末同步对账的 `pointEvssm`
	 * 门位**同吃这一条**：各写一份时"门开着却 0 次发射"与"真的没灯"分不开，护栏会假阳性。
	 * @param list 本帧绘制列表
	 * @return true = 至少一盏灯的 6 个面要渲
	 */
	[[nodiscard]] bool hasSelectedLights(const FrameDrawList& list) const;

	/** @return 矩链级数（含 mip0；消费端 maxMipLevel = 本值−1）。 */
	[[nodiscard]] uint32_t getMipLevels() const { return mipLevels; }
	/** @return 矩图全 mip 采样槽（构造前由调用点发号；见 ensurePointEvssmSampleSlot）。 */
	[[nodiscard]] uint32_t getMomentsSlot() const { return sampleSlot; }

   private:
	/**
	 * 深度图集半边：布局转移（首帧 UNDEFINED，之后 SRO → DEPTH_ATTACHMENT）→ 整幅 clear
	 * → 逐选中灯逐面 beginRendering + shadow 动态态 + face draw → 深度转 SRO（矩派生读）。
	 * @param cmd 本帧命令缓冲
	 * @param list 本帧绘制列表（face 段）
	 * @param registry 管线条目表（face 克隆映射）
	 * @param stateKit 动态状态（shadow 状态 + edS3 能力门）
	 */
	void recordDepthAtlas(vk::raii::CommandBuffer& cmd, const FrameDrawList& list,
		ShaderRegistry& registry, StateKit& stateKit);
	/**
	 * 逐选中灯 × 6 面录 face tile（beginRendering(tileRect, clear) + shadow 动态态 +
	 * 逐 draw 的 point-face 管线重放 + endRendering）。
	 * @param cmd 本帧命令缓冲
	 * @param list 本帧绘制列表（face 段）
	 * @param registry 管线条目表（face 克隆映射）
	 * @param stateKit 动态状态（shadow 状态 + edS3 能力门）
	 */
	void recordFaceTiles(vk::raii::CommandBuffer& cmd, const FrameDrawList& list,
		ShaderRegistry& registry, StateKit& stateKit);
	/**
	 * 矩链半边：mip0 矩派生 dispatch → 逐级降采样（级间边 `point_evssm_moments_chain`）
	 * → 全局 compute 写 → 图读者（graphics + compute）读屏障。
	 * @param cmd 本帧命令缓冲
	 */
	void recordMomentsChain(vk::raii::CommandBuffer& cmd);

	/// 图外同步发射账（Renderer 持有，生命周期覆盖本模块）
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
	RtAttachment* depthRt = nullptr;  ///< 深度图集在 RT 缓存里的节点（地址稳定）
	vk::ImageLayout depthLayout = vk::ImageLayout::eUndefined;  ///< 深度图当前布局（跨帧追踪）
	std::optional<vk::raii::ShaderEXT> momentsShader;  ///< point_evssm_moments.comp
	std::vector<vk::raii::ShaderEXT> downShaders;  ///< index = level−1（复用的 evssm_downsample.comp）
};

}  // namespace RGL
