module;
// This file is part of the Knodax math view declaration layer.
//
// math_view_catalog —— 数学视图**图附件声明目录**的纯类型 + 查询接口（kdxscene，零设备）。
//
// ## 为什么住 kdxscene 而不是 kdxbase（拆的判据 = 依赖方向，不是文件余量）
//
// 附件名唯一来源在 kdxscene（`render_graph` 契约：`kGBuffer*` / `kUpscale*Name` /
// `kUpscaleParamBufferName` 等）。`kdxbase` 不能向上 import kdxscene，也不允许把名字
// 另抄一份；故目录表（`math_view_catalog:impl` 的静态表数据 + 扩展注册表）必须住 kdxscene，
// 仅依赖 kdxbase 的 `math_view` 纯类型向下消费。
//
// ## 覆盖口径
//
// 内建表 = G-buffer 5 张 Image + upscale 23 物理附件（25 个逻辑视图）+ `upscale_param_buffer`
// Buffer。其它子系统（例如训练）经 `registerMathViewCatalogExtension` 在启动期登记自有
// 逻辑视图表；查询/门牌词表按注册序拼在内建表之后，编号保持「内建表 → 注册扩展表」的
// 声明序（Image 门牌 1..N；Buffer 段从 1024 起）。
//
// ## 契约
//
// 判据 = tests/test_math_view_catalog.cppm（内建表校验器全表通过 / viewName 全局唯一 /
// 与 `kGBufferAttachments`、`upscaleOwnAttachmentDescs()` 逐字段对账 / 多逻辑视图断言 /
// 扩展注册面正反锚）；扩展自持表由对应子系统的测试钉住。
// 表数据纯静态 constexpr，实现住实现分区（接口瘦身判据 = 表数据不让每个 importer
// 重新付 BMI 成本）。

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
 * 一条外部子系统登记的视图目录扩展描述。
 * `id` 是登记键（非空、唯一；注销与重复注册拒绝都用它）；表数据由调用方保活
 * （目录注册表只存 span，不复制表项）。
 */
export struct MathViewCatalogExtensionDesc {
	std::string_view id;                              ///< 扩展唯一 id（非空；重复注册拒绝）
	std::span<const ImageViewDecl> imageDecls{};      ///< 扩展 Image 声明表（按声明序编号）
	std::span<const BufferViewDecl> bufferDecls{};    ///< 扩展 Buffer 声明表（按声明序编号）
};

/**
 * 登记一个视图目录扩展（启动期显式调用；登记键为空/重复都抛 std::runtime_error）。
 * @param desc 扩展描述（表数据 span 由调用方保活到注销）
 */
export void registerMathViewCatalogExtension(MathViewCatalogExtensionDesc desc);

/**
 * 注销一个视图目录扩展（按登记键；未登记 = 无操作）。
 * @param id 原登记键
 */
export void unregisterMathViewCatalogExtension(std::string_view id);

/**
 * 按逻辑视图键查 Image 声明（先查 G-buffer 表、upscale 表，再按注册序查扩展表）。
 * @param viewName 逻辑视图键
 * @return 命中项指针；未命中返回 nullptr
 */
export const ImageViewDecl* findImageViewDecl(std::string_view viewName);

/**
 * 按逻辑视图键查 Buffer 声明（先查 upscale 表，再按注册序查扩展表）。
 * @param viewName 逻辑视图键
 * @return 命中项指针；未命中返回 nullptr
 */
export const BufferViewDecl* findBufferViewDecl(std::string_view viewName);

// ── ViewSpecId 门牌（阶段 3 P2；Lua `rg.view.*` / `GraphPlan:materialize_*` 的单源映射）──
//
// 门牌布局：Image 段 = 按 `gbufferImageViewDecls()` → `upscaleImageViewDecls()` → 各扩展表
// （注册序，表内声明序）逐项编号（1..N）；Buffer 段从 `kViewSpecIdBufferBase` 起同法编号
// （互不重叠，传给错 kind 的 materializer 会查不到而拒绝）。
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
