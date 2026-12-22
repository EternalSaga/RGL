module;
#include <glm/glm.hpp>
export module evssm_shadow;

import rlstd;
import rlvk;
import vk_device;
import vk_resources;
import render_target_cache;  // 矩图托管：RT 缓存规格入口（多 mip + 多描述符 + 预发号）
import offgraph_sync;  // 批次 B1b：图外同步发射账（barrier 由边表物化，本模块不写 mask）
import pass_vocabulary;  // kEvssmMomentsAttachment（图附件名 = RT 缓存 key，单一来源）

namespace RGL {

/** EVSSM 矩链级数（含 mip0；= 探针口径 11.6c。消费端 maxMipLevel = 本值−1，
 *  scene data shadowEvssm.w 由 render_list 从本常量导出——禁双源写死 7）。 */
export inline constexpr uint32_t kEvssmMipLevels = 8;

/** 矩图在 RT 缓存里的 attachment 名（缓存 key）。与图附件名**同一枚常量**
 *  （`pass_vocabulary::kEvssmMomentsAttachment`）：矩图是 `RgAttachmentKind::externalImage`
 *  ——图只表达逻辑依赖，资源与布局归本模块 ⟹ 两个名字一旦分家，图边指 A 而缓存里是 B，
 *  没有任何机器判据会红（图根本不解析这个资源）。 */
export inline constexpr std::string_view kEvssmMomentsName = kEvssmMomentsAttachment;

/**
 * EVSSM 软阴影的矩图数据层（批 11.6d；docs/evssm_plan.md §4.1 C 方案）。
 *
 * 矩链（IzbShadow 同族编舞，但自下一批收口第 1 刀起**录在渲染图内**的 compute pass 里）：
 * 阴影图集 D32（PCF 同槽只读）→ RGBA16F 矩图 mip0（Filament 矩组
 * z=exp(c·(2d−1))）→ 7 级 per-tile box 降采样链（免 sampler2DArray 的对齐论证
 * = 11.6b）。图只做位置/逻辑依赖（`evssm_moments` 外部图像附件 + compute 节点体），
 * 布局与 barrier 仍归本模块（全程 GENERAL、零 layout 转移）。
 *
 * 矩图资源形态（RT 缓存托管，本模块**不持有任何 GPU 资源**）：图 / 视图 / 描述符 /
 * heap 槽全在 RenderTargetCache 侧，本模块只在构造期把形态申报成一份 RtAttachmentSpec
 * （多 mip + 自定义 usage + 每 mip 一个 storage 描述符 + 一个全 mip 采样描述符）。
 *
 * 生命周期 = 矩链 compute 节点体（`EvssmMomentsBody`）在装配期持有并构造本对象；
 * **门关 = 节点体根本不登记**（逐位旁路红线，同 izb_shadow）⟹ 矩图（2048²×8 mip
 * RGBA16F）也只在门开时存在。
 *
 * 布局策略：矩图全程 GENERAL（探针 /tmp/opencode/evssm_probe 已证 RADV 可行），
 * 帧内零 layout 转移；跨阶段依赖用**全局 stage/access barrier**（无需 image 句柄
 * ——阴影图归属 RT 缓存，本模块只有其 heap 槽）。
 *
 * 描述符铁纪律（2026-10-01 用户拍板）：全部 Resources descriptor heap 用户槽
 * （Runtime 段），老式 DescriptorPool 禁入（docs/DESCRIPTOR_HEAP_SPEC.md）。
 */
export class EvssmShadow {
   public:
	/**
	 * @param vkDevice   设备层
	 * @param resources  descriptor heap（描述符写入 / compute 访问日志）
	 * @param rtCache    offscreen RT 缓存——**矩图的持有者**（本构造按规格 ensure，
	 *        拿到图句柄与逐 mip storage 槽号；生命周期由 main 持有，覆盖本模块）
	 * @param mapSize    阴影图集整幅边长（2048，= kShadowMapSize）
	 * @param cols       级联分块列数（shadowAtlasColumns）
	 * @param mipLevels  矩链级数（8 = 探针口径；含 mip0）
	 * @param exponent   EVSM 指数 c（默认 = kEvssmExponent 唯一权威源；消费端经
	 *        scene data 常量块同源，勿传其他值）
	 * @param shadowMapSlot 阴影图集采样 heap 槽（ensureShadowMapSlot 结果，只读复用）
	 * @param momentsSampleSlot 矩图 sampled 槽（Resources::ensureEvssmSampleSlot 发号，
	 *        binding 15 已 bake 此槽号——本构造把它作为**预发号**写进规格，缓存只往
	 *        同槽写真描述符、不再领号；重建换图重写同槽）
	 * @param sync 图外同步发射账（批次 B1b：barrier 由边表物化，本模块不写 mask 字面量）。
	 *        构造期用它申报 `evssm_moments_chain` 的应发次数 = `mipLevels − 1`——**必须在构造期**，
	 *        录制期申报等于自己出题自己答，那条判据就自证了。
	 */
	EvssmShadow(RGL::DeviceContext& vkDevice, RGL::Resources& resources,
		RGL::RenderTargetCache& rtCache, uint32_t mapSize, uint32_t cols, uint32_t mipLevels,
		float exponent, uint32_t shadowMapSlot, uint32_t momentsSampleSlot, OffGraphSync& sync);

	/**
	 * 矩链录制（由 `EvssmMomentsBody` 在渲染图的 `evssm_moments` compute pass 内调用）：
	 * 边 `evssm_depth_to_compute`（graphics→compute；阴影图的布局转换已由图按 shadow_map
	 * 的 sampleRead 输入发出，本边保留为模块侧的保守执行序）
	 * → moments dispatch → 逐级 downsample（级间边 `evssm_moments_chain`，compute→compute）
	 * → 收尾边 `evssm_moments_to_light`（compute→fragment，light pass 采样前）。
	 * 🔴 三条边的 stage/access **不在本模块写**——由 `offgraph_sync` 的 usage 词表物化，
	 * 本模块只负责"在哪发"（批次 B1b → `docs/compute_调研.md` §7.2）。
	 * @param cmd 节点体的命令缓冲（heap 已绑定）
	 */
	void recordFrame(vk::raii::CommandBuffer& cmd);

	/** 矩图采样槽（全 mip 链 view，GENERAL；= d-2 消费变体 binding 15 烘焙用）。 */
	[[nodiscard]] uint32_t getMomentsSlot() const { return sampleSlot; }
	/** 矩链级数（消费端 maxMipLevel 参数）。 */
	[[nodiscard]] uint32_t getMipLevels() const { return mipLevels; }

   private:
	// 两个 push 布局（EvssmMomentsPush / EvssmDownPush）**不进本接口 unit**：它们是 compute-push
	// 反射管线的产物（generated/compute_push_types_generated.cppm），只被 impl unit import，接口
	// 因此不拖生成物的 GMF 宏面（glm / cstddef）。原先此处是 `struct PushImpl;` 前置声明占位，但
	// PushImpl 从未定义、全仓零引用 = 纯装饰，删；上面那句"布局不进接口 unit"才是它想表达的东西。
	/// 图外同步发射账（批次 B1b；Renderer 持有，生命周期覆盖本模块）
	OffGraphSync& sync;
	DeviceContext* deviceCtx = nullptr;
	Resources* resources = nullptr;
	uint32_t mapSize = 0;
	uint32_t cols = 0;
	uint32_t mipLevels = 0;
	float exponent = kEvssmExponent;  // vk_resources 唯一权威源（scene data 常量块同源下发）
	uint32_t shadowMapSlot = 0;
	uint32_t sampleSlot = 0;  // 全 mip sampled（binding 15）= 矩图采样描述符的预发号
	// 🔴 矩图本体 / 逐 mip storage 槽 / view create info **都不是本模块成员**：它们住在
	// RenderTargetCache 的 map 节点里（节点地址稳定，描述符指针链因此成立）。
	std::optional<vk::raii::ShaderEXT> momentsShader;
	std::vector<vk::raii::ShaderEXT> downShaders;  // index = level−1（level 1..mipLevels−1）
};

}  // namespace RGL
