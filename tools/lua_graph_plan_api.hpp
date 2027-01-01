// lua_graph_plan_api.hpp —— Lua 图 plan **对象模型**的窄 API 头（只给生成器读，不被引擎 include）。
//
// 用途：给 lua_cpp 的 `third_party/lua_cpp/tools/ffi/apigen.py` 提供类/方法/参数名与字符串分类。语义来源
// （哪些方法真的注册、脚本可见名字）由本文件 + 生成物逐字节 check 钉住；生成物 =
//   - `kdx/scene/lua_graph_plan_bindings.gen.cppm`（C++ 注册片段）
//   - `tools/lua/lua_graph_plan_api.lua`（`---@meta` stub）
//   - `tools/lua/lua_graph_plan_api.meta.json`（数据档 lint 用的机器元数据）
//
// **为什么住 tools/ 而不是 kdx/scene/**：kdx/ 禁 .h/.hpp/.hh（模块优先，见
// docs/风格检查规则.md）；同一类"只给生成器看的契约头"已有两份先例
// （physics_script_api.hpp / play_script_api.hpp）。本文件不被任何 TU include。
//
// 声明形态照真实 `.cppm` 写（返回类型用不完整类型/模板前向声明表达，只为 AST 词法）：
//   - 类上的 `/// @ffi ownership borrowed` 是**必填**：生成器不猜所有权档；
//   - 字符串参数/返回必须分类（未标注 = error）：
//       `@ffi string:freeform`            人类可读文本（日志/错误消息/UI 标签）
//       `@ffi string:path`                文件系统路径
//       `@ffi string:external-id <来源>`  外部不透明标识（C++ 侧无法枚举，点名来源）
//       `@ffi string:identifier <常量>`   有限词表的标识符；`rg.<表>` = 生成的常量表，
//                                         其它值必须是 C++ 常量名（闸核它存在）
//   - 枚举一律强类型（`RgPassKind` 等），**不许**写成字符串；
//   - `@ffi skip` 可把一条方法排除出生成物。
#pragma once

#include <cstdint>
#include <string_view>

namespace Knodax::graph_plan_api {

struct GraphPlan;
struct PassBuilder;
struct AttachmentBuilder;
// 上面三条是脚本可见类型的词法替身（真实类型在 lua_graph_plan_builder.cppm /
// render_graph）。前向声明正上方不许有注释（含普通 //）：`-fparse-all-comments` 下
// clang 会把重声明注释合并到定义上，让类定义读到的注释是前向声明那份（实测丢了
// `@ffi ownership`）。文档只写在定义处。
/// 借用句柄（真实类型 `lua::ffi::Borrowed<T>`）。
template <class T>
struct Borrowed;
/// 可失败返回值（真实类型 `lua::ffi::Result<V, E>`）。
template <class V, class E>
struct Result;

/// 强类型标量：pass 种类（真实类型 `Knodax::RgPassKind`）。
enum class RgPassKind : std::int32_t;
/// 强类型标量：附件用途（真实类型 `Knodax::RgUsage`）。
enum class RgUsage : std::int32_t;
/// 强类型标量：loadOp（真实类型 `Knodax::RgLoadOp`）。
enum class RgLoadOp : std::int32_t;
/// 强类型标量：storeOp（真实类型 `Knodax::RgStoreOp`）。
enum class RgStoreOp : std::int32_t;
/// 强类型标量：附件种类（真实类型 `Knodax::RgAttachmentKind`）。
enum class RgAttachmentKind : std::int32_t;
/// 强类型标量：拒绝码（真实类型 `Knodax::RgRefusalCode`）。
enum class RgRefusalCode : std::int32_t;
/// 强类型标量：附件 extent 基准（真实类型 `Knodax::RgAttachmentExtentBase`）。
enum class RgAttachmentExtentBase : std::int32_t;
/// 强类型标量：`color_input` 的失败码（真实类型 `Knodax::PlanLookupError`）。
enum class PlanLookupError : std::int32_t;
/// 强类型标量：颜色附件格式（真实类型 `Knodax::ImageFormat`，本文件为 opaque enum）。
enum class ImageFormat : std::uint16_t;
/// 强类型标量：深度附件格式（真实类型 `Knodax::DepthFormat`）。
enum class DepthFormat : std::uint16_t;
/// 强类型标量：会话内图像附件句柄（真实类型 `Knodax::ImageId`）。
enum class ImageId : std::uint32_t;
/// 强类型标量：会话内 buffer 附件句柄（真实类型 `Knodax::BufferId`）。
enum class BufferId : std::uint32_t;
/// 强类型标量：会话内 pass 句柄（真实类型 `Knodax::PassId`）。
enum class PassId : std::uint32_t;
/// 强类型标量：数学视图逻辑视图门牌（真实类型 `Knodax::ViewSpecId`）。
enum class ViewSpecId : std::uint32_t;
/// 强类型标量：MathRecipe 目录门牌（真实类型 `Knodax::RecipeId`）。
enum class RecipeId : std::uint32_t;
/// 不透明 16B 聚合体（真实类型 `Knodax::ExtentSpec`，math_view 单源；Lua 侧无字段访问）。
struct ExtentSpec {};

// ─── GraphPlan：一次 plan 调用的入口 ─────────────────────────────────────────
/// 一次 plan 调用的宿主侧累积器。方法返回的 builder 都是借用句柄，只活本次调用。
/// @ffi ownership borrowed
class GraphPlan {
  public:
	/// 新建一条 pass builder（未落地；`insert_before/after` 才落地）。
	/// @ffi string:name:identifier rg.name
	/// @return PassBuilder
	Borrowed<PassBuilder> new_pass(std::string_view name, RgPassKind kind);
	/// 新建一条附件 builder（未落地；`append` 才落地；format 由强类型枚举 setter 设）。
	/// @ffi string:name:identifier rg.name
	/// @return AttachmentBuilder
	Borrowed<AttachmentBuilder> new_attachment(std::string_view name, RgAttachmentKind kind);
	/// 追加一张颜色 offscreen 附件（立即落图）并返回会话句柄。
	/// @ffi string:name:identifier rg.name
	/// @return ImageId
	ImageId add_image(std::string_view name, ImageFormat format, ExtentSpec extent, bool storage,
		bool history);
	/// 追加一张深度 offscreen 附件（extent 必须是 fixed 档）并返回会话句柄。
	/// @ffi string:name:identifier rg.name
	/// @return ImageId
	ImageId add_depth(std::string_view name, DepthFormat format, ExtentSpec extent);
	/// 追加一个 buffer 附件（立即落图）并返回会话句柄。
	/// @ffi string:name:identifier rg.name
	/// @return BufferId
	BufferId add_buffer(std::string_view name, bool resident);
	/// 从 math_view_catalog 单源材料化一张 Image 视图（幂等；失败 = 拒绝 + 返回 0）。
	/// @return ImageId
	ImageId materialize_image(ViewSpecId spec);
	/// 从 primal Image 视图按 AdjointPolicy 材料化伴随 Image（nonDiff/不支持 = 拒绝 + 0）。
	/// @return ImageId
	ImageId materialize_adjoint_image(ViewSpecId primalSpec);
	/// 从 math_view_catalog 单源材料化一个 Buffer 视图（幂等；失败 = 拒绝 + 返回 0）。
	/// @return BufferId
	BufferId materialize_buffer(ViewSpecId spec);
	/// 从 MathRecipe 单源材料化伴随 pass（幂等；未知/缺前置/非 backprop = 结构化拒绝）。
	/// @return void
	void materialize_recipe_adjoint(RecipeId recipe);
	/// 按名找图像附件句柄；不存在/不是图像 = `(nil, notFound)`。
	/// @ffi string:name:identifier rg.name
	/// @return ImageId
	Result<ImageId, PlanLookupError> find_image(std::string_view name) const;
	/// 按名找 buffer 附件句柄；不存在/不是 buffer = `(nil, notFound)`。
	/// @ffi string:name:identifier rg.name
	/// @return BufferId
	Result<BufferId, PlanLookupError> find_buffer(std::string_view name) const;
	/// 按名找 pass 句柄；不存在 = `(nil, notFound)`。
	/// @ffi string:name:identifier rg.name
	/// @return PassId
	Result<PassId, PlanLookupError> find_pass(std::string_view name) const;
	/// 把附件追加到图末（消费 builder）。
	void append(Borrowed<AttachmentBuilder> attachment);
	/// 在 anchor 前插入 pass（消费 builder）。
	/// @ffi string:anchor:identifier rg.name
	void insert_before(Borrowed<PassBuilder> pass, std::string_view anchor);
	/// 在 anchor 后插入 pass（消费 builder）。
	/// @ffi string:anchor:identifier rg.name
	void insert_after(Borrowed<PassBuilder> pass, std::string_view anchor);
	/// 把 pass 追加到图末（消费 builder）。
	void append_pass(Borrowed<PassBuilder> pass);
	/// 把 targetPass 的一条输入从 from 改到 to。
	/// @ffi string:targetPass:identifier rg.name
	/// @ffi string:from:identifier rg.name
	/// @ffi string:to:identifier rg.name
	void redirect_input(std::string_view targetPass, std::string_view from,
		std::string_view to, RgUsage usage);
	/// 给 targetPass 追加一条输入边。
	/// @ffi string:targetPass:identifier rg.name
	/// @ffi string:attachment:identifier rg.name
	void append_input(std::string_view targetPass, std::string_view attachment, RgUsage usage);
	/// 改别的 pass 的 storeOp（直接 op；applyFeaturePlan 裁决目标是否存在）。
	/// @ffi string:targetPass:identifier rg.name
	/// @ffi string:targetAttachment:identifier rg.name
	void patch_store_op(std::string_view targetPass, std::string_view targetAttachment,
		RgUsage usage, RgStoreOp store);
	/// 把 anchor 之前最近一个 depthWrite 的 storeOp 补成 store；返回 false = 没找到。
	/// @ffi string:identifier rg.name
	bool patch_depth_store(std::string_view anchor);
	/// activeFeatures 里有没有该 id（v0 互斥门在 Lua 侧判；id 词表 = 特性目录）。
	/// @ffi string:identifier rg.feature
	bool active_feature(std::string_view feature);
	/// 图级反向单开关（`RgGraphState::backprop` / `RgPlanInput::backprop`）。
	bool backprop() const;
	/// 本实现的数值参数（`RgPlanInput::params` 按名字取）；没有 = `(nil, notFound)`。
	/// 类型由调用方按参数 schema 决定（getter 不判类型）。
	/// @ffi string:name:external-id RgParamValue::name
	Result<double, PlanLookupError> param_number(std::string_view name) const;
	/// 本实现的布尔参数；没有 = `(nil, notFound)`。
	/// @ffi string:name:external-id RgParamValue::name
	Result<bool, PlanLookupError> param_bool(std::string_view name) const;
	/// 本实现的枚举/文本参数；没有 = `(nil, notFound)`。
	/// @ffi string:name:external-id RgParamValue::name
	/// @ffi string:external-id RgParamDesc::choices
	Result<std::string_view, PlanLookupError> param_text(std::string_view name) const;
	/// 图里有没有该 pass（base 已有或本 plan 将插）。
	/// @ffi string:identifier rg.name
	bool has_pass(std::string_view pass);
	/// 图里有没有该附件（base、已 append、或本 plan 建过的 builder）。
	/// @ffi string:identifier rg.name
	bool has_attachment(std::string_view attachment);
	/// 某 pass 的场景色输入（plan 视角）；找不到 = `(nil, notFound)`。
	/// @ffi string:identifier rg.name
	Result<std::string_view, PlanLookupError> color_input(std::string_view pass);
	/// 句柄版场景色输入（返回 `ImageId`）。
	Result<ImageId, PlanLookupError> color_input_id(PassId pass) const;
	/// 写 swapchain 且读一张色附件的 pass 名（图尾消费点；plan 视角）。
	/// 找不到 = `(nil, notFound)`。
	/// @ffi string:identifier rg.name
	Result<std::string_view, PlanLookupError> swapchain_color_consumer() const;
	/// 句柄版 swapchain 色消费者。
	Result<PassId, PlanLookupError> swapchain_color_consumer_id() const;
	/// deferred light pass 的名字（kind=drawLight 且 state=kDeferredLightState）。
	/// 找不到 = `(nil, notFound)`。
	/// @ffi string:identifier rg.name
	Result<std::string_view, PlanLookupError> deferred_light() const;
	/// 句柄版 deferred light pass。
	Result<PassId, PlanLookupError> deferred_light_id() const;
	/// G-buffer 契约表（kGBufferAttachments）的每个通道是否都在附件表里。
	bool has_gbuffer_contract() const;
	/// anchor 之前最近一个 depthWrite 输出的附件名；没有 = 规范深度名（rg.name.depth）。
	/// @ffi string:anchor:identifier rg.name
	/// @ffi string:external-id RgAttachmentDesc::name
	std::string_view depth_source(std::string_view anchor) const;
	/// pass 是否已有该附件 + usage 的输入边。
	/// @ffi string:targetPass:identifier rg.name
	/// @ffi string:attachment:identifier rg.name
	bool has_input(std::string_view targetPass, std::string_view attachment, RgUsage usage) const;
	/// base pass 数 + 本 plan 将插的 pass 数。
	std::int64_t pass_count();
	/// 显式拒绝（覆盖此前自动拒绝）。
	/// @ffi string:freeform
	void refuse(RgRefusalCode code, std::string_view message);
};

// ─── PassBuilder：链式 setter ────────────────────────────────────────────────
/// 一条待完成 pass 的类型化 builder。setter 返回自身借用句柄，可链式调用。
/// @ffi ownership borrowed
class PassBuilder {
  public:
	/// 设 RenderState 名。
	/// @ffi string:identifier rg.state
	/// @return PassBuilder
	Borrowed<PassBuilder> state(std::string_view name);
	/// 设条目变体名（空 = 用 state；base 条目就是空串，不另列进 rg.entry）。
	/// @ffi string:identifier rg.entry
	/// @return PassBuilder
	Borrowed<PassBuilder> entry_state(std::string_view name);
	/// 设 FrameDrawList 段名（drawMesh 必填）。
	/// @ffi string:identifier rg.draw
	/// @return PassBuilder
	Borrowed<PassBuilder> draw_source(std::string_view name);
	/// compute 工作组尺寸（三轴 ≥1）。
	/// @return PassBuilder
	Borrowed<PassBuilder> workgroup(std::int64_t x, std::int64_t y, std::int64_t z);
	/// compute dispatch 尺寸来源（必须命中本 pass 的 storageImageWrite 输出）。
	/// @ffi string:identifier rg.name
	/// @return PassBuilder
	Borrowed<PassBuilder> size_from(std::string_view attachment);
	/// 句柄版 dispatch 尺寸来源（吃 `ImageId`）。
	/// @return PassBuilder
	Borrowed<PassBuilder> size_from_image(ImageId image);
	/// compute dispatch 交回节点体（bodyOwned 档：groups 全 0、size_from 必须为空）。
	/// @return PassBuilder
	Borrowed<PassBuilder> body_owned();
	/// 追加一条读边（load/store 显式写 load/store）。
	/// @ffi string:identifier rg.name
	/// @return PassBuilder
	Borrowed<PassBuilder> input(std::string_view attachment, RgUsage usage);
	/// 追加一条读边并显式给 load/store（要默认 clear/store 的形状时用）。
	/// @ffi string:identifier rg.name
	/// @return PassBuilder
	Borrowed<PassBuilder> input_ops(std::string_view attachment, RgUsage usage, RgLoadOp load,
		RgStoreOp store);
	/// 句柄版读边（`ImageId`）。
	/// @return PassBuilder
	Borrowed<PassBuilder> input_image(ImageId image, RgUsage usage);
	/// 句柄版读边 + 显式 load/store。
	/// @return PassBuilder
	Borrowed<PassBuilder> input_image_ops(ImageId image, RgUsage usage, RgLoadOp load,
		RgStoreOp store);
	/// 句柄版 sampleRead 读边（load/store 固定 load/store）。
	/// @return PassBuilder
	Borrowed<PassBuilder> sample_read(ImageId image);
	/// 句柄版写边（`ImageId`）。
	/// @return PassBuilder
	Borrowed<PassBuilder> output_image(ImageId image, RgUsage usage, RgLoadOp load,
		RgStoreOp store);
	/// 句柄版 storage image 写边（usage=storageImageWrite）。
	/// @return PassBuilder
	Borrowed<PassBuilder> storage_image_write(ImageId image, RgLoadOp load, RgStoreOp store);
	/// 句柄版 storage image 读写边（usage=storageImageReadWrite）。
	/// @return PassBuilder
	Borrowed<PassBuilder> storage_image_rw(ImageId image, RgLoadOp load, RgStoreOp store);
	/// 句柄版 buffer 读边（usage=storageRead）。
	/// @return PassBuilder
	Borrowed<PassBuilder> storage_read(BufferId buffer);
	/// 句柄版 buffer 写边（usage=storageWrite）。
	/// @return PassBuilder
	Borrowed<PassBuilder> storage_write(BufferId buffer);
	/// 追加一条写边（load/store 是类型化枚举）。
	/// @ffi string:identifier rg.name
	/// @return PassBuilder
	Borrowed<PassBuilder> output(std::string_view attachment, RgUsage usage, RgLoadOp load,
		RgStoreOp store);
	/// 给本 pass 一条 output 边设清除色（需在 output 之后调用）。
	/// @ffi string:attachment:identifier rg.name
	/// @return PassBuilder
	Borrowed<PassBuilder> clear_color(std::string_view attachment, double r, double g, double b,
		double a);
	/// 给本 pass 一条 output 边设清除深度（需在 output 之后调用）。
	/// @ffi string:attachment:identifier rg.name
	/// @return PassBuilder
	Borrowed<PassBuilder> clear_depth(std::string_view attachment, double depth);
	/// 设 pass 的 viewport/renderArea 子矩形（{0,0,0,0} = 跟随渲染区域）。
	/// @return PassBuilder
	Borrowed<PassBuilder> viewport(std::int64_t x, std::int64_t y, std::int64_t w, std::int64_t h);
};

// ─── AttachmentBuilder：链式附件属性 ─────────────────────────────────────────
/// 一条待 append 附件的类型化 builder。
/// @ffi ownership borrowed
class AttachmentBuilder {
  public:
	/// 颜色附件格式（`ImageFormat` 强类型；仅 offscreen 合法）。
	/// @return AttachmentBuilder
	Borrowed<AttachmentBuilder> image_format(ImageFormat format);
	/// 深度附件格式（`DepthFormat` 强类型；仅 depthOffscreen 合法）。
	/// @return AttachmentBuilder
	Borrowed<AttachmentBuilder> depth_format(DepthFormat format);
	/// 一组 ExtentSpec 映射到 extent/extentScale/extentBase（仅 RT 类 kind 合法）。
	/// @return AttachmentBuilder
	Borrowed<AttachmentBuilder> extent_spec(ExtentSpec extent);
	/// storageImage=true（compute 输出必须置真；仅 offscreen）。
	/// @return AttachmentBuilder
	Borrowed<AttachmentBuilder> storage_image(bool on);
	/// 跟随窗口的缩放档（0 = 关闭；仅 offscreen）。
	/// @return AttachmentBuilder
	Borrowed<AttachmentBuilder> extent_scale(double scale);
	/// 独立固定分辨率（仅 offscreen；{0,0} = 跟随）。
	/// @return AttachmentBuilder
	Borrowed<AttachmentBuilder> extent(std::int64_t width, std::int64_t height);
	/// 跟随的基准 extent（render = 渲染网格；swapchain = 上屏 extent）。
	/// @return AttachmentBuilder
	Borrowed<AttachmentBuilder> extent_base(RgAttachmentExtentBase base);
	/// 图属 RT 的 mip 层数（≥1）。
	/// @return AttachmentBuilder
	Borrowed<AttachmentBuilder> mip_levels(std::int64_t levels);
	/// 多 mip storage 附件规格：usage = STORAGE|SAMPLED（transfer_dst=true 再加 TRANSFER_DST），
	/// 描述符链 = 每 mip STORAGE_IMAGE(General) + 末项全 mip SAMPLED_IMAGE(SRO)；mip 数取 mip_levels。
	/// @return AttachmentBuilder
	Borrowed<AttachmentBuilder> storage_mip_chain(bool transfer_dst);
	/// 跨帧历史附件（TAA 类）。
	/// @return AttachmentBuilder
	Borrowed<AttachmentBuilder> history(bool on);
	/// 预规划占位附件（reserved）。
	/// @return AttachmentBuilder
	Borrowed<AttachmentBuilder> reserved(bool on);
	/// 常驻附件（AS / buffer 这类不由特性 plan 拥有的资源）。
	/// @return AttachmentBuilder
	Borrowed<AttachmentBuilder> resident(bool on);
};

}  // namespace Knodax::graph_plan_api
