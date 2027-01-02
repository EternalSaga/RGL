module;
// main 接口分片（main:contract_pipeline_setup）——从 main.cppm 拆出的声明切片。
// 仅供 main 各分区按需 import；不要再让所有 main:* 分区 import 整个 main
// （那会让每个分区的 import 闭包都背上主接口的全部依赖）。
export module main:contract_pipeline_setup;
import :contract_assets;
import kdxstd;
import render_graph;
import scene_config;
import environment;
import render_target_cache;
import asset_table;
import shader_registry;
import sampler_library;
import vk_resources;
import vk_swapchain;
import shadow_config;

namespace Knodax {


/**
 * BLEND 图元的**装配期对账**（透明混合管线刀2）：有 BLEND 图元而 ① 图里没人画透明段
 * 或 ② 没有 env cubemap ⟹ **抛**（拒启动），两条的症状与"为什么必须早于 C1"的实测
 * 全在定义处注释（main_scene.cppm）。
 * 🔴 调用时序契约 = `uploadEnvironment` 之后、`bakePipelineEntries` **之前**。
 */
export void validateBlendSupport(const UploadedAssets& uploaded, const Environment& env,
	const CompiledRenderGraph& graph);


/**
 * C1：管线条目烘焙（per **unique 模型**——instancing 共享条目；addModelEntry 按
 * (规格,顶点 slot,base/normal/orm/emissive 纹理 slot,sampler slot) 组合去重兜底）。
 * 渲染模式路由（2026-12-24 收敛）：CPU 装载边界解析好的数值 `RenderMode`（sidecar 显式
 * `render_mode` 覆盖 + 物理事实回落）→ resolvePipelineSpecName 按数值查族表；不再有 style/
 * 材质名 pattern 字符串匹配（`material_styles` 兜底已删除）。forward 的 styles 表半边已随刀②.2 删除。
 * DIAG style_dist/tex_dist：per-模型渲染模式/纹理 slot 分布日志。
 * @param rtgiDiffuseSlot 实时 RTGI 的 `rtgi_diffuse` **SAMPLED_IMAGE** 槽（透给 addModelEntry 的
 *        binding 52；transparent 条目 = addModelEntry 路，故本刀必须拿到它）。来源 =
 *        `ensureRtgiDiffuseFullSlot`，🔴 **必须早于本函数**（mapping 烘后不能换槽）；门关 = 1×1
 *        fallback 的槽号（**不是** 0——0 号槽是白纹理那类合法资源，随便指会撞 VVL 描述符类型不符）
 * @param aoSlot AO 可见度（r8_unorm）的 **SAMPLED_IMAGE** 槽（透给 addModelEntry 的 **binding 46**；
 *        `transparent.frag` 自 2026-11-06 起采它，rtao 档乘在 GI 项上）。来源 = `ensureAoSlot`，
 *        🔴 **必须早于本函数**（同 binding 52 那条：mapping 烘后不能换槽）。`ensureAoSlot` 幂等 ⟹
 *        后面 light 条目与 ao/tonemap/taa/ao_apply 条目再 ensure 拿到的是**同一枚**号。
 * @param transmissionColorSlot P2b：透射背景副本的 **SAMPLED_IMAGE** 槽（addModelEntry 的
 *        **binding 55**）。nullopt = `material.transmission` 没落图 ⟹ 条目绑白纹理首槽
 *        （SampleLevel 恒 1.0）；有值 = `ensureTransmissionColorSlot` 的 sampled 槽，
 *        🔴 **必须早于本函数**（同 binding 52/46 的时序契约）。
 * @param pointShadowSlot P2b：点光硬阴影旧 RGBA8 附件的 **SAMPLED_IMAGE** 槽（历史
 *        addModelEntry binding 14；P2-I I1 后 shader 改读 binding 63 可见度 SSBO，参数保留
 *        以兼容既有 descriptor 条目/图形态；SPV 未声明时过滤不烘）。nullopt = 不落图。
 */
export void bakePipelineEntries(UploadedAssets& uploaded, const SceneConfig& scene,
								ShaderRegistry& pipelines, Resources& resources,
								SamplerLibrary& samplers, AssetTable& assets,
								RenderTargetCache& rtCache, uint32_t rtgiDiffuseSlot,
								uint32_t aoSlot, std::optional<uint32_t> transmissionColorSlot,
								std::optional<uint32_t> pointShadowSlot);


/**
 * 克隆管线条目（Phase 10 批 10.5 picking / 10.7 highlight，门 = `diagnostics.picking`
 * 默认关 = 零条目追加）。契约 = **模型条目烘焙完成后立即调用**（克隆只认 modelEntry 位，
 * 天空盒/光等后续条目在不在表内无关）。两个用途同门——高亮依赖点选出结果，单独开高亮
 * 无意义。★0-b2 起自 main() 抽出（main 行数红线 120，装配层预算被簇容器占满；
 * 纯代码搬移零行为变化）。
 */
export void addDiagnosticCloneEntries(ShaderRegistry& pipelines);


/**
 * G-buffer 领槽 + light 条目（Phase 7 D1；批 15.1 前半把领槽条件放宽到
 * `deferredMode || ssrDecorated` 后抽成 helper 控 assembleBackEnd 行数）。
 * 领槽 = ensureDeferredGBufferSlots（幂等，light / ssr 条目复用同一组槽号）；light
 * 条目仅 deferred 建（无 G-buffer 附件的自定义图接不了 light pass，ssr 装饰器的跳过条件 3
 * 也保证 ssrDecorated ⟹ 图里 kGBufferAttachments 契约表全部通道都在 ⟹ 槽可领）。
 * 定义在 main:assets（与 bakePipelineEntries 同属"烘画东西/打光的条目"，且共用
 * evssmMomentsSlotOf 这个幂等发号 helper）；调用点在 main:scene 的 assembleBackEnd。
 * @param rtgiDiffuseSlot 实时 RTGI 的 `rtgi_diffuse_full` SAMPLED_IMAGE 槽（light 条目 binding 52；
 *        来源 = `ensureRtgiDiffuseFullSlot`，与 bakePipelineEntries 拿到的是**同一枚**槽号——两个
 *        条目吃同一组堆槽，36..45 / 48..51 同先例）
 * @param rtgiDiOutSlot ReSTIR DI 直出 `rtgi_di_out` 的 SAMPLED_IMAGE 槽（light 条目 binding 57；
 *        来源 = `ensureRtgiDiOutSlot`（图事实 `rtgiDiDecorated`）或复用 fallback）
 * @param contactShadow 债-178 **接触阴影档位**（三档枚举）。🔴 调用点传的是**图事实与档位的合取**：
 *        图里没落那条 pass（`contactShadowDecorated == false`）就传 `off`，落图了才传配置那一档
 *        ——图事实决定「有没有」，配置只决定「哪一份 SPV」。两个源分开的后果 = 建了一条没有
 *        pass 执行的条目（今天 `contact_shadow.*` plan 的结构化拒绝会先拒启动，两者**暂时**
 *        等价；吃图形态 = 把"暂时等价"变成"结构上不可能不等价"，逐字同 `rtaoTlasSlotOrThrow`
 *        那条纪律）。
 * @param contactTlasSlot 接触阴影 pass 的 TLAS 堆槽（**只有 `rayTraced` 档读**；其余档 = nullopt，
 *        判点在 `main:shadow_slots::contactTlasSlotOrThrow`）。两张阴影 RT 槽由本函数无条件领
 *        （reserved 附件常驻）；基础 light 条目绑白纹理，带 flag 的变体绑真槽。
 * @param assets 资产表（取 1×1 白纹理槽作基础 light 的 binding 17/19 回落）
 * @param pointShadows 前向点光硬阴影档位（调用点传**图事实与档位的合取**，同 contactShadow）
 * @param pointTlasSlot 点 shadow pass 的 TLAS 堆槽（只有 `"rt"` 档读；判点在
 *        `main:shadow_slots::pointShadowTlasSlotOrThrow`）
 * @param hiZSlot 共享 Hi-Z 全 mip sampled 槽（light 条目 binding 85，阶段 3 批 3B）；
 *        nullopt = 未装饰 hi_z ⟹ 绑 1×1 白纹理 fallback（`!diTileListActive()` 一次都不读）
 * @return G-buffer 5 个堆槽号；既非 deferred 也非 ssr 时为空 optional（此时不建 light 条目）
 * @note G-buffer RT 创建失败 → 抛 std::runtime_error
 */
export std::optional<std::array<uint32_t, 5>> gBufferSlotsAndLightEntry(
	Resources& resources, SamplerLibrary& samplers, RenderTargetCache& rtCache,
	Swapchain& swapchain, ShaderRegistry& pipelines, AssetTable& assets, bool deferredMode,
	bool ssrDecorated, uint32_t rtgiDiffuseSlot, uint32_t rtgiDiOutSlot,
	ContactShadowMode contactShadow = ContactShadowMode::off,
	std::optional<uint32_t> contactTlasSlot = {}, PointShadowMode pointShadows = PointShadowMode::off,
	std::optional<uint32_t> pointTlasSlot = {}, std::optional<uint32_t> hiZSlot = {});

}  // namespace Knodax
