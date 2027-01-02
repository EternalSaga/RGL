module;
/**
 * render_feature_body_map —— 渲染特性 / pass 节点体登记点的**覆盖分类表**（kdxbase core，纯数据）。
 *
 * ## 这条职责是什么（不是第二份 pass 名单）
 *
 * state / pass 名的**真相源** = `pass_vocabulary`（内建 `kComputePassStates` / `kGraphicsPassStates`）
 * + 已注册扩展词表（`graphExtensionComputePassStates`）与 `render_graph_features` 的目录函数
 * `builtinFeatureCatalog()`（每个 implementation 的 `providesPasses` / `providesPassPrefixes`）。本模块**只**记录一件事：
 *   「目录里的这枚 provider 的节点体登记，阶段 3b 是已经接进静态钩子表，还是仍由 main:scene
 *     直接调 register*，抑或该 state 是目录未申报但显式登记的豁免状态」。
 * 供 `tests/test_render_feature_hooks.cppm` 做「词表 ↔ 目录 ↔ 登记分类」覆盖对账：
 *  - `kHookedRenderFeatureIds`   = 阶段 3b 已迁入 `kRendererFeatureHooks[]` 静态表的 implementation id；
 *  - `kLegacyRenderFeatureIds`   = 仍由 main:scene 直接 register*、**已有 body 注册但本阶段不迁**的 id；
 *  - `kCatalogExemptStates`      = 词表里确实没有 catalog provider 的 state 的**显式**豁免名单
 *    （不是 plan-only 口袋；唯一条目 `upscale` 是 vendor 对照单节点，body 由 legacy 路径注册）。
 *
 * 两张 id 清单都必须是显式子集（不许静默漏网）：`test_render_feature_hooks` 断言
 *  ① 每个 compute/graphics state 至少被一张清单里的 provider 提供，或在豁免名单里；
 *  ② 每个列出的 id 都在目录里存在；两清单无交集无重复；
 *  ③ 源码树静态表 `kRendererFeatureHooks[]` 的 `.featureId` 集合 == `kHookedRenderFeatureIds`。
 *
 * 本模块只 import kdxstd（零设备、零 Vulkan 类型）；不是 pass 名单，不要在别处消费它做图判断。
 */
export module render_feature_body_map;
import kdxstd;

namespace Knodax {

/**
 * 阶段 3b 已迁入静态钩子表（`main:subsystems` 的 `kRendererFeatureHooks[]`）的目录 implementation id。
 * 顺序不承载装配契约（表序 = 原 main:scene 中这批注册的相对顺序，见 `rendererFeatureHooks` 定义）。
 */
export inline constexpr std::array<std::string_view, 10> kHookedRenderFeatureIds{{
	"shadow.evssm",
	"shadow.izb",
	"point_shadows.evssm",
	"hi_z",
	"di.raster",
	"ao.gtao",
	"gi.ssgi",
	"diagnostics.material_debug",
	"meshlet_cull",
	"upscale.train",
}};

/**
 * 仍由 `main:scene` 直接调 register* 的目录 implementation id（**已有节点体注册但本阶段不迁**）。
 * 这些不是"没有注册"，而是节点体登记尚未搬进静态钩子表；阶段 3b 搬了九项，阶段 4b 把
 * `upscale.train` 迁入 `kdxsub_training` 后也搬进静态钩子表（`kHookedRenderFeatureIds`）。
 *
 * 未列入本表 / 上表的 provider 说明（按实际核实）：
 *  - `point_shadows.hybrid` 与 `point_shadows.evssm` 共用同一对图内节点体（face graphics +
 *    moments compute）与同一注册回调（`registerPointEvssmPasses` 按图事实判据登记），
 *    静态表只挂 `point_shadows.evssm` 一条 provider（同一回调挂两条 = 第二次 add 重名 throw）⟹
 *    hybrid 的节点体登记由已 hooked 的 evssm provider 覆盖，不另列；
 *  - `aa.fsr` 覆盖自家 8 段 `upscale_*`（vendor 单节点 `upscale` 是显式豁免，见下）；
 *  - `gi.realtime` 前缀覆盖 `rtgi_*`/`restir_*`，`di.restir` 前缀覆盖 `rtgi_di_*`；
 *  - 只提供全屏 / mesh 档 pass（`aa.taa`、`ssr`、`velocity`、`velocity_skinned`、`ao.rtao`、
 *    `shadow.none/csm/pcss`、`contact_shadow.*`、`point_shadows.rt/rt_ssp/off`、`ao_apply`、
 *    `rtgi.bake`、`rtgi.dynamic_tlas`、`diagnostics.picking/highlight`）或纯开关实现（`aa.off`、
 *    `gi.baked`、`shadow.*` 行为档等）不在本表——它们的 pass 走 ShaderRegistry 固定全屏条目 /
 *    drawMesh，不是 ComputeRegistry / GraphicsRegistry 的节点体登记。
 */
export inline constexpr std::array<std::string_view, 7> kLegacyRenderFeatureIds{{
	"aa.fsr",
	"gi.realtime",
	"di.restir",
	"water",
	"bloom",
	"vfx",
	"material.transmission",
}};

/**
 * 显式豁免的 state 名（确实无 catalog provider 提供，逐条注原因）。
 *
 * 当前唯一一条：
 *  - `upscale`：阶段 1 vendor 黑盒单节点对照路径（`planUpscale` / `FsrPassBody`，由
 *    `main:fsr_node` 的 `registerFsrBody` 按 `kUpscaleState` 图事实分支登记；**不是**
 *    plan-only——body 确实存在，只是 legacy 路径注册），不在目录任一 implementation 的
 *    providesPasses 申报面里（`aa.fsr` 只申报默认自家 8 段 `upscale_*`）；该 pass 只在显式
 *    对照图 / 测试图出现，生产 plan 不落，故按显式豁免记账而不是塞进某 id。
 */
export inline constexpr std::array<std::string_view, 1> kCatalogExemptStates{{
	"upscale",
}};

}  // namespace Knodax
