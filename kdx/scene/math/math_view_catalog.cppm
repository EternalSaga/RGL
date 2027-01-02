module;
// This file is part of the Knodax math view declaration layer.
//
// math_view_catalog —— 数学视图**图附件声明目录**的纯类型 + 查询接口（kdxscene，零设备）。
//
// ## 为什么住 kdxscene 而不是 kdxbase（拆的判据 = 依赖方向，不是文件余量）
//
// 附件名唯一来源在 kdxscene（`render_graph` 契约：`kGBuffer*` / `kUpscale*Name` /
// `kTraining*Name` / `kUpscaleParamBufferName`）。`kdxbase` 不能向上 import kdxscene，
// 也不允许把名字另抄一份；故目录表（`math_view_catalog:impl` / `:training` 的静态表数据）
// 必须住 kdxscene，仅依赖 kdxbase 的 `math_view` 纯类型向下消费。
//
// ## 覆盖口径（阶段 1 第 3 小步收口）
//
// G-buffer 5 张 Image + upscale 23 物理附件（25 个逻辑视图）+ `upscale_param_buffer`
// Buffer + training 19 张 Image（基础 14 + temporal 5）/ 6 个 Buffer（基础 3 + temporal 3）。
// 静态表数据按职责分住实现分区：G-buffer/upscale 在 `math_view_catalog:impl`，
// training（含 `temporal` 两态 span）在 `math_view_catalog:training`；查询函数搜全部三表。
//
// ## 契约
//
// 判据 = tests/test_math_view_catalog.cppm（校验器全表通过 / viewName 全局唯一 / 与
// `kGBufferAttachments`、`upscaleOwnAttachmentDescs()` 及 `trainingImageAttachmentDescs()`
// 逐字段对账 / 多逻辑视图断言 / 变异红线 M1..M10 见该文件头）。表数据纯静态 constexpr，
// 实现住实现分区（接口瘦身判据 = 表数据不让每个 importer 重新付 BMI 成本）。

export module math_view_catalog;

import kdxstd;
import math_view;

namespace Knodax {

/**
 * 一条 Image 逻辑视图声明（目录表项）。
 * `viewName` 是逻辑视图键（唯一）；多个逻辑视图可共享同一物理附件（`spec.name` 相同，
 * 如 `upscale_spd_mips.shading` / `.luma` 与 `upscale_intermediate_fp16x1.*`）。
 */
export struct ImageViewDecl {
	std::string_view viewName;  ///< 逻辑视图键（唯一）；多个逻辑视图可共享同一物理附件 spec.name
	ImageViewSpec spec;  ///< spec.name = 物理图附件名（与 render_graph 契约同名）
};

/** 一条 Buffer 逻辑视图声明（目录表项；spec.name 与图附件名同源）。 */
export struct BufferViewDecl {
	std::string_view viewName;  ///< 逻辑视图键（唯一）
	BufferViewSpec spec;  ///< spec.name = 物理图附件名（与 render_graph 契约同名）
};

/**
 * G-buffer 5 张 Image 声明表（名字取 `kGBuffer*` 契约常量，extent 全为 render scale 1）。
 * @return G-buffer 视图声明 span（每项 viewName == spec.name）
 */
export std::span<const ImageViewDecl> gbufferImageViewDecls();

/**
 * 自家上采样 23 物理附件的 25 个 Image 逻辑视图声明表（名字取 `kUpscale*Name` 契约常量；
 * `spd_mips` 与 `intermediate_fp16x1` 各拆成两个共享同一物理附件的逻辑视图）。
 * @return upscale Image 视图声明 span
 */
export std::span<const ImageViewDecl> upscaleImageViewDecls();

/**
 * 自家上采样 1 个 Buffer 声明表（`upscale_param_buffer`：反射结构体
 * `UpscaleTrainableParams`、resident、adjoint=same）。
 * @return upscale Buffer 视图声明 span
 */
export std::span<const BufferViewDecl> upscaleBufferViewDecls();

/**
 * 训练图 `upscale.train` 的 Image 声明表（基础 14 张；`temporal=true` 追加末尾 5 张
 * 时域/转置槽共 19 张，顺序与 `trainingImageAttachmentDescs(temporal)` 一致）。
 * @param temporal false = 基础 14 图；true = 基础 + temporal 追加项（19 图）
 * @return training Image 视图声明 span（每项 viewName == spec.name）
 */
export std::span<const ImageViewDecl> trainingImageViewDecls(bool temporal);

/**
 * 训练图 `upscale.train` 的 Buffer 声明表（基础 3 枚；`temporal=true` 追加末尾 3 枚共
 * 6 枚，顺序与 `trainingImageAttachmentDescs(temporal)` 的配套 buffer 一致）。
 * @param temporal false = 基础 3 buffer；true = 基础 + temporal 追加项（6 buffer）
 * @return training Buffer 视图声明 span（每项 viewName == spec.name）
 */
export std::span<const BufferViewDecl> trainingBufferViewDecls(bool temporal);

/**
 * 按逻辑视图键查 Image 声明（依次查 G-buffer 表、upscale 表、training 全量 19 图）。
 * @param viewName 逻辑视图键
 * @return 命中项指针；未命中返回 nullptr
 */
export const ImageViewDecl* findImageViewDecl(std::string_view viewName);

/**
 * 按逻辑视图键查 Buffer 声明（依次查 upscale 表、training 全量 6 buffer）。
 * @param viewName 逻辑视图键
 * @return 命中项指针；未命中返回 nullptr
 */
export const BufferViewDecl* findBufferViewDecl(std::string_view viewName);

// ── ViewSpecId 门牌（阶段 3 P2；Lua `rg.view.*` / `GraphPlan:materialize_*` 的单源映射）──
//
// 门牌布局：Image 段 = 按 `gbufferImageViewDecls()` → `upscaleImageViewDecls()` →
// `trainingImageViewDecls(true)` 的**声明序**逐项编号（1..N）；Buffer 段从
// `kViewSpecIdBufferBase` 起同法编号（互不重叠，传给错 kind 的 materializer 会查不到而拒绝）。
// 词表由本模块现取（不手抄名字），Lua prelude 只消费 `*SpecVocabulary()` 的结果。

/** Buffer 段门牌偏移（Image 段从 1 起，Buffer 段从本值 + 1 起）。 */
export inline constexpr uint32_t kViewSpecIdBufferBase = 1024u;

/**
 * ViewSpecId → Image 声明（Image 段内门牌）。
 * @param id 门牌（`imageViewSpecVocabulary()` 里给的值）
 * @return 命中项指针；越界/不是 Image 门牌返回 nullptr
 */
export const ImageViewDecl* imageViewDeclById(ViewSpecId id);

/**
 * ViewSpecId → Buffer 声明（Buffer 段内门牌）。
 * @param id 门牌（`bufferViewSpecVocabulary()` 里给的值）
 * @return 命中项指针；越界/不是 Buffer 门牌返回 nullptr
 */
export const BufferViewDecl* bufferViewDeclById(ViewSpecId id);

/**
 * 全部 Image 视图门牌词表（声明序 = 门牌序；名字来自三张表，不在此重抄）。
 * @return (viewName, ViewSpecId) 列表
 */
export std::vector<std::pair<std::string_view, ViewSpecId>> imageViewSpecVocabulary();

/**
 * 全部 Buffer 视图门牌词表（同上，Buffer 段）。
 * @return (viewName, ViewSpecId) 列表
 */
export std::vector<std::pair<std::string_view, ViewSpecId>> bufferViewSpecVocabulary();

}  // namespace Knodax
