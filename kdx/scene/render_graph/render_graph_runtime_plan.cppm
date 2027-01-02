export module render_graph_runtime_plan;

import kdxstd;
import render_graph;            // RgGraphDesc / RgAttachmentDesc / 契约常量
import render_graph_features;   // RgFeatureCatalog / RgProvenance / RgResolutionReport
import pass_vocabulary;         // 基础 state 名（选择默认变体）
import shadow_config;           // ShadowMode（shadow 每资产变体）

// S4.5：运行期资源预规划。只放**数据与纯函数**：
//   · 哪些附件要在启动期常驻（reserved 孤儿）；
//   · 哪些 pass 需要按绑定组合建条目变体；
//   · 当前 active 特性应该选哪条变体 state；
//   · 把 reserved 附件补进 provenance。
// 不 import ShaderRegistry、不碰设备；条目构建表在 kdxframe（见设计稿 §3.4）。
//
// 🔴 本模块不另写一份“特性 → 附件”的真相源：`builtinRuntimeResourcePlan()` 的每个名字都必须
// 在目录的 `providesAttachments` 里，测试负责对账。计划实际产出的附件也由测试与表逐字段比。

namespace Knodax {

/** 需要变体条目的 pass 角色（只列会改变绑定表的角色）。 */
export enum class RgPassRole : uint8_t {
	light = 0,      ///< deferred light（IZB × contact × point）
	tonemap,        ///< 成片 tonemap（色链终点）
	taa,            ///< TAA（上游色）
	aoApply,        ///< AO 施加（上游色）
	ssrTrace,       ///< SSR trace（固定输入）
	ssr,            ///< SSR apply（固定输入）
	velocity,       ///< 速度场（固定输入）
	ao,             ///< SSAO（固定输入）
	rtao,           ///< RTAO（固定输入）
	contactShadow,  ///< 接触阴影（固定输入）
	pointShadow,    ///< 点光阴影（固定输入）
	picking,        ///< object-id（固定输入）
	highlight,      ///< 高亮（固定输入）
};

/** 色链终点（决定 tonemap / taa / ao_apply 的绑定目标）。 */
export enum class RgColorChainEnd : uint8_t {
	sceneHdr = 0,  ///< light 的原始成片
	ssrApplied,    ///< SSR 合成后的成片
	taaOut,        ///< TAA 时域滤波后的成片
	aoApplied,     ///< AO 施加后的成片
	fsrOut,        ///< FSR 上采样输出（外部模块）
	waterOut,      ///< 水面 v0 compute 输出（P1-E1 起是后处理链尾、tonemap 之前）
	vfxOut,        ///< VFX 粒子绘制输出（P1：water 之后、bloom 之前，tonemap 之前）
	bloomOut,      ///< HDR bloom 输出（G1：water 之后、tonemap 之前的最后一段）
};

/** 一个条目变体的键。只保留会改变绑定表的轴；其他差异仍由 pass.state 的默认档表达。 */
export struct RgEntryVariantKey {
	RgPassRole role = RgPassRole::tonemap;  ///< pass 角色
	RgColorChainEnd color = RgColorChainEnd::sceneHdr;  ///< 色链终点
	bool izb = false;            ///< light 的 IZB 变体
	bool contactShadow = false;  ///< light 的接触阴影绑定变体
	bool pointShadow = false;    ///< light 的点光阴影绑定变体
	std::optional<ShadowMode> shadow;  ///< shadow 每资产变体的档（fullscreen 变体为空）
	///< 接触阴影 pass 自己的档（ss/rt）：nullopt 与 screenSpace 同为 base 名，
	///< rayTraced 才带 `_rt` 后缀。**只改条目名**，pass.state 恒为基础名。
	std::optional<ContactShadowMode> contactMode;
};

/** 一个已规划好的 fullscreen 条目变体。 */
export struct RgEntryVariant {
	RgEntryVariantKey key;   ///< 键
	std::string stateName;   ///< 图上的 pass.state，也是 ShaderRegistry 的条目名
	std::string specName;    ///< 管线规格名（多数同 SPV，light_izb/shadow 才换）
};

/** 一个提前规划好的图像附件。 */
export struct RgReservedAttachment {
	RgAttachmentDesc desc;       ///< 附件声明（名字/格式/缩放/是否历史）
	std::string ownerFeature;    ///< 拥有它的特性 id（reserved 且未 active 时的归属）
	bool resident = true;        ///< S4.5a 只实现 true；lazy 放 S4.5b
};

/** 运行期资源表：附件 + fullscreen 变体 + shadow 档。 */
export struct RgRuntimeResourcePlan {
	std::vector<RgReservedAttachment> attachments;  ///< 启动期常驻的图像附件
	std::vector<RgEntryVariant> entryVariants;      ///< fullscreen 条目变体
	std::vector<ShadowMode> shadowVariants;         ///< shadow 每资产变体的档
};

/** 当前 active 特性选出的六个变体 state（其余 pass 用默认 state）。 */
export struct RgVariantSelections {
	std::string light = "light";
	std::string tonemap = "tonemap";
	std::string taa = "taa";
	std::string aoApply = "ao_apply";
	///< 接触阴影条目的 state 名（base = contact_shadow，rt = contact_shadow_rt）。
	std::string contactShadow = "contact_shadow";
	std::string pointShadow = "point_shadow";  ///< 点光阴影条目（只有基础一档）
};

/**
 * 变体键 → pass.state / 条目名。默认键必须等于现有 state（出厂图逐位不变）。
 * @param key 变体键
 * @return 稳定的 state 名
 */
export std::string variantStateName(const RgEntryVariantKey& key);

/**
 * 内建资源表（声明与契约见模块头）。名字全部吃 render_graph 的契约常量。
 * @return 资源表值
 */
export RgRuntimeResourcePlan builtinRuntimeResourcePlan();

/**
 * 按当前生效特性 + 本次装配的常驻资源选 fullscreen 变体 state。
 * 规则：FSR 走基础 state（旧零拷贝路径，S4.5a 不拆）；否则 AO 施加大于 TAA 大于 SSR
 * 大于 scene_hdr，且只有 `RgResidency` 里已经建好的链才允许选对应变体。
 * @param activeFeatures 生效特性 id（`RgResolutionReport::activeFeatures`）
 * @param residency 本次装配的常驻资源快照
 */
export [[nodiscard]] RgVariantSelections selectVariantStates(
	std::span<const std::string> activeFeatures, const RgResidency& residency);

/**
 * 把选出的变体 state 落到图上。只改 pass.state，不改名字/输入/输出/storeOp。
 * @param desc 当前工作图（原地改 state）
 * @param selections 选择结果
 */
export void applyVariantStates(RgGraphDesc& desc, const RgVariantSelections& selections);

/**
 * 把**装配层不知道的应用事实**补进常驻快照——这是它的唯一补点，不许在别的调用点再补。
 *
 * 缝 = 生命周期阶段：装配发生在烘焙之前，而 `tlas`（烘焙产物）、FSR 模块与 rtao / 实时 GI
 * 节点体都在 `assembleBackEnd` 里构造，装配层无从得知；调用方必须在 Renderer 装配完成后、
 * 把 seed 交给图编辑服务之前，且只在 main 的同一处调用本函数。
 *
 * 只碰四枚键：`tlas` = tlasPresent，`fsrModule` = fsrUsable，`rtao` / `rtgiRealtimeModule`
 * 分别看 activeFeatures 是否含 `ao.rtao` / `gi.realtime`（这两条只在此刻已落图，启动会抛）。
 * 其余键（`taaChain` / `ssrChain` / `aoApply` / `velocity` / `contactShadow` /
 * `pointShadow` / `shadowVariants` / `izb` / `evssmModule` / `pickingService`）由装配层的
 * `residencyFor` 给，这里一律不碰。纯函数：只改传入的快照，不读全局配置/设备。
 *
 * @param[in,out] residency 待补齐的常驻快照（装配层产物）
 * @param activeFeatures 本次装配的生效特性 id（`RgResolutionReport::activeFeatures`）
 * @param tlasPresent 启动期 TLAS 是否真的建好（烘焙槽在场）
 * @param fsrUsable FsrUpscaler 是否真的接进图（Renderer 装配后才可信）
 */
export void completeResidencyFromAppFacts(RgResidency& residency,
	std::span<const std::string> activeFeatures, bool tlasPresent, bool fsrUsable);

/**
 * 给 `buildProvenance` 的 unknown 附件补 reserved 归属：
 * 资源表里的名字 + 未 active 的特性 = owner=feature、reserved=true；
 * 若该名字的提供者当前 active，则归给那个 active 实现。
 * @param provenance 待补的归属表（原地改）
 * @param plan 资源表
 * @param catalog 特性目录（查 active 提供者）
 * @param report 解析报告（读 activeFeatures）
 */
export void annotateReservedProvenance(RgProvenance& provenance,
	const RgRuntimeResourcePlan& plan, const RgFeatureCatalog& catalog,
	const RgResolutionReport& report);

}  // namespace Knodax