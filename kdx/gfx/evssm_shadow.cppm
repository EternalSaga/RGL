module;
#include <glm/glm.hpp>
export module evssm_shadow;

import kdxstd;
import kdxvk;
import vk_device;
import vk_resources;
export import pass_vocabulary;  // kEvssmMipLevels / kEvssmMomentsAttachment（单源常量）
import render_target_cache;  // 矩图托管：RT 缓存规格入口（多 mip + 多描述符 + 预发号）
import offgraph_sync;  // 批次 B1b：图外同步发射账（barrier 由边表物化，本模块不写 mask）

namespace Knodax {

// kEvssmMipLevels 已迁到 pass_vocabulary（经上面的 export import 转出，单一来源）。

/** 矩图在图里的附件名 / RT 缓存 key（= kEvssmMomentsAttachment 的别名，不写第二份字面量）。 */
export inline constexpr std::string_view kEvssmMomentsName = kEvssmMomentsAttachment;

/**
 * EVSSM 软阴影的矩图数据层（批 11.6d；docs/evssm_plan.md §4.1 C 方案；轨道 D2a 图内化）。
 *
 * 矩链是图内 `evssm_moments` compute 节点（plan = `planShadowEvssm`，body =
 * `EvssmMomentsBody`）：阴影图集 D32 → RGBA16F 矩图 mip0（Filament 矩组
 * z=exp(c·(2d−1))）→ 7 级 per-tile box 降采样链。图拥有附件规格（多 mip / usage /
 * 描述符链）、布局追踪、compute↔light 的 barrier 与 face/shadow 边的排序；本模块只拥有
 * compute shader object、push、dispatch 与**mip 级间链边**（`evssm_moments_chain`）。
 *
 * 矩图资源形态（RT 缓存托管，本模块**不持有任何 GPU 资源**）：图 / 视图 / 描述符 /
 * heap 槽全在 RenderTargetCache 侧；构造期由节点体把共享工厂的图附件声明经
 * `graph_rt_spec::rtSpecFor` 转成 `RtAttachmentSpec` 传入，本模块按同一份规格 ensure
 * （启动期首建，拿到逐 mip storage 槽与预发 sampled 槽），**不再自拼规格、不再做一次性
 * Undefined→General 布局转移**（布局链由图的 barrier 计划产生）。
 *
 * 生命周期 = 装配层 `registerEvssmMoments` 在终图有 `evssm_moments` pass 时构造；
 * **门关 = 本对象根本不被构造**（逐位旁路红线）⟹ 矩图（2048²×8 mip RGBA16F）只在门开时存在。
 *
 * 描述符铁纪律（2026-10-01 用户拍板）：全部 Resources descriptor heap 用户槽
 * （Runtime 段），老式 DescriptorPool 禁入（docs/DESCRIPTOR_HEAP_SPEC.md）。
 */
export class EvssmShadow {
   public:
	/**
	 * @param vkDevice   设备层
	 * @param resources  descriptor heap（描述符写入 / compute 访问日志）
	 * @param rtCache    offscreen RT 缓存——**矩图的持有者**（本构造按传入规格 ensure，
	 *        拿到图句柄与逐 mip storage 槽号；生命周期由 main 持有，覆盖本模块）
	 * @param mapSize    阴影图集整幅边长（2048，= kShadowMapSize）
	 * @param cols       级联分块列数（shadowAtlasColumns）
	 * @param exponent   EVSM 指数 c（默认 = kEvssmExponent 唯一权威源；消费端经
	 *        scene data 常量块同源，勿传其他值）
	 * @param shadowMapSlot 阴影图集采样 heap 槽（ensureShadowMapSlot 结果，只读复用）
	 * @param momentsSampleSlot 矩图 sampled 槽（Resources::ensureEvssmSampleSlot 发号，
	 *        binding 15 已 bake 此槽号——规格由节点体用 `rtSpecFor` 预发此号，缓存只往
	 *        同槽写真描述符、不再领号；重建换图重写同槽）
	 * @param momentsSpec 图附件共享工厂 → `graph_rt_spec::rtSpecFor` 的唯一转换结果
	 *        （mip 数 / usage / 描述符链都来自它；本模块不自拼第二份规格）
	 * @param sync 图外同步发射账（批次 B1b：只申报/发射 `evssm_moments_chain` 级间边；
	 *        跨 pass 边由图的布局链承担）。构造期用它申报应发次数 = `mipLevels − 1`。
	 */
	EvssmShadow(Knodax::DeviceContext& vkDevice, Knodax::Resources& resources,
		Knodax::RenderTargetCache& rtCache, uint32_t mapSize, uint32_t cols, float exponent,
		uint32_t shadowMapSlot, uint32_t momentsSampleSlot, const RtAttachmentSpec& momentsSpec,
		OffGraphSync& sync);

	/**
	 * 录一次矩链（`evssm_moments` compute 节点体内）：
	 * moments dispatch（全幅同 tile 布局恒等映射）→ 逐级 box downsample（每级前发级间边
	 * `evssm_moments_chain`，compute→compute）。阴影图 depth→read 与矩图 General→采样 SRO
	 * 的 barrier/布局转换由渲染图的 pass barriers 在节点体前后发出，本模块不再手发跨 pass 边。
	 * 🔴 级间边的 stage/access **不在本模块写**——由 `offgraph_sync` 的 usage 词表物化。
	 * @param cmd pass 循环所在命令缓冲（heap 已绑定）
	 */
	void recordFrame(vk::raii::CommandBuffer& cmd);

	/** 矩图采样槽（全 mip 链 view，布局由图的 pass barrier 转 SRO；= d-2 消费变体 binding 15 烘焙用）。 */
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

}  // namespace Knodax
