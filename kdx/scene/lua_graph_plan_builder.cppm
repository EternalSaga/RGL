/**
 * lua_graph_plan_builder —— Lua 图 plan 的**对象模型**（W2b-2，2026-12-10；阶段 3 P2 升级）。
 *
 * 为什么重写：S1 的字符串自由函数 API（`plan_append_attachment("water_out", "offscreen", ...)`）
 * 虽然能跑，但把图编辑写成了字符串命令流，既没有利用 lua_cpp 的 Borrowed/Method，也不比
 * 直接写 C++ 好读。本模块把它换成：
 *   - `graph_new()` → `Borrowed<GraphPlan>`；
 *   - `g:new_pass("water", rg.pass.compute)` → `Borrowed<PassBuilder>`；
 *   - `pass:state("water"):input(...):output(...)` → 链式类型化 setter；
 *   - `g:new_attachment("water_out", rg.kind.offscreen):image_format(rg.image_format.rgba16_sfloat)`
 *     → `Borrowed<AttachmentBuilder>`（方法体在实现分区 :attachment）；
 *   - `g:insert_before(pass, "tonemap")` 消费 pass；
 *   - 枚举走 `Scalar<Enum>` + prelude 常量（`rg.usage.sampleRead`），不再传裸字符串。
 *
 * 阶段 3 P2 升级（docs/数学视图_plan.md §3.1 P2 + §3 FFI 强类型收敛草案）：
 *   - 颜色/深度格式走 `render_graph` 导出的 `ImageFormat` / `DepthFormat` 强类型枚举
 *     （`new_attachment(name, kind)` 无 format 字符串参数，由 builder 的 `image_format` /
 *     `depth_format` 设置；交换链/深度/buffer 的 `"inherit"` 不再暴露给脚本）；
 *   - `ExtentSpec`（kdxbase/math_view，16B 不透明 Aggregate）只经 `rg.extent.*` 工厂构造；
 *   - `ImageId` / `BufferId` / `PassId` 会话句柄（`Scalar` 强类型，1 起编号；0 = 非法/拒绝），
 *     查找返回 `Result<Handle, PlanLookupError>`；连边方法新增句柄版（名字版保留兼容）；
 *   - `ViewSpecId` + `materialize_image/adjoint_image/buffer` 从 `math_view_catalog` 单源落图。
 *
 * ## 为什么接口拆实现分区（判据 = 职责边界 + import 闭包预算）
 * 主接口只留类声明与枚举类型（不 inline 方法体，也不 import `render_graph_feature_compiler`
 * ——闭包预算从 43 降到 42，给新增的 `math_view`（ExtentSpec/ViewSpecId）腾出 1 个名额，仍
 * 贴基线 43）；方法体按职责分住实现分区：
 *   - `:session`   GraphPlan 的 op 排队 / 计划视角查询 / finish（吃 applyFeaturePlan）；
 *   - `:materialize` 从 `math_view_catalog` 单源落图（materialize_*）与显式 typed 附件
 *     （add_image/add_depth/add_buffer）；
 *   - `:pass` / `:attachment` 两类 builder 的 setter 方法体（既有）。
 *
 * 生命周期：`GraphPlan` 由宿主在**一次 evaluate** 内持有；`Borrowed` 句柄只活这次调用
 * （lua_cpp 的 epoch 兜底）。Pass/Attachment builder 由 GraphPlan 用 `unique_ptr` 持有，
 * 指针稳定；`insert/append` 消费后置 consumed，再调用 setter 静默 no-op（图已落地）。
 * `ImageId`/`BufferId`/`PassId` 是**会话句柄**（同一次 evaluate 内有效）：编号由本 GraphPlan
 * 懒签发，跨 evaluate 的数字不保证同义。
 */

export module lua_graph_plan_builder;

import kdxstd;
import render_graph;                   // RgGraphDesc / desc / op 类型 / ImageFormat / DepthFormat
import render_graph_features;          // RgRefusalCode / RgFeaturePlan / RgPlanInput
import math_view;                      // ExtentSpec（16B Aggregate）/ ViewSpecId
import lua.embed;                      // Borrowed / Result

namespace Knodax {

using lua::ffi::Borrowed;
using lua::ffi::Result;

/** `color_input` / 查找的失败码（`Result` 的 E；Lua 侧拿到 `(nil, code)`）。 */
export enum class PlanLookupError : int32_t { notFound = 1 };

/**
 * 会话内图像附件句柄（`Scalar<ImageId>`）：取代连边/查询的附件名字符串，支持任意自定义名。
 * 0 = 非法/拒绝占位（`materialize_*` 拒绝时返回）；有效值从 1 起。
 */
export enum class ImageId : uint32_t {};
/** 会话内 buffer 附件句柄（与 `ImageId` 类型隔离，传错类型 FFI 当场拒）。 */
export enum class BufferId : uint32_t {};
/** 会话内 pass 句柄。 */
export enum class PassId : uint32_t {};

export class GraphPlan;

/** 目录视图门牌对（Lua prelude 的 `rg.view.*` 词表来源）。 */
export struct NamedViewSpecId {
	std::string_view name;
	ViewSpecId id;
};

/** 目录 recipe 门牌对（Lua prelude 的 `rg.recipe.*` 词表来源）。 */
export struct NamedRecipeId {
	std::string_view name;
	RecipeId id;
};

/**
 * 一条待完成 pass 的类型化 builder。方法返回自身借用句柄，可链式调用：
 * `pass:state("water"):input("scene_hdr", rg.usage.sampleRead)`。
 * `insert_before/after` 消费它；消费后 setter 不再改变图（避免"改了但没落地"的假象）。
 */
export class PassBuilder {
  public:
	/** 设 RenderState 名（draw/light 必填；compute 用 state 名）。 */
	Borrowed<PassBuilder> state(std::string_view name);
	/** 设条目变体名（空 = 用 state）。 */
	Borrowed<PassBuilder> entry_state(std::string_view name);
	/** 设 FrameDrawList 段名（drawMesh 必填）。 */
	Borrowed<PassBuilder> draw_source(std::string_view name);
	/** compute 工作组尺寸（三轴 ≥1）。 */
	Borrowed<PassBuilder> workgroup(int64_t x, int64_t y, int64_t z);
	/** compute dispatch 尺寸来源（必须命中本 pass 的 storageImageWrite 输出）。 */
	Borrowed<PassBuilder> size_from(std::string_view attachment);
	/** 句柄版 dispatch 尺寸来源（同 `size_from`，吃 `ImageId`）。 */
	Borrowed<PassBuilder> size_from_image(ImageId image);
	/** compute dispatch 交回节点体（bodyOwned 档：groups 全 0、size_from 必须为空）。 */
	Borrowed<PassBuilder> body_owned();
	/** 追加一条读边（附件必须已在 base 或本 plan 的 new_attachment 里）。 */
	Borrowed<PassBuilder> input(std::string_view attachment, RgUsage usage);
	/** 追加一条读边并显式给 load/store（要默认 clear/store 的形状时用）。 */
	Borrowed<PassBuilder> input_ops(std::string_view attachment, RgUsage usage, RgLoadOp load,
		RgStoreOp store);
	/** 句柄版读边（`ImageId`；等价 `input(image_name, usage)`）。 */
	Borrowed<PassBuilder> input_image(ImageId image, RgUsage usage);
	/** 句柄版读边 + 显式 load/store。 */
	Borrowed<PassBuilder> input_image_ops(ImageId image, RgUsage usage, RgLoadOp load,
		RgStoreOp store);
	/** 句柄版 sampleRead 读边（load/store 固定 load/store，与 `input` 同形）。 */
	Borrowed<PassBuilder> sample_read(ImageId image);
	/** 句柄版写边（`ImageId`；等价 `output(image_name, usage, load, store)`）。 */
	Borrowed<PassBuilder> output_image(ImageId image, RgUsage usage, RgLoadOp load,
		RgStoreOp store);
	/** 句柄版 storage image 写边（usage=storageImageWrite，load/store 由调用给）。 */
	Borrowed<PassBuilder> storage_image_write(ImageId image, RgLoadOp load, RgStoreOp store);
	/** 句柄版 storage image 读写边（usage=storageImageReadWrite，load/store 由调用给）。 */
	Borrowed<PassBuilder> storage_image_rw(ImageId image, RgLoadOp load, RgStoreOp store);
	/** 句柄版 buffer 读边（usage=storageRead，与 `input` 同形 load/store 约定）。 */
	Borrowed<PassBuilder> storage_read(BufferId buffer);
	/** 句柄版 buffer 写边（usage=storageWrite，与 `input` 同形 load/store 约定）。 */
	Borrowed<PassBuilder> storage_write(BufferId buffer);
	/** 追加一条写边（load/store 是类型化枚举；compute 输出用 storageImageWrite）。 */
	Borrowed<PassBuilder> output(std::string_view attachment, RgUsage usage, RgLoadOp load,
		RgStoreOp store);
	/** 给本 pass 一条 output 边设清除色（需在 output 之后调用；目标边不存在 = 拒绝）。 */
	Borrowed<PassBuilder> clear_color(std::string_view attachment, double r, double g, double b,
		double a);
	/** 给本 pass 一条 output 边设清除深度（需在 output 之后调用；目标边不存在 = 拒绝）。 */
	Borrowed<PassBuilder> clear_depth(std::string_view attachment, double depth);
	/** 设 pass 的 viewport/renderArea 子矩形（{0,0,0,0} = 跟随渲染区域）。 */
	Borrowed<PassBuilder> viewport(int64_t x, int64_t y, int64_t w, int64_t h);

	/**
	 * 构造一条 pass builder（GraphPlan 调用；脚本不直接构造）。
	 * @param planOwner 拥有本 builder 的 GraphPlan
	 * @param name pass 名
	 * @param kind pass 种类
	 */
	PassBuilder(GraphPlan& planOwner, std::string name, RgPassKind kind);
	/** 取走 desc 并标记已消费（GraphPlan 的 insert 调用；二次取走 = 空 desc）。 */
	[[nodiscard]] RgPassDesc take();
	/** @return 是否已被 insert 消费 */
	[[nodiscard]] bool is_consumed() const { return consumed; }

  private:
	GraphPlan* owner = nullptr;
	RgPassDesc desc;
	bool consumed = false;
};

/**
 * 一条待 append 附件的类型化 builder（方法体在实现分区 `:attachment`）。
 * 字段声明 = `RgAttachmentDesc` 的可填面（名字/种类由构造给；format 由强类型枚举 setter 设，
 * swapchain/depth/buffer 保持默认 `"inherit"`）。
 */
export class AttachmentBuilder {
  public:
	/** 颜色附件格式（`ImageFormat` 强类型；仅 offscreen 合法）。 */
	Borrowed<AttachmentBuilder> image_format(ImageFormat format);
	/** 深度附件格式（`DepthFormat` 强类型；仅 depthOffscreen 合法）。 */
	Borrowed<AttachmentBuilder> depth_format(DepthFormat format);
	/** 一组 ExtentSpec 映射到 extent/extentScale/extentBase（仅 offscreen/depthOffscreen 合法）。 */
	Borrowed<AttachmentBuilder> extent_spec(ExtentSpec extent);
	/** storageImage=true（compute 输出必须置真；仅 offscreen）。 */
	Borrowed<AttachmentBuilder> storage_image(bool on);
	/** 跟随窗口的缩放档（0 = 关闭；仅 offscreen）。 */
	Borrowed<AttachmentBuilder> extent_scale(double scale);
	/** 独立固定分辨率（仅 offscreen；{0,0} = 跟随）。 */
	Borrowed<AttachmentBuilder> extent(int64_t width, int64_t height);
	/** 跟随的基准 extent（render = 渲染网格；swapchain = 上屏 extent）。 */
	Borrowed<AttachmentBuilder> extent_base(RgAttachmentExtentBase base);
	/** 图属 RT 的 mip 层数（≥1）。 */
	Borrowed<AttachmentBuilder> mip_levels(int64_t levels);
	/**
	 * 多 mip storage 附件规格：usage = STORAGE|SAMPLED（transfer_dst=true 再加 TRANSFER_DST），
	 * 描述符链 = 每 mip STORAGE_IMAGE(General) + 末项全 mip SAMPLED_IMAGE(SRO)。mip 数取
	 * mip_levels（take 时成型 ⟹ setter 次序无关）。
	 */
	Borrowed<AttachmentBuilder> storage_mip_chain(bool transfer_dst);
	/** 跨帧历史附件（TAA 类）。 */
	Borrowed<AttachmentBuilder> history(bool on);
	/** 预规划占位附件（reserved）。 */
	Borrowed<AttachmentBuilder> reserved(bool on);
	/** 常驻附件（AS / buffer 这类不由特性 plan 拥有的资源）。 */
	Borrowed<AttachmentBuilder> resident(bool on);

	/**
	 * 构造一条附件 builder（GraphPlan 调用；脚本不直接构造）。
	 * @param planOwner 拥有本 builder 的 GraphPlan
	 * @param name 附件名
	 * @param kind 附件种类（format 默认 "inherit"；由强类型枚举 setter 按 kind 设置）
	 */
	AttachmentBuilder(GraphPlan& planOwner, std::string name, RgAttachmentKind kind);
	/** 取走 desc 并标记已消费（GraphPlan 的 append 调用）。 */
	[[nodiscard]] RgAttachmentDesc take();
	/** @return 是否已被 append 消费 */
	[[nodiscard]] bool is_consumed() const { return consumed; }
	/** @return 附件名（GraphPlan 做输入/输出引用校验用） */
	[[nodiscard]] std::string_view name() const { return desc.name; }
	/** @return 只读 desc（GraphPlan 校验 kind/format 用） */
	[[nodiscard]] const RgAttachmentDesc& desc_view() const { return desc; }

  private:
	GraphPlan* owner = nullptr;
	RgAttachmentDesc desc;
	bool storageMipChain = false;  ///< storage_mip_chain 已开
	bool transferDst = false;      ///< 描述符链/usage 是否含 TRANSFER_DST
	bool consumed = false;
};

/**
 * 一次 plan 调用的宿主侧累积器。由 `graph_new()` 以 `Borrowed<GraphPlan>` 交给脚本；
 * 宿主在 `evaluate` 结束后调 `finish()` 取 `RgFeaturePlan`。
 */
export class GraphPlan {
  public:
	/**
	 * @param base 当前工作图（只读；查询/前驱 depth 写者从这里读）
	 * @param input 计划输入（activeFeatures 查询）
	 */
	GraphPlan(const RgGraphDesc& base, const RgPlanInput& input);

	/** 新建一条 pass builder（未落地；`insert_before/after` 才落地）。 */
	Borrowed<PassBuilder> new_pass(std::string_view name, RgPassKind kind);
	/** 新建一条附件 builder（未落地；`append` 才落地；format 走枚举 setter）。 */
	Borrowed<AttachmentBuilder> new_attachment(std::string_view name, RgAttachmentKind kind);
	/** 追加一张颜色 offscreen 附件（立即落图）并返回会话句柄。 */
	ImageId add_image(std::string_view name, ImageFormat format, ExtentSpec extent, bool storage,
		bool history);
	/** 追加一张深度 offscreen 附件（extent 必须是 fixed 档）并返回会话句柄。 */
	ImageId add_depth(std::string_view name, DepthFormat format, ExtentSpec extent);
	/** 追加一个 buffer 附件（立即落图）并返回会话句柄。 */
	BufferId add_buffer(std::string_view name, bool resident);
	/** 从 math_view_catalog 单源材料化一张 Image 视图（幂等；失败 = 拒绝 + 返回 0）。 */
	ImageId materialize_image(ViewSpecId spec);
	/** 从 primal Image 视图按 AdjointPolicy 材料化伴随 Image（nonDiff/不支持 = 拒绝 + 0）。 */
	ImageId materialize_adjoint_image(ViewSpecId primalSpec);
	/** 从 math_view_catalog 单源材料化一个 Buffer 视图（幂等；失败 = 拒绝 + 返回 0）。 */
	BufferId materialize_buffer(ViewSpecId spec);
	/**
	 * 从 MathRecipe 单源材料化一条伴随 pass（阶段 3 P3；幂等）。
	 * 未知 recipe/非法声明 = invalidEdit；backprop=false = missingRole；缺前置视图/pass/锚 =
	 * missingRole/missingAnchor（均结构化拒绝且不落 op）；同名 pass 已在图 = no-op。
	 * 内部只用既有 builder 原语（new_pass/边方法/insert_before）产普通 op，交
	 * applyFeaturePlan 落图；不碰 barrier/设备/资源生命周期。
	 */
	void materialize_recipe_adjoint(RecipeId recipe);
	/** 按名找图像附件句柄；不存在/不是图像 = `(nil, notFound)`。 */
	[[nodiscard]] Result<ImageId, PlanLookupError> find_image(std::string_view name) const;
	/** 按名找 buffer 附件句柄；不存在/不是 buffer = `(nil, notFound)`。 */
	[[nodiscard]] Result<BufferId, PlanLookupError> find_buffer(std::string_view name) const;
	/** 按名找 pass 句柄；不存在 = `(nil, notFound)`。 */
	[[nodiscard]] Result<PassId, PlanLookupError> find_pass(std::string_view name) const;
	/** 把附件追加到图末（消费 builder）。 */
	void append(Borrowed<AttachmentBuilder> attachment);
	/** 在 anchor 前插入 pass（消费 builder）。 */
	void insert_before(Borrowed<PassBuilder> pass, std::string_view anchor);
	/** 在 anchor 后插入 pass（消费 builder）。 */
	void insert_after(Borrowed<PassBuilder> pass, std::string_view anchor);
	/** 把 pass 追加到图末（消费 builder；从空图搭整张图时用）。 */
	void append_pass(Borrowed<PassBuilder> pass);
	/** 把 targetPass 的一条输入从 from 改到 to。 */
	void redirect_input(std::string_view targetPass, std::string_view from,
		std::string_view to, RgUsage usage);
	/** 给 targetPass 追加一条输入边。 */
	void append_input(std::string_view targetPass, std::string_view attachment, RgUsage usage);
	/** 改别的 pass 的 storeOp（直接 op；applyFeaturePlan 裁决目标是否存在）。 */
	void patch_store_op(std::string_view targetPass, std::string_view targetAttachment,
		RgUsage usage, RgStoreOp store);
	/**
	 * 把 anchor 之前最近一个 depthWrite 的 storeOp 补成 store（plan 视角，含本 plan 将插的
	 * pass）；返回 false = 没找到。
	 */
	bool patch_depth_store(std::string_view anchor);
	/** activeFeatures 里有没有该 id（plan 读分支门的通道，例：rtgi_di 的 dynamic_tlas）。 */
	[[nodiscard]] bool active_feature(std::string_view feature) const;
	/** 图级反向单开关（`RgPlanInput::backprop` / `RgGraphState::backprop`）。 */
	[[nodiscard]] bool backprop() const;
	/** 数值参数（`RgPlanInput::params` 按名字取）；没有 = `(nil, notFound)`。 */
	[[nodiscard]] Result<double, PlanLookupError> param_number(std::string_view name) const;
	/** 布尔参数；没有 = `(nil, notFound)`。 */
	[[nodiscard]] Result<bool, PlanLookupError> param_bool(std::string_view name) const;
	/** 枚举/文本参数；没有 = `(nil, notFound)`。 */
	[[nodiscard]] Result<std::string_view, PlanLookupError> param_text(std::string_view name) const;
	/** 图里有没有该 pass（base 已有或本 plan 将插）。 */
	[[nodiscard]] bool has_pass(std::string_view pass) const;
	/** 图里有没有该附件（base、已 append、或本 plan 建过的 builder）。 */
	[[nodiscard]] bool has_attachment(std::string_view attachment) const;
	/**
	 * 某 pass 的场景色输入（plan 视角：base + 本 plan 将插的 pass + 已排队的改道）；
	 * 找不到 = `(nil, notFound)`。
	 */
	[[nodiscard]] Result<std::string_view, PlanLookupError> color_input(std::string_view pass) const;
	/** 句柄版场景色输入（返回 `ImageId`）。 */
	[[nodiscard]] Result<ImageId, PlanLookupError> color_input_id(PassId pass) const;
	/**
	 * 写 swapchain 且读一张色附件的 pass 名（图尾消费点；plan 视角）。
	 * 找不到 = `(nil, notFound)`。
	 */
	[[nodiscard]] Result<std::string_view, PlanLookupError>
	swapchain_color_consumer() const;
	/** 句柄版 swapchain 色消费者。 */
	[[nodiscard]] Result<PassId, PlanLookupError> swapchain_color_consumer_id() const;
	/**
	 * deferred light pass 的名字（kind=drawLight 且 state=kDeferredLightState）；
	 * 找不到 = `(nil, notFound)`。
	 */
	[[nodiscard]] Result<std::string_view, PlanLookupError> deferred_light() const;
	/** 句柄版 deferred light pass。 */
	[[nodiscard]] Result<PassId, PlanLookupError> deferred_light_id() const;
	/** G-buffer 契约表（kGBufferAttachments）的每个通道是否都在附件表里。 */
	[[nodiscard]] bool has_gbuffer_contract() const;
	/** anchor 之前最近一个 depthWrite 输出的附件名；没有 = 规范深度名。 */
	[[nodiscard]] std::string_view depth_source(std::string_view anchor) const;
	/** pass 是否已有该附件 + usage 的输入边。 */
	[[nodiscard]] bool has_input(std::string_view targetPass, std::string_view attachment,
		RgUsage usage) const;
	/** base pass 数 + 本 plan 将插的 pass 数。 */
	[[nodiscard]] int64_t pass_count() const;
	/** 显式拒绝（覆盖此前自动拒绝）。 */
	void refuse(RgRefusalCode code, std::string_view message);
	/**
	 * 宿主出口：附件（调用序）→ pass（创建序）→ 直接 op（patch）→ redirect。
	 * patch 排在 pass 之后：补丁可能指向本 plan 刚插入的 pass。
	 */
	[[nodiscard]] RgFeaturePlan finish() const;

	/** 首条自动拒绝生效；后续自动拒绝不覆盖更早的归因（显式 refuse 可覆盖）。 */
	void refuseOnce(RgRefusalCode code, std::string message);
	/** 附件名 → 声明（base + 已 append + 本 plan 建过的 builder；不存在 = nullptr）。 */
	[[nodiscard]] const RgAttachmentDesc* findAttachment(std::string_view name) const;

	// ── 会话句柄解析（C++ 侧供 PassBuilder / 分区调用；不进 Lua API 头，故不生成绑定）──
	/** 句柄 → 名字；未知句柄返回 false（调用方 refuseOnce）。 */
	[[nodiscard]] bool lookupImageName(ImageId id, std::string_view& out) const;
	/** buffer 句柄 → 名字。 */
	[[nodiscard]] bool lookupBufferName(BufferId id, std::string_view& out) const;
	/** pass 句柄 → 名字。 */
	[[nodiscard]] bool lookupPassName(PassId id, std::string_view& out) const;
	/** 名字 → 图像句柄（已存在则复用，否则签发新号）。 */
	[[nodiscard]] ImageId internImage(std::string_view name) const;
	/** 名字 → buffer 句柄。 */
	[[nodiscard]] BufferId internBuffer(std::string_view name) const;
	/** 名字 → pass 句柄。 */
	[[nodiscard]] PassId internPass(std::string_view name) const;
	/** 直接追加一条附件 desc（materialize/add_* 的落图口；不走 builder 消费）。 */
	void appendAttachmentDesc(RgAttachmentDesc desc);

  private:
	/** 一条待落地 pass（insert/append op 在 finish 时成型）。 */
	struct PendingPass {
		RgPassDesc desc;       ///< pass 声明
		std::string anchor;    ///< 锚点 pass 名（append 不用）
		bool before = true;    ///< true = insert before
		bool append = false;   ///< true = 追加到图末
	};

	/**
	 * 当前已排队 op 的落图序（与 finish() 完全一致）：附件 → pass → 直接 op（patch）
	 * → redirect。
	 */
	[[nodiscard]] std::vector<RgEditOp> collectOps() const;
	/**
	 * plan 视角的图：base + collectOps() 逐条过**真正的** applyFeaturePlan（忽略拒绝）。
	 *
	 * 为什么不让 builder 自己模拟：插入顺序、改道重放、patch 目标这些语义只有
	 * applyFeaturePlan 一处权威；在 builder 里再写一份 = 两份会漂的实现。
	 * 计划求值只在启动/编辑器安全点，复制一份 desc 的代价可以忽略。
	 */
	[[nodiscard]] RgGraphDesc planView() const;

	const RgGraphDesc* base = nullptr;
	const RgPlanInput* input = nullptr;
	/**
	 * FFI 字符串返回的落地缓冲。`planView()` 是局部副本，返回指向它的 `string_view`
	 * 会在 lua_cpp 把值复制进 Lua 之前悬空（S4 的两个方法实测踩过这个形状）。
	 * 名字一律先拷进这里；Lua 侧 `put` 立即复制，下一次调用覆盖它是安全的。
	 */
	mutable std::string scratchName;
	RgFeaturePlan plan;
	std::vector<std::unique_ptr<PassBuilder>> passBuilders;
	std::vector<std::unique_ptr<AttachmentBuilder>> attachmentBuilders;
	std::vector<RgAttachmentDesc> attachments;
	std::vector<PendingPass> pendingPasses;
	std::vector<RgEditOp> redirects;
	/** 会话句柄表：id = 下标 + 1（0 恒非法）。懒签发，跨同一 evaluate 稳定。 */
	mutable std::vector<std::string> imageIdNames;
	mutable std::vector<std::string> bufferIdNames;
	mutable std::vector<std::string> passIdNames;
};

/** 目录 Image 视图门牌词表（prelude 的 `rg.view.*` 来源；:materialize 分区实现）。 */
export std::vector<NamedViewSpecId> graphPlanImageViewSpecIds();
/** 目录 Buffer 视图门牌词表（prelude 的 `rg.view.*` 来源；:materialize 分区实现）。 */
export std::vector<NamedViewSpecId> graphPlanBufferViewSpecIds();
/** 目录 recipe 门牌词表（prelude 的 `rg.recipe.*` 来源；:recipe 分区实现）。 */
export std::vector<NamedRecipeId> graphPlanRecipeIds();

}  // namespace Knodax
