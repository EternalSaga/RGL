export module render_graph;

import kdxstd;
import kdxvk;
import vkerror;
import vk_swapchain;  // Swapchain&（rtslot 装配分区取 extent，架构债务续账步骤 2）
import render_target_cache;  // RenderTargetCache&（G-buffer/scene_hdr 装配，架构债务续账步骤 2）

// G-buffer 契约表转出口：表本体住在叶子模块 gbuffer_contract（纯 constexpr，无 Vulkan
// 类型），本模块 `export import` 转出，使既有消费方（render_graph_* 分区 /
// frame_capture_impl / shader_registry）**零改动**继续经 render_graph 拿到它。
// 为什么不直接让它们各自 import gbuffer_contract：那要在 6 个文件里加 import，
// 而"经 render_graph 拿"是既有约定（表与图编译器同源可读）；转出口让两条路都通。
export import gbuffer_contract;

// 契约常量分区转出口：附件名 / 格式 / 缩放 / pass-state 名这一类纯 constexpr 常量住在
// :contracts 分区（拆的判据与断环理由见那个文件的头注释）。本模块 `export import` 转出，
// 使既有消费方（render_graph_* 分区 / 节点体 / 执行器 / 测试）**零改动**继续经 render_graph 拿到它们。
export import :contracts;

// 类型模型分区转出口：图的全部数据类型 + 纯 inline 布局/名字函数住在 :model 分区（拆的判据与
// 断环理由见那个文件的头注释）。本模块 `export import` 转出，使既有消费方（render_graph_* 分区 /
// 装配层 / 节点体 / 执行器 / 测试）**零改动**继续经 render_graph 拿到它们。
export import :model;

// Phase 6：渲染意图图（声明 → 编译 → 执行三层中的"编译"层）。
//
// 定位：纯 C++ 数据结构 + GraphCompiler，零 Lua、零 entt、零 Vulkan 句柄——
// 输入 RgGraphDesc（attachment/pass 拓扑，可由 Lua/硬编码/测试构造），输出
// CompiledRenderGraph（逐 pass 的渲染附件描述 + barrier 计划），由 Renderer
// （执行层）在录制期消费。barrier 自动推导 = 本模块核心：attachment 的布局链
// 从 pass 声明的读写 usage 推导，执行器不再手写布局转换（Frostbite 第一代
// 全自动图的唯一保留核心；aliasing/pass fusion/多线程录制明确不做，见
// git:docs/archive/next_roadmap.md Phase 6）。
//
// 图的边界（哪些同步**不**进图）：
//   - descriptor heap / sampler heap 的 host-write barrier 与 scene data
//     staging copy barrier 属"数据通路基础设施"（非 attachment 状态），留在
//     drawFrame 固定段（原 ⑥/⑥.5）。
//   - swapchain acquire/present 信号量、双 fence 帧槽复用属执行器时序，不进图。
//
// usage → {layout, stage, access} 推导规则（单一真相源 = impl 的 usageInfo 查表）：
//   colorWrite        → ColorAttachmentOptimal / 写 / ColorAttachmentOutput
//   depthWrite        → DepthStencilAttachmentOptimal / 读+写 / Early+LateFragmentTests
//   sampleRead        → ShaderReadOnlyOptimal / ShaderRead / AllGraphics|ComputeShader
//   transferRead      → TransferSrcOptimal / TransferRead / Transfer
//   transferWrite     → TransferDstOptimal / TransferWrite / Transfer
//   storageImageRead  → General / ShaderRead / AllGraphics|ComputeShader
//   storageImageWrite → General / ShaderWrite / AllGraphics|ComputeShader
//   storageImageReadWrite → General / ShaderRead|ShaderWrite / AllGraphics|ComputeShader
//     （单次引用同时读+写；只进 outputs，节点体自己按相位绑 srv/uav、图不引入 parity）
//   （storageRead / storageWrite 两档无布局 = buffer 档专属，见 RgAttachmentKind::buffer）
//
// 帧首规则（与既有实践逐位对齐，见 docs/vulkan概念.md "colorToDrawBarrier 的
// oldLayout"）：swapchain/depth 类 attachment 每帧首写 = oldLayout eUndefined +
// src TopOfPipe/eNone（内容按 loadOp 重建，旧布局不关心）；offscreen（持久图）
// 帧首 oldLayout = 上帧末真实布局（执行器跨帧追踪），src 仍 TopOfPipe/eNone
// （帧间已由 fence 同步）。帧内跨 pass 转换 src = 上次 usage 的 stage/access。
//
// blit pass（kind=blit）：无绘制，inputs[0](transferRead) → outputs[0]
// (transferWrite) 整幅拷贝（KDX_OFFSCREEN DIAG 转正的通路）。

namespace Knodax {

/**
 * 颜色附件格式强类型枚举（阶段 3 P2，docs/数学视图_plan.md）：与 `DepthFormat` **分立**
 * 两表，单源 = `render_graph_formats.cppm` 的 `kImageFormatTable`（名字/vk::Format 都只
 * 在那里写一次；`rgImageFormatName` / `resolveRgImageFormat` / `parseRgImageFormat` 从表派生）。
 * Lua / FFI 侧注册为 `Scalar<ImageFormat>`（传错类型 = FFI 当场拒），消灭 `"inherit"` 字符串。
 */
export enum class ImageFormat : uint16_t {
	rgba8Srgb = 0,
	rgba8Unorm,
	b8g8r8a8Srgb,
	rgb8Srgb,
	rg16Snorm,
	rg16Unorm,
	rg16Sfloat,
	r16Snorm,
	r16Sfloat,
	rgba16Sfloat,
	rgb16Sfloat,
	r32g32b32Sfloat,
	rgba32Sfloat,
	rgba32Uint,
	r32Sfloat,
	rg32Sfloat,
	r32Uint,
	r8Unorm,
};

/** 深度附件格式强类型枚举（kind=depthOffscreen 专用；与 `ImageFormat` 分立见下）。 */
export enum class DepthFormat : uint16_t {
	d32Sfloat = 0,
	d16Unorm,
};

/**
 * 强类型格式 → 小写下划线格式名（表派生，唯一真相源 = `render_graph_formats.cppm`）。
 * @param format 颜色格式枚举
 * @return 词表名（非法枚举值返回空串）
 */
export std::string_view rgImageFormatName(ImageFormat format);
/** 强类型深度格式 → 小写下划线格式名（非法枚举值返回空串）。 */
export std::string_view rgDepthFormatName(DepthFormat format);
/**
 * 小写下划线格式名 → 强类型枚举（字符串入口的解析点，与名字表同源）。
 * @param name 格式名（小写下划线，不含 "inherit"）
 * @param out 命中时写回强类型枚举
 * @return true = 命中
 */
export bool parseRgImageFormat(std::string_view name, ImageFormat& out);
/** 深度格式名 → 强类型枚举（同上；不含 "inherit"）。 */
export bool parseRgDepthFormat(std::string_view name, DepthFormat& out);
/**
 * 强类型颜色格式 → vk::Format（`vk::Format::eXxx` 常量不在模块接口可见 ⟹ 物化留 impl）。
 * @param format 颜色格式枚举
 * @return 物化格式；非法枚举值返回 eUndefined
 */
export vk::Format resolveRgImageFormat(ImageFormat format);
/** 强类型深度格式 → vk::Format（同上）。 */
export vk::Format resolveRgDepthFormat(DepthFormat format);
/** 全部颜色格式枚举值（按格式表顺序）。 */
export std::span<const ImageFormat> rgImageFormatValues();
/** 全部深度格式枚举值（按格式表顺序）。 */
export std::span<const DepthFormat> rgDepthFormatValues();

/**
 * offscreen attachment 格式词表成员判定 = compile 校验入口（"inherit" 与全部具名为 true）。
 * 词表（字符串 → vk::Format，小写下划线命名，单源 = `kImageFormatTable`）：
 * "inherit" = 随 swapchain 格式（执行器解析 fallback）；具名覆盖 Phase 7 G-buffer 类
 * 显式 RT 需求（rgba8_srgb/rgba8_unorm/b8g8r8a8_srgb/rgb8_srgb/rg16_snorm/rg16_unorm/
 * rg16_sfloat/r16_snorm/r16_sfloat/rgba16_sfloat/rgb16_sfloat/r32g32b32_sfloat/
 * rgba32_sfloat/rgba32_uint/r32_sfloat/rg32_sfloat/r32_uint/r8_unorm）。
 * @param name 格式名（小写下划线）
 * @return true = 词表内（含 "inherit"）
 */
export bool isKnownRgFormat(const std::string& name);
/**
 * 执行器物化 vk::Format："inherit"→inheritFallback，具名→格式表单源映射
 *（颜色表未命中再查深度表，两表分立见其注释）。
 * @param name 格式名（调用方保证已 isKnownRgFormat / isKnownDepthRgFormat）
 * @param inheritFallback "inherit" 的替代格式（通常 = swapchain 格式）
 * @return 物化格式；漏网（未校验）返回 eUndefined
 */
export vk::Format resolveRgFormat(const std::string& name, vk::Format inheritFallback);

/**
 * **深度**附件格式词表成员判定（kind=depthOffscreen 专用；与 isKnownRgFormat 的
 * **颜色**词表刻意分成两张表）：若把 d32_sfloat 塞进通用词表，`kind=offscreen` 就能声明
 * 深度格式 → RT 缓存按颜色建它（COLOR_ATTACHMENT 用途 + eColor aspect view）= invalid
 * usage，而且只有 VVL 抓得到。两表分立让"offscreen 恒颜色 / depthOffscreen 恒深度"
 * 成为编译期可校验的不变式。
 *
 * 词表（单源 = 实现侧 `kDepthFormatTable`，与颜色表同形——`vk::Format::eXxx` 枚举常量
 * 在模块接口分区里**不可见**：kdxvk 的 GMF 头是"可达但名字不可见"，写出来直接编译报错）：
 *   "d32_sfloat"（主用档，与主深度图同格式；Vulkan **没有** D32_UNORM 这个格式）/
 *   "d16_unorm"（省带宽档，多级 cascade 用）。
 * 选格式注意：**采样侧不可过滤**（深度格式非 filterable），阴影采样必须用 NEAREST
 * sampler（同 ao 的教训，见 sampler_library::ensurePointSampler）。
 * @param name 格式名（小写下划线）
 * @return true = 深度词表内（"inherit" **不算**——深度 RT 必须显式给格式）
 */
export bool isKnownDepthRgFormat(const std::string& name);

// ── buffer 附件的**按名注册表**（批次 B2-3 本体；数据面在 `render_graph:buffers` 分区）──────
//
// ## 为什么需要它（一句话：让"图校验一个虚构"写不出来）
//
// buffer 的字节数是 `f(资产量)`（meshlet 标志表）或 `f(renderExtent)`（IZB 的 nodes/mask），而
// **算这个字节数的函数今天就在归属模块里**。让 Lua 或图声明去写尺寸 = 给同一个事实开第二份载体，
// 漂了没人查（`docs/compute_调研.md` §6 D1 第 3 条）。所以分工是：
//  · **C++ 侧注册**：名字 → 一个算字节数的函数（注册 = 提供那个函数，不是抄一个数）；
//  · **声明侧**（Lua / RgGraphDesc）：只声明"这个 buffer 存在 + 谁产谁消"。
//
// ## 🔴 这张表同时就是**拒绝面**（D1 第 4 条）
//
// `registerAttachment` 对 `kind == buffer` 的附件要求名字**必须**在本表里，未注册即拒。
// 这是一条**双向规则**而不是黑名单：scene data staging / heap host-write / pushData / 信号量 /
// fence 那五类"看着也像图外资源"的东西**都不在表里** ⟹ 声明不出来，不需要为它们各写一条
// `if (name == "…") 拒`。黑名单会随新增资源类型漏一类，双向规则不会。
//
// ## 线程与生命周期
//
// 写在**启动期装配阶段**（各模块构造期）与**渲染线程的帧安全点**（B2-4③′ 起 extent 漂移处
// 同名替换，见 `RgAttachmentKind::buffer` 契约④），两处都不并发（main 顺序装配；渲染线程
// 单线程录制），所以刻意不加锁。表是进程级单例：B2-4③′（D5）起图是**脏驱动派生件**，
// "注册先于编译"升级为"**注册先于重编译的安全点**"——注册晚到 = 标脏，下个安全点自然吃到；
// 依然不需要按图分表。

/**
 * 注册一个 buffer 附件的尺寸来源（模块构造期调用；同名重复注册 = 覆盖，便于热重载与单测）。
 *
 * 🔴 传**函数**而不是字节数，是这条机制的承重部分：字节数往往是 `f(资产量)`，注册那一刻就抄成
 * 常量的话，资产变了它不会红（正是本项目反复踩的"看起来已接线"）。函数按值捕获自己需要的量，
 * **不要捕获 `this`**——注册表是进程级单例，比绝大多数模块活得久，捕获 `this` 就是悬空。
 * @param name 附件名（与 `RgAttachmentDesc::name` 同一字符串）
 * @param sizeOf 字节数的来源（`registerAttachment` / `bufferAttachmentBytes` 调用它）
 */
export void registerBufferAttachment(std::string_view name, std::function<vk::DeviceSize()> sizeOf);

/**
 * 名字是否已在注册表里 = `registerAttachment` 的拒绝判据（也是单测的"注册面非空"锚点）。
 * @param name 附件名
 * @return true = 已注册（该名字可以声明成 buffer 档附件）
 */
export bool isBufferAttachmentRegistered(std::string_view name);

/**
 * 取注册时登记的字节数（对账与日志归因用）。
 * @param name 附件名
 * @return 字节数；未注册 = nullopt（调用方自己决定是错还是问句）
 */
export std::optional<vk::DeviceSize> bufferAttachmentBytes(std::string_view name);

/**
 * 登记一枚 buffer 的**当前**设备句柄（P3b-BUF；数据面在 `render_graph:buffers` 分区）。
 *
 * 与 `registerBufferAttachment` 的分工：那张表回答「这个名字代表多大」（图编译期的尺寸真相
 * 源），本表回答「这个名字现在指向哪块显存」（执行器录制期物化 barrier 用）。句柄**归资源
 * owner**，图只按名解析、从不持有；同名重复注册 = 覆盖（buffer 重建后 owner 再注册一次）。
 * 时序：必须在**首帧录制前**注册（图计划只存名字，执行器帧内解析）；图编译本身不需要它。
 * @param name   附件名（与 `RgAttachmentDesc::name` 同一字符串）
 * @param handle 当前句柄（`VkBuffer{}` = 空句柄；执行器物化时会明确报错）
 */
export void registerBufferHandle(std::string_view name, VkBuffer handle);

/**
 * 按名解析 buffer 的当前句柄（执行器物化 buffer 屏障时调用）。
 * @param name 附件名
 * @return 当前句柄；未登记 = nullopt
 */
export std::optional<VkBuffer> bufferHandle(std::string_view name);

/**
 * 🔴 **写上界对账**（§7 判据 5 的落点）：模块申报"我最多往这个 buffer 里写这么多字节"，
 * 注册登记的字节数必须 ≥ 它。
 *
 * 这条判据防的是**声明与真实写面分家**：注册表里的字节数如果是拍脑袋写的，图侧一切"看起来
 * 都校验过了"，而 GPU 上正在往 buffer 外写。方向刻意是**单向**的（注册 ≥ 写上界）：注册得比
 * 写上界大是允许的（多分配是成本问题，不是正确性问题），把它也判红会逼着调用点抄一个精确值,
 * 反而又造出一份手抄。
 * @param name 附件名（必须已注册；未注册 = Error，消息点名注册表位置）
 * @param writeBound dispatch 实际写入的字节上界
 * @return 空值 = 对账通过；否则 Error（消息含两侧字节数与差值）
 */
export std::expected<void, Error> checkBufferWriteBound(std::string_view name,
	vk::DeviceSize writeBound);

/**
 * 阶段 4 切片 3a：该 buffer 的**图内写×读共享由图的 `RgBufferBarrierPlan`（P3b-BUF 外部
 * buffer 屏障）同步**（白名单；数据面在 `render_graph:buffers` 分区）。
 *
 * 为什么需要这条豁免：`reconcileAttachmentSyncEdges` 的正向规则默认「buffer 双声明 ⟹ 必须在
 * `kAttachmentSyncEdges` 里有一行 off-graph 边」，而 P3b-BUF 之后图计划自己也能发 buffer
 * 屏障（`RgPassPlan::bufferBarriers`，账本 `RgLedgerCoverage::graphPlan` 已支持）。名单内
 * 的附件跳过附件↔边表检查；**牙在装配账本**：`buildBarrierLedger` 逐枚要求编译产物里真的
 * 有覆盖它的图产 buffer 屏障，否则结构化拒绝（声明有同步而无屏障 = 拒）。
 * 目前唯一成员 = 时间维 warp 转置的定点累加缓冲（只在 l2_temporal 图形态出现）。
 * @param name 附件名
 * @return true = 该 buffer 的同步由图的 buffer 屏障计划负责
 */
export bool isGraphPlanSyncedBuffer(std::string_view name);

// ── AS 附件的**按名注册表**（长程计划 §P3a1；数据面在 `render_graph:buffers` 分区）──────
//
// 与上面 buffer 表同一条分工，只是更薄：AS 的句柄 / 设备地址 / 背身尺寸全在 `RtAssembly`
// （BLAS/TLAS 唯一 owner，2026-12-08 裁决），图**不问也不许问**那些值。注册只回答一件事：
// 「这个名字归 RtAssembly 持有」⟹ `registerAttachment` 对 `kind=accelerationStructure`
// 的拒绝面有据可查。静态 AS = resident（P3a2c1 起由通用字段 `RgAttachmentDesc::resident`
// 表达，读前置豁免不再按 kind 特判），lifetime 字段是 P4 的事，本刀不引入。
// 线程与生命周期同 buffer 表（启动期写、运行期只读，不加锁）。

/**
 * 登记一枚 AS 资源名（装配层/`RtAssembly` 启动期调用；同名重复注册 = 幂等）。
 * @param name 附件名（与 `RgAttachmentDesc::name` 同一字符串）
 */
export void registerAccelerationStructure(std::string_view name);

/**
 * 名字是否已登记 = `registerAttachment` 对 `kind=accelerationStructure` 的拒绝判据（也是
 * 单测的"注册面非空"锚点）。
 * @param name 附件名
 * @return true = 已注册（该名字可以声明成 AS 档附件）
 */
export bool isAccelerationStructureRegistered(std::string_view name);

/**
 * 跨 pass 补丁（B2-5）：「改**已存在** pass 的某条 usage 的 storeOp」这件事的数据化。
 *
 * 为什么存在：highlight 装饰要在 depth 消费者之前插一个 load+store 的 pass，
 * 于是**前一个写 depth 的 pass** 的 storeOp 必须从 `dontCare` 改成 `store`——那是跨 pass
 * 的补丁，不是新 pass 自己的属性。B2-5 之前它只活在启动期装饰里（一次性、不可撤）；要能在
 * 安全点动态插拔 highlight，补丁就得是**可申报、可记录、可还原**的数据，于是抽出来。
 *
 * 🔴 `originalStoreOp` 是这条数据化的**承重字段**，不是备注：撤回要还原成「申报前它是什么」，
 * 而那个值只有在** pristine desc 上**才问得到（补丁一旦落下就再也问不到原值）。所以它由
 * highlight 的 plan（`planDiagnosticsHighlight`）在算计划时读出、随补丁一起携带，并由两处的
 * 试落盘**核对**：
 * 落盘时目标当前值 ≠ 申报的原值 = 图在算计划与落计划之间被人改过 ⟹ 拒落（不是照改）。
 * 还原成常量 `dontCare` 在内建 deferred 图上**恰好也对**（那里本来就是 store）——
 * 恰好对 = 判据抓不到写错的那一种。
 *
 * ⚠ **按名字定位，绝不按下标**：动态插拔会让 pass 下标漂移，而名字不会——与
 * `OffGraphWorkDecl::anchorPass` 同一条教训（见 `offgraph_contract.cppm`）。
 *
 * ⚠ 指定初始化（AGENTS 红线二）。
 */
export struct RgStoreOpPatch {
	std::string passName;                              ///< 被改的 pass 名
	std::string attachment;                            ///< 该 pass 上的 attachment 名
	RgUsage usage = RgUsage::depthWrite;               ///< 改该 pass 上哪条 usage
	RgStoreOp newStoreOp = RgStoreOp::store;           ///< 改成什么
	RgStoreOp originalStoreOp = RgStoreOp::store;      ///< 申报时的原值（撤回还原吃它）
};

/**
 * pass 级动态插拔的**申报单**（B2-5）：「插哪个 pass、排在谁之前、随它生效哪些补丁」。
 *
 * 为什么「插哪」是**名字**（`insertBefore`）而不是下标：动态插拔会让下标漂移，而「排在谁之前」
 * 不会。这是 `RgStoreOpPatch` 那条「按名字定位」的同一个教训用在插入点上——用下标的话，
 * 「先撤 A 再插 B」会按 A 存在时的下标插 B，**插对了没人知道，插错了也没人报错**。
 * 空串 = 追加到图末。
 *
 * 为什么补丁与插入在**同一张单子**上：插拔必须是一次事务（要么 pass 与补丁一起进图、要么都不进）。
 * 分两步调的话，第一步成功第二步失败 = 图里留下一个 load 未定义内容的 pass，而它**编译得过**
 * （编译器只在前驱声明 dontCare 而后续有人 load 时拒绝——正好是这里想抓的形态，但错误会漂到
 * 别处报）。单子形态下试编译跑在整张单子上，失败整张不落账。
 *
 * ⚠ 指定初始化（AGENTS 红线二）。
 */
export struct RgPassDeclaration {
	RgPassDesc pass;  ///< 要插入的 pass（name 同时是撤回的键）
	std::string insertBefore;  ///< 排在这个 pass 之前（空 = 图末）
	std::vector<RgStoreOpPatch> patches;  ///< 随本 pass 一起生效的跨 pass 补丁
};

/**
 * highlight pass 的**装饰计划**（B2-5）= 「一张申报单 + 本图能不能插」。
 *
 * 为什么把装饰拆成 plan + apply：启动期装饰与运行期 `DynamicRenderGraph::declarePass` 吃的是
 * **同一份计划**（同一个纯函数），于是「出厂图」与「运行期插回同一 pass」逐字段同源——
 * A→B→A 往返逐位相同的判据才不是自证（若运行期自己拼一份 desc，拼错也照样「往返一致」，
 * 因为两边都错）。计划是**纯函数**产物：只读 desc（角色查表），不写、不抛
 * （不适用时 `applicable = false`）。
 *
 * 启动期装饰落图后，计划本体**不丢**：它随 `CompiledGraphResult` 交给
 * `DynamicRenderGraph::adoptPass` 登记为「可撤」——撤回要还原的原值就在这张单子上，
 * 装饰落图之后再也问不到（见 `RgStoreOpPatch::originalStoreOp`）。
 */
export struct RgHighlightPlan {
	bool applicable = false;  ///< 本图有没有 highlight 可插的位置（无颜色消费者 ⇒ false）
	RgPassDeclaration decl;   ///< 申报单（applicable=false 时无意义）
};

/**
 * **图事实层**判据：编译图里是否有 deferred 光照 pass（`kind == drawLight` 且
 * `state == kDeferredLightState`）。
 *
 * 它与已删除的配置层 `RgGraphVariant::deferred` **从来是两件事**（2026-10-02 收口：此前
 * IZB 与 EVSSM 各写一份逐字相同的 `any_of` 现推）：消费方要的是"有没有人在跑 deferred
 * 光照 / 有没有 G-buffer 可消费"，不是"配置里 variant 写了什么"——自定义 Lua 图可以在
 * 内建 deferred 之外手写（或不写）light pass。原「两个真相源的分歧交给 gate_lint 交叉
 * 校验」随 variant 枚举删除（2026-10-18 刀②.1，git:docs/archive/图变体收敛_plan.md §4/§6.1-2：
 * 没有消费者的真相源）——**图事实自此是这一判据的唯一来源**。
 * @param passes 编译图 pass 序列（`CompiledRenderGraph::passes`）
 * @return true = 图里有 deferred 光照 pass
 */
export bool graphHasDeferredLight(std::span<const RgPassPlan> passes);

// ── 图事实查询面（债-129 S1a）──────────────────────────────────────────────────
// 「图里有没有 X」「X 的槽位是几」由本面**唯一**提供：配置层 / 装配层 / 工具层是消费者，
// 不是申报点（裁决句 → `git:docs/archive/配置正交性_plan.md` §5.2）。此前 6 处消费者各写一份
// `find_if(attachments, name==…)`，两份 FSR 判据的条件集已经漂到不同（4 条 vs 3 条）。
// 🔴 收口的是**编译图**上的现查；本模块自己的分区（`decorate` / `dynamic_render_graph`）另有
// 吃 `RgAttachmentDesc` 的同族扫描——那是提供方看自己的数据，不是重复申报（要收得先把谓词
// 模板化到两个附件类型，→ 债-129 S1b）。
//
// 🔴 **每条都必须有生产侧调用者**：无问者的查询面 = `OffGraphSchedule::isSchedulable` 第二
// （机制常驻、收益悬空，测试调用者不算消费者）。护栏 = source_checks 的图事实谓词对账
// （`graph_fact_predicate_checks`，按 `graph` 前缀扫本面导出项）。🔴 **别在这里"预留"谓词**：
// 本面落地当天，护栏就删掉了两条当时零问者的候选（存在性投影、按名查 pass 下标）——
// 它们会在 S1b 带着自己的问者一起回来。
//
// 🔴 **粒度取消费者需要的形状**（§8.2.0）：6 处现查里 5 处要**下标**、只有 1 处要真假，
// 所以底层返回 `optional<slot>` 而不是 bool——只出 bool 会被逼成「先判存在再自己扫下标」；
// 而「FSR 该读哪张色输入」是**策略**，住 L2（`graphFsrColorInput`），不许消费者各写一份链。
// 本面零发射、零设备、纯只读——plan-only 红线不在本面射程内（§4(a)）。

/**
 * 按名定位编译图附件（L1）。
 * @param attachments 编译图附件表（`CompiledRenderGraph::attachments`）
 * @param name 附件名（优先取本文件的 `kXxxName` 常量，不写字面量）
 * @return 槽位；nullopt = 图里没有这个名字的附件
 */
export std::optional<RgAttachmentSlot> graphAttachmentSlot(
	std::span<const RgCompiledAttachment> attachments, std::string_view name);

/**
 * 按 kind 定位编译图附件（L1）——与按名查**不同轴**，理由见 `kDepthName` 头注释。
 * @param attachments 编译图附件表
 * @param kind 附件种类
 * @return 槽位；nullopt = 图里没有该 kind 的附件（多条同 kind = 取第一条，与收口前的
 *         `izbPreFrame` 的 `find_if` 逐位同）
 */
export std::optional<RgAttachmentSlot> graphAttachmentSlotByKind(
	std::span<const RgCompiledAttachment> attachments, RgAttachmentKind kind);

/**
 * 图里是否有 (`kind`, `state`) 这一档 pass（L1；`graphHasDeferredLight` 的泛化）。
 * @param passes 编译图 pass 序列
 * @param kind pass 种类
 * @param state 动态状态名
 * @return true = 至少一个
 */
export bool graphHasPassState(std::span<const RgPassPlan> passes, RgPassKind kind,
	std::string_view state);

/**
 * **desc 侧**的 deferred 光照锚点：声明图里第一条 `kind == drawLight` 且
 * `state == kDeferredLightState` 的 pass 下标（审计 D5）。
 *
 * 🔴 与 `graphHasDeferredLight`（编译产物侧，吃 `std::span<const RgPassPlan>`）**是两个函数、
 * 不许合并**：两者输入类型不同轴——本函数吃的是**装饰前的意图**（`RgGraphDesc`，装饰器据此
 * 决定"这张图我能不能贴、往哪儿贴"），那边吃的是**编译产物**（装配期之后有人问"这图里有没有
 * deferred 光照"）。合并会把"查询面"与"改图前判据"搅在一起（同已删的 `:decorate_rtgi` 里那条
 * 「这里是 desc 侧，那边是编译产物侧」的轴）。
 *
 * 收口前这条判据有 5 份实现：4 份内联在 `render_graph:decorate{,_di,_rtgi}`（`find_if` 谓词
 * 逐字相同），第 5 份是 `render_graph_feature_compiler:helpers` 的 `deferredLightIndex`
 * （→ 该函数已删，`:plans_rtgi` 的两处调用直接吃本函数）。**问者 = 改图前的装饰器与 plan**，
 * 不是运行期。
 * @param desc 声明图（只读）
 * @return 下标；nullopt = 图里没有 deferred 光照 pass（装饰器据此跳过 / plan 据此报
 *         `missingAnchor`）
 */
export [[nodiscard]] std::optional<size_t> rgDeferredLightIndex(const RgGraphDesc& desc);

/**
 * **desc 侧**的 G-buffer 契约判据：`kGBufferAttachments` 契约表的每一通道都在
 * `desc.attachments` 里（审计 D4）。
 *
 * 查**全表**而非只查某个装饰真正引用的那几枚，唯一站得住的理由是「表就是契约」：缺任何一
 * 通道 ⟹ 这张图**不是** `deferredRenderGraphDesc` 产出的那张，deferred-only 的装饰不该往上
 * 贴。⚠ 它拦的是 `compileRenderGraph` **放过**的不完整契约（`emissive` 不被任何 pass 采样 ⟹
 * 缺了也不报错），不是「compile 会拒的形态」——两条不同类，别拿后者的口径来质疑本判据
 * （旧 `decorateSsrPass` 段头里那条与 S3-A 相反的理由已删，2026-10-16 收账）。
 *
 * 🔴 与 `rgDeferredLightIndex` 同一条轴：这是**装饰/计划前**的 desc 判据，编译产物侧要问
 * 附件请用 `graphAttachmentSlot`（不同输入类型，不合并）。
 * 收口前 6 份实现（5 份逐字相同的内联 + `helpers` 的 `gBufferContractHeld`）；两处现在都
 * 直接调本函数，`helpers` 里那份已删（它只剩 `planSsr` 一个问者，不值得留转调层）。
 * @param desc 声明图（只读）
 * @return true = 契约表齐全（这张图是 deferred 图）
 */
export [[nodiscard]] bool rgGBufferContractHeld(const RgGraphDesc& desc);

// ─── 图编辑原语（P1-d 单源；定义 = render_graph_facts.cppm）───────────────────────
//
// 🔴 **为什么这四条要抬进主接口**：收口前它们**每个消费模块各写一份**——`priorDepthWriter`
// 两份（`render_graph:decorate_helpers`（已删，T2）返回整条 `RgPassAttachment` ／
// `render_graph_feature_compiler:helpers` 返回 `std::string`）、`isColorAttachment` /
// `sampledColorName` / `swapchainColorConsumerIndex` 各两份（`render_graph:decorate` 的匿名
// namespace ／ `:helpers` 的导出版）。四对谓词体逐字同义**而不同源** ⟹ 改一处漂一处；而锚点
// 判据漂了的形态不是文案错，是「插入点整条挪位 → 图形态错、compile 照样过、画面静默错」
//（2026-10-18 的高亮破口就是同一条判据在 forward / deferred 两种图形态下的两次形状）。
// 消费方跨**两个模块**（`render_graph` 的装饰分区 + `render_graph_feature_compiler` 的 plan），
// 单源只能住在两者的公共依赖上 = 本模块主接口（先例 = 上面的 `rgDeferredLightIndex`，
// 它收口的正是同一个「装饰器与 plan 各有一份」形态）。
//
// ⚠ 这四条的名字**故意**不带 `graph` 前缀 ⟹ 不在 source_checks 的 `graph_fact_predicate_checks`
// 扫描面内（口径同上面两条 `rg*`：那条护栏判的是「编译图的查询面」，这里吃的是**装饰前**的
// `RgGraphDesc`）。另有一条只管**入口**的护栏 = source_checks 的 `production_decorator_checks`
// （禁止新增直接改真实 desc 的 `decorate*Pass`，→ docs/风格检查规则.md §15）：它只按
// `decorate<大写>…Pass` 这个约定名认函数定义，与本组四条的名字无关 ⟹ 本组改名不动任何检查项。

/**
 * **desc 侧**的 depth 写者反查：`insertIdx` 之前**最后一个**带 `depthWrite` 输出的 pass
 * （P1-d 单源；收口前两版同义并存，见本组段头）。
 *
 * 为什么从 `borrowDepthFromPriorWriter`（边查边改）拆成纯查询：B2-5 起「改前驱 storeOp」这件事
 * 要能被**记录 + 还原**（撤 pass 时必须还原成原值），于是补丁得先算成数据（`RgStoreOpPatch`）
 * 再由 apply 落盘 —— 边查边改的函数产不出「原值是什么」这条信息。带副作用那一半曾住在
 * `render_graph:decorate_helpers` 的 `borrowDepthFromPriorWriter`（它改的是 desc，不是判据；
 * 该分区与函数已随 T2 删除，plan 现在自己发 `patchStoreOp`）。
 *
 * 🔴 **返回整条 `RgPassAttachment` 而不是名字**（收口时以这一版为准）：highlight 的 plan
 * （`planDiagnosticsHighlight`）还要读 `storeOp`
 *（只在真的需要改时才发补丁，且补丁的 `originalStoreOp` **只能在这里**读）；
 * 返回名字的那一版等于逼它再按 (pass 下标, usage) 反查一遍自己刚拿到的那条 output。
 * @param desc 声明图（**只读**；判据不认名字只认 usage 角色）
 * @param insertIdx 插入点（不含）
 * @return {pass 下标, 那条 depthWrite 输出}；插入点之前无人写 depth 时 nullopt
 *         （高亮会糊成一片，判不支持）
 */
export [[nodiscard]] std::optional<std::pair<size_t, RgPassAttachment>> priorDepthWriter(
	const RgGraphDesc& desc, size_t insertIdx);

/**
 * 按名查附件是否算「色附件」（P1-d 单源；定义在 `render_graph_facts.cppm`）。
 *
 * 本判据的语义 = **不是主深度图**，不是「aspect 是颜色面」：depthOffscreen（阴影图那类）在这里
 * 按色处理，既有语义见 `tests/test_render_graph.cppm`
 * 「highlight 装饰：采样深度的全屏 pass（ao 形态）不算色消费者」的精确语义注记。
 * 名不在表内 = 未知，按色处理（原语义，未改）。
 *
 * 🔴 为什么写成穷尽 switch 而不是 `kind != depth`：本判据**没有上游穷尽闸门**——它能
 * 到达任何 `sampleRead` 输入（`validatePassRef` 只 gate `depthWrite`，读角色不限 kind），
 * 所以第五个 kind 会静默被判成「色附件」，把 `sampledColorName` 找到的「首个色消费者」
 * 换成那个附件 ⟹ 高亮/TAA/velocity 三处编辑的插入点一起挪位（图形态错，不是文案错）。
 * 与 `aspectOf` 那一族同一条理由：穷尽 switch 把「这一档算不算色」变成编译期必答。
 * @param desc 声明图（只读）
 * @param name 附件名
 * @return true = 按色附件处理（含「名不在表内」的未知档与 depthOffscreen）
 */
export [[nodiscard]] bool isColorAttachment(const RgGraphDesc& desc, std::string_view name);

/**
 * pass 的 sampleRead 输入里**首个色附件**的名字（无则 nullopt；P1-d 单源）。
 *
 * 必须排除 depth：ao pass（Phase 11 批 11.4）也以 sampleRead 读 depth，若只看 usage
 * 会把它误当成「消费成片」的点 → 高亮的 colorAtt 与 depthAtt 撞名 → 编译期报
 * "references attachment 'depth' more than once"。
 * ⚠ 「首个」这件事被多处装饰器依赖（色输入恒排 inputs 首位、GI/point_shadow/contact_shadow
 * 的新输入一律**追加在末尾**）——那些纪律的落点在各装饰器与 `:builtin`，本函数只给语义。
 * @param desc 声明图（只读；判色要吃附件表）
 * @param pass 被问的 pass
 * @return 附件名；nullopt = 没有 sampleRead 的色输入（= 不是成片消费者）
 */
export [[nodiscard]] std::optional<std::string> sampledColorName(const RgGraphDesc& desc,
	const RgPassDesc& pass);

/**
 * 「**写 swapchain 且** sampleRead 色附件」的 pass 下标（两条路线都是 tonemap；P1-d 单源）。
 *
 * 批 14.4 自当时的 taa 装饰器（`decorateTaaPass`，P2-c 第二半 / §7 T7b1 已退场）抽出为**共享锚点
 * 判据**（那条装饰器与 velocity 的 plan 认同同一个消费者；各写一份必然漂移）。🔴 **两条条件必须
 * 一起用**：deferred 图里「首个 sampleRead 色
 * 附件的 pass」是 light，它采的是 G-buffer 不是成片 ⟹ 只写后半句就是 2026-10-18 修掉的那个
 * 高亮破口（历史与判据 → skill `kdx-render-feature` 的「常见失效形态」）。
 *
 * 刻意要求「写 swapchain」：自定义 blit 上屏图用 blit 上屏（transferRead 不是 sampleRead）
 * ⟹ 返回 nullopt，链上装饰器都自动不参与该图形态。
 *
 * 这条是本模块装饰纪律里**用得最多**的锚点：今天六处调它（`:plans` 五 +
 * `:plans_highlight` 一）。链上其余成员都已并进 plan，最后一枚 `decorateAoApplyPass` 已随
 * §7 T7b2b2 退场。链上的**次序**今天不再由
 * 装饰器自己判：目录 `after/before` + `checkAdoptionOrder`（行为矩阵 =
 * `tests/test_render_graph_order.cppm`）；新增链效果请**走 plan/ops**，别再写第二枚装饰器
 * （入口由 source_checks 的 `production_decorator_checks` 拦住 → docs/风格检查规则.md §15）。
 * @param desc 声明图（只读）
 * @return 下标；nullopt = 图里没有成片消费者（自定义 blit 上屏图 = 装饰器据此判「不适用」）
 */
export [[nodiscard]] std::optional<size_t> swapchainColorConsumerIndex(const RgGraphDesc& desc);

/**
 * 图里是否有 pass **消费绘制段** `"transparent"`（判据 = `pass.drawSource`，不是 state）。
 *
 * 为什么按段名而不是按状态名：`state` 是动态状态（渲染期那套 blend/深度写开关），
 * `drawSource` 才是"这个 pass 画 FrameDrawList 的哪一段"。自定义图完全可以拿
 * `state = "opaque"` 的状态去画透明段（虽然那会关掉混合）——要问的是"有没有人画它"，
 * 只有 drawSource 答得了。
 *
 * 唯一生产问者 = 装配期的启动对账（`main_scene`：有 BLEND 材质而本判据为假 ⟹ 拒启动）。
 * 背景：图变体收敛刀②.2 删 forward 后，透明段照旧排序、照旧没人画、照旧不出声，
 * 交付场景（bistro 0 BLEND）完全看不出来 → `git:docs/透明混合管线_plan.md` §0。
 *
 * @param passes 编译图 pass 序列
 * @return true = 至少一个 pass 的 drawSource == "transparent"
 */
export bool graphDrawsTransparentSegment(std::span<const RgPassPlan> passes);

/**
 * FSR 色输入优先级链 `bloom_out > water_out > ao_applied > taa_out > ssr_applied > scene_hdr`
 * 的**唯一来源**（L2）。
 *
 * 为什么这是「一个事实」而不是几枚布尔：AO 必须乘在时域滤波**之前**（批 13.6 实测：乘在之后
 * = 噪声零平均，占残余 shimmer 62%，而 FSR 就是时域滤波器 ⟹ 不接 `ao_applied` 就等于把 13.6
 * 的收益整条丢掉），而 `taa_out` 自批 13.5 起已在**基空间**（TAA 自己 un-jitter 过）、
 * `ao_applied` / `ssr_applied` / `scene_hdr` 带抖动 ⟹ 「接哪张」与「`jitterOffset` 怎么申报」
 * 是同一件事的两面，分成两处写就必然出现「三个分支两个恰好对、一个必错，且错了不报错、VVL 不抓、
 * 症状只是糊」（`Renderer::initFsr` 收口前注释的原话——**这句原话今天读来还保守了**，见下）。
 *
 * 🔴 **本链必须与装配层 `assembleHdrAoChain` 的 tonemap 色输入链逐档同序**：两者回答的是同一个
 * 问题（「HDR 累加 → 各施加点这条链的**链头产物**是哪张附件」）。收口前它有两份，而两份**各漏过
 * 一档，且漏的不是同一档**：
 *  - `computeFsrUsable` 漏 `ao_applied`（S1a 随两处合一消掉）；
 *  - `initFsr` 漏 `ssr_applied`（🔴 **2026-10-16 实测补上**）：图里有 `ssr_applied` 而链头落不
 *    到它时，tonemap 读 `ssr_applied` 而 FSR 读 `scene_hdr` ⟹ **SSR 整条静默丢掉**。两档格式与
 *    分辨率同为 `rgba16_sfloat` 渲染网格 ⟹ 不崩、不报错、VVL 不抓，症状只是「SSR 开了但画面
 *    没反射」。
 *    ⚠ 补它当时的触发形态写的是「`ssr + aa=fsr + 图无 ao 附件`（= 已退场的 `decorateAoApplyPass`
 *    跳过条件 2，判点现由 `planAoApply` 承担）」——**那条跳过条件已随债-129 S3-A 删除，这个形态今天到不了了**：同配置下 ao_apply
 *    会照插 ao 引用，缺附件直接被 `compileRenderGraph` 拒掉、进程起不来。论证与「为什么仍然
 *    保留这一档」逐条记在 `render_graph_facts.cppm` 的实现处，本处不重述。
 *    ⟹ 本档现在是**门控性质**造成的不可达，不是链本身错了：门控一变它就可能重新可达，而两条链
 *    的结构同序是硬要求（删档 = 重新打开上面那个洞）。
 *  - P1-E1 起水面是链尾第五档（`water_out`）：水面逐像素重混但不重投影，输出保留输入的抖动
 *    相位；它的 `baseSpace` 由「下一档是不是 `taa_out`」决定（理由 → 实现处）。
 *  - G1 起 bloom 是链尾第六档（`bloom_out`）：规则与水面逐字相同（不重投影、只重混 + 加辉光），
 *    且它与 `water_out` 的 baseSpace 判定各自独立（两者都只看 `ao_applied` / `taa_out`）。
 * ⟹ 单测以「六枚附件在/不在的 **64 种组合**」钉住两链同解（期望值按装配层那条链的**顺序覆盖**
 * 写法独立算出，不抄本函数）。🔴 **再加档时必须同步两处**：`assembleHdrAoChain` 要按档**条件
 * 领建 RT 堆槽**（门关 = 堆槽零变化，那是逐位性质），所以它吃不了本函数，64 组合表是当前形态下
 * 能做到的最强判据——把两处真正合一（链只问一次、槽按答案领）是 S1b 的候选收口对象。
 *
 * @param attachments 编译图附件表
 * @return 色输入；nullopt = 六档都不在图里（= FSR 没有色输入可接）
 */
export std::optional<RgFsrColorInput> graphFsrColorInput(
	std::span<const RgCompiledAttachment> attachments);

/**
 * 解析 FSR 的三个输入附件（L2）。缺位不报错、只留空 optional——装配层据此**不接**，
 * Renderer 据此**抛**（两处都要能指名缺的是哪一个，所以判据带内容而不只是一个 bool）。
 * @param attachments 编译图附件表
 * @return 三个输入的解析结果（用 `complete()` 判齐备）
 */
export RgFsrInputs graphFsrInputs(std::span<const RgCompiledAttachment> attachments);

/**
 * 物化：语义计划 + 执行器解析出的 image/oldLayout → ImageMemoryBarrier2
 *（oldLayout 由执行器按 plan.oldLayoutDiscard 给 eUndefined 或跨帧/帧内追踪值）。
 * @param plan 编译产出的语义 barrier 计划
 * @param image 目标 image 句柄（执行器按 slot 解析）
 * @param oldLayout 旧布局（执行器追踪值或 eUndefined）
 * @return 填好的 vk::ImageMemoryBarrier2（queue family 均 IGNORED）
 */
export vk::ImageMemoryBarrier2 materializeBarrier(const RgBarrierPlan& plan, VkImage image,
	vk::ImageLayout oldLayout);

/**
 * 物化：buffer 屏障的语义计划 + 按名解析出的句柄 → BufferMemoryBarrier2
 *（句柄从 `registerBufferHandle` 的注册表取；未登记 / 空句柄 = Error，不静默跳过）。
 * offset/size 恒 0 / VK_WHOLE_SIZE（计划不带区间，整资源屏障）。
 * @param plan 编译产出的 buffer 屏障计划
 * @return 填好的 vk::BufferMemoryBarrier2（queue family 均 IGNORED）；失败带定位 Error
 */
export std::expected<vk::BufferMemoryBarrier2, Error> materializeBufferBarrier(
	const RgBufferBarrierPlan& plan);

/**
 * 校验 + 布局链推导 + barrier 计划生成（RgGraphDesc → CompiledRenderGraph）。
 * 失败返回带定位信息的 RenderGraphInvalid Error（名字引用、同 pass 读写冲突、
 * 读先于写、后续使用的写丢 store、swapchain 永不写等，见 impl）。
 *
 * `externalMemoryBarriers` = P3b 的**图外内存屏障声明**：每条把一组全局内存屏障掩码挂到
 * 一个 `beforePass` 锚点上，编译器把 plan 追加进该 pass 的 `RgPassPlan::memoryBarriers`
 * （执行器在图像 barrier 之后、pass 工作之前发）。`beforePass` 必须**恰好命中一个** pass。
 * 与上一条同款默认参数：既有调用点零改动。
 *
 * `externalBufferBarriers` = P3b-BUF 的**图外 buffer 屏障声明**：每条把一条带资源名的
 * buffer 屏障挂到一个 `beforePass` 锚点上，编译器把 plan 追加进该 pass 的
 * `RgPassPlan::bufferBarriers`（执行器在 image / memory barrier 之后物化发射，句柄按名
 * 向 `registerBufferHandle` 的注册表解析）。锚点规则与内存屏障**同一条**（恰好命中一个
 * pass），buffer 名不得为空。默认空 = 既有调用点逐位不变。
 * @param desc 渲染意图声明
 * @param externalMemoryBarriers 图外内存屏障声明（可空）
 * @param externalBufferBarriers 图外 buffer 屏障声明（可空）
 * @return 编译产物；校验失败返回 Error
 */
export [[nodiscard]] std::expected<CompiledRenderGraph, Error> compileRenderGraph(
	const RgGraphDesc& desc,
	std::span<const RgExternalMemoryBarrier> externalMemoryBarriers = {},
	std::span<const RgExternalBufferBarrier> externalBufferBarriers = {});

/** 缺省图 = forward HDR 链（defaultRenderGraph / defaultRenderGraphDesc）已删
 *  （2026-10-18 图变体收敛刀②.2，`git:docs/archive/图变体收敛_plan.md` §5：选路只剩「文件有
 *  attachments/passes = 自定义图，否则 = 内建 deferred」，forward 图在生产侧不可达后
 *  连本体一起删除；原 5-pass 图声明见本文件的 2026-10-18 之前版本，git history 可查）。
 */

/**
 * offscreen 图变体已删（2026-10-18 刀①，`git:docs/archive/图变体收敛_plan.md` §0/§2：三段渲
 * scene_rt + composite blit 的呈现图全仓零使用者；blit **机制**保留——Lua 词表仍可
 * 声明 blit pass，自定义图是它的生产者。原图声明见 `git show HEAD~:本文件`）。
 */

/**
 * Phase 7 D1（render_graph.lua variant="deferred"）：3-pass deferred 图——geometry pass
 * 把 opaque 段渲入 5 个 G-buffer RT（albedo rgba8_srgb / normal rg16_snorm oct /
 * worldPos rgba32_sfloat / metalRough rgba8_unorm / emissive rgba16_sfloat，显式格式见
 * kGBufferAttachments 词表）+ depth；light pass（drawLight kind）全屏采样 5 RT + 逐灯 GGX
 * 渲入 scene_hdr；
 * tonemap pass（drawLight，Phase 8 批次 ①）ACES 上屏 swapchain（present 由图派生）。
 * 本图为 exclusive 变体。静态单例。
 * @return deferred 图声明（引用）
 */
export const RgGraphDesc& deferredRenderGraphDesc();

/**
 * base 图 finalize（原 `decorateShadowPass`，§7 T10 改名并把定义搬进 `:builtin`）：
 * 追加 `shadow_map`（kind=depthOffscreen，格式 = kShadowMapFormat，边长 = 入参 mapSize）+
 * 每级一个 **depth-only** drawMesh pass（state="shadow"、drawSource="shadow"），插在**图首**
 * ——阴影深度不依赖相机深度，放最前使 barrier 推导最短，且保证它先于任何读阴影图的 pass。
 *
 * 🔴 **这是 base 图的构造，不是特性编辑**：永远没有 plan，也不进 `compileFeatures`。调用点 =
 * 装配层构造 base 图的无条件段（`finalizeBaseGraph`，与 reserved 附件同一段）；catalog 的
 * base 名字表与 builtin selfCheck 吃它当形状源（skill `kdx-render-feature` §0.4 不变量 2）。
 *
 * 阴影段（`drawSource="shadow"`）现在真的有 draw：载体 = `FrameDrawList::shadowCalls`
 * （逐 cascade 分段，边界数组 `shadowBoundaries`、取段 `shadowSegment(c)`；源几何与主视野
 * 不同 ⟹ 独立向量不拼进 calls，见 frame_draw_list.cppm 该字段注释）。
 *
 * 门控在**渲染侧** = `configs/shadow.lua` 的 `mode`（形态表 drawAtlas，唯一真相源见
 * docs/shadow_routes_plan.md）：`mode = "none"` 或无投影体 ⟹ 段内零 draw、只清深度（近乎免费）、
 * 图内全是 1.0 = 无遮挡 ⟹ 采样结果恒为全亮 ⟹ 成片逐位不变（D10 纪律换了落点，没换）。
 * @param desc 图声明（原地修改：追加 attachment + 图首插 pass）
 * @param mapSize 阴影图边长（调用方传入 scene_data::kShadowMapSize —— 图模块不认识 scene
 *        data 契约，故不做隐式依赖；分块 = shadowAtlasColumns / shadowTileSize / shadowTile）
 *        ⚠ 本函数**不校验它**：extent 用这个入参、分块尺寸却用常量 kShadowMapSize 推，
 *        两者只在 mapSize == kShadowMapSize 时自洽（判据 = tests 组 8 的隐式耦合用例）。
 */
export void buildShadowBasePasses(RgGraphDesc& desc, uint32_t mapSize);

// picking pass 装饰（`decoratePickingPass`）已随长程计划 §7 T8（2026-12-08）退场：
// 定义、只服务它的那条 depth 写者谓词、本声明，以及 `PRODUCTION_DECORATOR_ALLOWLIST` 里那条
// 登记，一起删除；同批删掉装配层的原位 `adoptFeature("diagnostics.picking")` +
// `compileFeatures` 的 skip 参数。拾取现在只有一条来路 = feature id `diagnostics.picking`
// → `planDiagnosticsPicking`（`render_graph_feature_compiler_plans_picking.cppm`）+
// `applyFeaturePlan`，由 `compileFeatures` 与链上特性同批落图。
// 原接口注释里那三条契约（锚点 = 首个带 depth 输出的 opaque drawMesh pass、object_id 用
// r32_uint 且 clear **四个分量全零**、picking 管线侧 depthWrite=false 不污染后续段）逐条搬进
// 那个 plan 函数与本文件段尾的退场说明，没有随之消失；原 `return false` 的「图形态不支持」
// 现在是带码的结构化拒绝（`missingAnchor` / `missingRole`）。退场理由 →
// 下方「已退场的装饰器」段。

// highlight 的旧可逆配方（`planHighlightDecoration` / `applyHighlightPlan`）已随 §7 T9c
// （2026-12-08）删除：今天只有一条来路 = `planDiagnosticsHighlight`（`:plans_highlight`）
// 产出 ops、`compileFeatures` 落图，并从已应用 plan 派生 `RgHighlightPlan` 供运行期撤回
// （`RgStoreOpPatch::originalStoreOp` 的论证见上面的类型注释）。运行期插回仍走
// `DynamicRenderGraph::declarePass`，吃同一形态的申报单。

/** 级联分块在 2×2 图集上的子矩形（视口 + renderArea）。
 *  N=4 时图集 2S×2S，四块各 S×S：cascade0 (0,0) / 1 (S,0) / 2 (0,S) / 3 (S,S)。
 *  采样端用同一块置把光空间 uv 叠上来（shadow.slang readShadowAtlas）——两侧必须同源，改一处即可。
 *  @param c 分块号
 *  @param tileSize 单块边长
 *  @return {x, y, w, h}（与 RgPassDesc::viewport 同布局）
 */
/** 图集整幅（永远 kShadowMapSize，不随级数变）。图集 = 列数×列数块，每块边长 = 整幅/列数。
 *
 * ## 为何总预算固定、而不跟级数走
 * 总纹素预算固定 = **加级联的代价是每块变细，不是白占画布**。
 * - 1 级：1 块 = 整幅（2048²）——分辨率最高；
 * - 4 级：4 块 = 1024² 每块，远级变粗但覆盖范围变大（这正是 CSM 的本意）。
 * 另外本场景开销**顶点主导**（实测：2.8M 三角形的光梲化），图尺寸对时间影响极小，
 * 所以额外分辨率几乎免费——这也是为何无需在级联间做分辨率取舍。
 *
 * @param count 生效级数
 * @return 列数（1 → 1，2 → 2，3/4 → 2） */
export inline uint32_t shadowAtlasColumns(uint32_t count) {
	return count <= 1u ? 1u : 2u;
}

/** 单块边长 = 图集整幅 / 列数。与 shadowTile 的 tileSize 参同源，采样端从 scene data 拿它算块内 uv → 图集 uv。
 * @param cols 图集列数（shadowAtlasColumns）
 * @return 单块边长（像素） */
export inline uint32_t shadowTileSize(uint32_t cols) {
	return kShadowMapSize / cols;
}

/** 级联分块在图集上的子矩形（视口 + renderArea）。与采样端的块内 uv → 图集 uv 叠映（shadow.slang
 *  readShadowAtlas）同源；分块排布 = 列号 c%cols / 行号 c/cols。
 *  @param c 分块号
 *  @param tileSize 单块边长
 *  @param cols 图集列数（shadowAtlasColumns）
 *  @return {x, y, w, h}（与 RgPassDesc::viewport 同布局） */
export std::array<uint32_t, 4> shadowTile(uint32_t c, uint32_t tileSize, uint32_t cols) {
	return {tileSize * (c % cols), tileSize * (c / cols), tileSize, tileSize};
}
// 装饰次序判据（债-129 S3 的 `graphDecoratedTooLate`）已随 §7 T9c（2026-12-08）删除。
// 它的语义（「taa / ao_apply 已在图里 = 现在装饰太晚」）今天由目录 `after`/`before` +
// `checkAdoptionOrder` 承担，拒绝码 = `orderConflict`；行为矩阵 =
// `tests/test_render_graph_order.cppm`，机制沿革 = `docs/风格检查规则.md` §15.7。
// ⚠ ao_apply 的「taa 在图里」仍是**互斥**（不是次序），住在 `planAoApply` 本体。

// 🔴 **P2-b（2026-12-08，长程计划 §7 T6）退场的三枚旧图装饰**：`applyRtaoChannel` /
// `decorateContactShadowPass` / `decoratePointShadowPass` 的声明与定义都已删除（`kdx/` 内早已
// 零生产调用者）。四枚效果现在只有一条来路 = feature plan + `applyFeaturePlan`，feature id 与
// 计划函数见 `render_graph_feature_compiler_plans.cppm::featurePlanFunction`：
//  `contact_shadow.ss`（读 depth）/ `contact_shadow.rt`（不读）/ `point_shadows.rt` / `ao.rtao`。
// 原先由 `return false` 表达的「图不支持」改成 `RgRefusal`（`missingAnchor` / `missingRole`）。
// 契约（形状、幂等、锚点按角色不按名字、色附件排 inputs 末尾）留在那些 plan 函数的注释里，
// 退场理由与共享原语的存活情况 → 下方「已退场的装饰器」段。

// 🔴 **P2-c 第一半（2026-12-08，长程计划 §7 T7a）退场的链装饰器**：`decorateSsrPass` 的声明与
// 定义都已删除（`kdx/` 内早已零生产调用者）。SSR 现在只有一条来路 = feature id `ssr` →
// `planSsr`（`render_graph_feature_compiler_plans.cppm`）+ `applyFeaturePlan` / `adoptFeature`，
// 产物形状（两附件 + `ssr_trace`/`ssr` 两条全屏 pass + 换消费者色输入）与原装饰器逐字段相同
// —— 由 `tests/test_render_graph.cppm` 的形状组与
// `tests/test_render_graph_feature_compiler.cppm` 的 golden 各自钉住。
// 原三条跳过条件的现代表达：①「taa / ao_apply 已在图里 = 次序错」= 目录 `after` +
// `checkAdoptionOrder`（`orderConflict`，🔴 只在 adopt 入口生效：plan 不管次序）；
// ②「没有成片消费者」= `missingRole`（anchor `sceneColor`）；③「G-buffer 契约表不齐」=
// `missingRole`（anchor `gbuffer`，判据与"查全表"的理由 → `rgGBufferContractHeld` 的接口注释）。
// 缺 depth 照插、判定交回 compile 那条换契约（债-129 S3-A）**不变**。
// 退场理由与共享原语的存活情况 → 下方「已退场的装饰器」段。

// 🔴 **P2-c 第二半（2026-12-08，长程计划 §7 T7b1）退场的链装饰器**：`decorateTaaPass` 的声明与
// 定义都已删除（`kdx/` 内早已零生产调用者）。TAA 现在只有一条来路 = feature id `aa.taa` →
// `planTaa`（`render_graph_feature_compiler_plans.cppm`）+ `applyFeaturePlan` / `adoptFeature`，
// 产物形状（`taa_out` + 带 history 的 `taa_hist` 两附件 + `taa` 全屏 pass 插在成片消费者之前 +
// 换消费者色输入 + 帧末 `taa_commit` blit）与原装饰器逐字段相同 —— 由 `tests/test_render_graph.cppm`
// 的形状组与 `tests/test_render_graph_feature_compiler.cppm` 的真 deferred 图 golden 各自钉住。
// 原「找不到成片消费者」的 `return false` 现在 = `missingRole`（anchor `sceneColor`）；
// 「必须排在 highlight 之后」那条次序契约 = 目录 `aa.taa.after` + `checkAdoptionOrder`
// （🔴 只在 adopt 入口生效：plan 不管次序）。缺 depth 照插、判定交回 compile 那条换契约
// （债-129 S3-A）**不变**。退场理由与共享原语的存活情况 → 下方「已退场的装饰器」段。

// 🔴 **P2-c 第三半（2026-12-08，长程计划 §7 T7b2b2）退场的最后一枚链装饰器**：`decorateAoApplyPass`
// 的声明与定义都已删除（`kdx/` 内早已零生产调用者），**同一批**已从 `PRODUCTION_DECORATOR_ALLOWLIST`
// 划掉 → docs/风格检查规则.md §15.3。AO 施加点现在只有一条来路 = feature id `ao_apply` →
// `planAoApply`（`render_graph_feature_compiler_plans.cppm`）+ `applyFeaturePlan` / `adoptFeature`，
// 产物形状（`ao_applied` 附件 + `ao_apply` 全屏 pass 插在成片消费者之前 + 换消费者色输入、
// **无帧末 copy**）与原装饰器逐字段相同 —— 由 `tests/test_render_graph.cppm` 的形状组与
// `tests/test_render_graph_feature_compiler.cppm` 的真 deferred 图 golden 各自钉住。
// 原「图里已有 taa」那条 `return false` 现在 = `orderConflict`（anchor `aa.taa`，🔴 判点在
// **plan 本体**：它是**互斥**而不是次序，两条入口都拦得到，与 ssr / velocity 那条只在 adopt
// 入口生效的次序判据不同轴）；原「找不到成片消费者」= `missingRole`（anchor `sceneColor`）。
// 缺 `ao` 附件照插、判定交回 compile 那条换契约（债-129 S3-A）**不变**。
// 退场理由与共享原语的存活情况 → 下方「已退场的装饰器」段。

// 🔴 **P2-d（2026-12-08，长程计划 §7 T8）退场的最后一枚「待退」装饰器**：`decoratePickingPass`
// 的声明与定义（含只服务它的那条 depth 写者谓词）都已删除，**同一批**已从 `PRODUCTION_DECORATOR_ALLOWLIST`
// 划掉 → docs/风格检查规则.md §15.3。allowlist 当时剩 3 条 = shadow 基础图 finalize + RTGI trace/di
// 名单已清零（T2，2026-12-09：RTGI trace 那最后一枚形状源也删了）⟹ 今天扫描面里一枚 `decorate*Pass` 定义都没有。
// 拾取现在只有一条来路 = feature id `diagnostics.picking` →
// `planDiagnosticsPicking`（`render_graph_feature_compiler_plans_picking.cppm`），与链上特性同批由
// `compileFeatures` 落图（装配层的原位 adopt 与 skip 参数已删）。契约与形状 → 本文件里那条指针块
// （原声明位置）+ 下方「已退场的装饰器」段。

// ── 已退场的装饰器（逐条留指针，别在别处另抄一份"谁还在"）──────────────────────────
//
// decorateAoApplyPass 已退场（2026-12-08，长程计划 §7 T7b2b2）。
// decorateRtgiTracePass 已退场（T2，2026-12-09）：trace 生产路径 = planRtgiTrace 显式 ops
// （形状住 `render_graph_feature_compiler:plans_rtgi` / `:plans_rtgi_attach` /
// `:plans_rtgi_passes` / `:plans_rtgi_denoise`）。
// 🔴 **P2-b（§7 T6）退场的三枚**：`decorateContactShadowPass` / `decoratePointShadowPass` /
// `applyRtaoChannel`。生产路径 = catalog + `featurePlanFunction` + `applyFeaturePlan`：
//  - 接触阴影 ss / rt 档 → `planContactShadowSs` / `planContactShadowRt`（`contact_shadow.ss` /
//    `contact_shadow.rt`）；
//  - 前向点光硬阴影 rt 档 → `planPointShadowRt`（`point_shadows.rt`）；
//  - RTAO 通道 → `planRtao`（`ao.rtao`，`replacePassIdentity` + `appendInput`）。
// 原先由返回值 `false` 表达的「图不支持」现在是带码的结构化拒绝（`missingAnchor` /
// `missingRole`）。行为与拒绝面由 `tests/test_render_graph.cppm` 与
// `tests/test_render_graph_feature_compiler.cppm` 继续钉住。
// 🔴 **P2-c（§7 T7a / T7b1 / T7b2b2）退场的链装饰器**：`decorateSsrPass` / `decorateTaaPass` /
// `decorateAoApplyPass`。今天链上效果只有一条来路 = feature id → plan（`planSsr` / `planTaa` /
// `planAoApply`，`render_graph_feature_compiler_plans.cppm`）+ `applyFeaturePlan` / `adoptFeature`。
// 原接口注释里的形状契约（ssr 两附件 + trace/apply + 换色输入 + depth 补丁；taa 两图 + 帧末
// commit + 换色输入；ao_apply 一附件 + 施加 + 换色输入）逐条搬进了对应 plan 的注释。
// 原「装饰太晚」的次序早退 → 目录 `after`/`before` + `checkAdoptionOrder`（拒绝码
// `orderConflict`，行为矩阵 = `tests/test_render_graph_order.cppm`）；ao_apply 的「taa 在图里」
// 是**互斥**、仍住在 `planAoApply` 本体。原「找不到成片消费者」→ `missingRole`（anchor
// `sceneColor`）。
// 🔴 **P2-d（§7 T8）退场的最后一枚**：`decoratePickingPass`。拾取现在只有一条来路 =
// `diagnostics.picking` → `planDiagnosticsPicking`（`render_graph_feature_compiler_plans_picking.cppm`）：
// 一条 `appendAttachment`（object_id，r32_uint）+ 一条 `insertPassAfter`（锚点 = 首个
// `drawSource=="opaque"` 且带 depthWrite 输出的 drawMesh pass），两张输出（object_id clear
// **四个分量全零** + 借来的 depth load/store）。
// decorateRtgiDiPass 已退场（D1b，2026-12-09）：DI 生产路径 = planRtgiDi 显式 ops。
// ⚠ 共享原语：`swapchainColorConsumerIndex` / `sampledColorName` / `priorDepthWriter` /
// `isColorAttachment`（`:facts` 定义）仍服务 `:plans` + `:plans_highlight`；
// `borrowDepthFromPriorWriter`（`:decorate_helpers`）已删（T2）——plan 用 `priorDepthWriter`
// 查前驱、再发 `patchStoreOp` 补 store。问者数 = `render_graph_facts.cppm` 段头（现算，别凭记忆）。


/** G-buffer 附件契约条目 + 契约表（名字 + 格式串）——已移入叶子模块 gbuffer_contract。 */

/**
 * 编译期自检（无 GPU）：构造合法/非法图样本跑 compileRenderGraph，返回全部
 * 失败描述（空 = 通过）。覆盖：默认/deferred/blit 拓扑、引用不存在、读先于写、
 * 同 pass feedback、DontCare 后使用、缺段名、blit 拓扑错误、swapchain 永不写、
 * 格式词表成员/映射 + 默认图结构断言。main 启动期 debug 日志通道消费。
 * @return 失败描述列表（空 = 全部通过）
 */
export std::vector<std::string> renderGraphSelfCheck();

/**
 * Phase 7 D1（架构债务续账步骤 2 自 Resources 搬入本模块——kGBufferAttachments 契约表
 * 的装配函数留在契约表本家）：确保 deferred G-buffer 5 个 offscreen RT 并返回其
 * SAMPLED_IMAGE 堆槽（[0]albedo [1]normal [2]position [3]metalrough [4]emissive）。
 * 名字/格式 = kGBufferAttachments 单一真相源（与 deferredRenderGraphDesc 共享）；
 * drawFrame 图循环对同名同格式 ensure 命中复用、堆槽跨 resize 复用，light 管线 baked
 * 有效。extent = 当前 swapchain。**调用序契约**：仍在装配后期、Renderer 前调用；RT
 * 采样槽走运行时段，不再插入几何/纹理契约段。
 * @param rts RT 缓存（ensure/heapSlot）
 * @param swapchain 交换链层（extent）
 * @return 5 个 heap 槽（kGBufferAttachments 序）；Error = RT 创建 / 槽分配失败
 */
export std::expected<std::array<uint32_t, 5>, Error> ensureDeferredGBufferSlots(
	RenderTargetCache& rts, Swapchain& swapchain);

/**
 * Phase 8 批次 ①（架构债务续账步骤 2 自 Resources 搬入本模块）：确保 HDR 累加链
 * scene_hdr RT（名字/格式 = kSceneHdrName/kSceneHdrFormat 单一真相源，rgba16_sfloat
 * offscreen）并返回其 SAMPLED_IMAGE 堆槽（addTonemapEntry 烘焙 binding 4；tonemap pass
 * 采样）。调用时序同 ensureDeferredGBufferSlots——几何/纹理/env（deferred 还有
 * G-buffer）槽之后、Renderer 之前；drawFrame 图循环对同名同格式命中复用、堆槽跨
 * resize 不变。
 * @param rts RT 缓存（ensure/heapSlot）
 * @param swapchain 交换链层（extent）
 * @return scene_hdr 的 SAMPLED_IMAGE heap 槽；Error = RT 创建 / 槽分配失败
 */
export std::expected<uint32_t, Error> ensureSceneHdrSlot(
	RenderTargetCache& rts, Swapchain& swapchain);

/**
 * 水面 v0（2026-12-09）：确保 `water_out` RT（名字/格式 = kWaterOutName/kWaterOutFormat 单一
 * 真相源，rgba16_sfloat offscreen、storageImage=true）并返回 **sampled + storage 双槽**。
 * 消费者 = WaterPass（storage 槽烘进 compute mapping）+ tonemap（sampled 槽由图附件表解析）+
 * planWater（图声明）。调用时序 = `assembleHdrAoChain` 之后、WaterPass 构造之前；门关
 * （water.enabled=false）时**不调用**（图里没有 water pass，不领 RT）。
 * @param rts RT 缓存
 * @param renderExtent 本帧渲染网格（全分辨率）
 * @return sampled/storage 槽 + generation；Error = RT 创建 / 槽缺失
 */
export std::expected<RtgiStorageTarget, Error> ensureWaterOutSlot(
	RenderTargetCache& rts, vk::Extent2D renderExtent);

/**
 * VFX 合成图 `vfx_out`（见 kVfxOutName）：确保 RT（名字/格式 = kVfxOutName/kVfxOutFormat
 * 单一真相源，rgba16_sfloat offscreen、**非 storageImage**）并返回其 SAMPLED_IMAGE 堆槽。
 *
 * 消费者 = `tonemap_vfx` 变体条目（sampled 槽烘进 binding）+ plan（图声明：blit 写 /
 * graphics 写 / tonemap 采样读）。执行器 `ensureOffscreenAttachments` 之后按同名命中复用，
 * 所以这里先 ensure 的规格必须与图附件声明一致（默认 offscreen 档、全分辨率）。
 * 调用时序 = `assembleHdrAoChain` 内、`addTonemapEntry("tonemap_vfx")` 之前；门关
 * （图里没有 vfx pass）时**不调用**（不领 RT）。
 * @param rts RT 缓存
 * @param renderExtent 本帧渲染网格（全分辨率）
 * @return SAMPLED_IMAGE heap 槽；Error = RT 创建 / 槽缺失
 */
export std::expected<uint32_t, Error> ensureVfxOutSlot(
	RenderTargetCache& rts, vk::Extent2D renderExtent);

/**
 * 水面跨帧历史附件 `water_hist`（见 kWaterHistName）：全分辨率 rgba16_sfloat、默认 sampled
 * 规格（history=true、无 storage；写者是帧末 `water_commit` blit）。返回 SAMPLED_IMAGE 堆槽。
 * 消费者 = WaterPass 构造期烘 `g_waterHist` binding；调用时序与 ensureWaterOutSlot 同段。
 * @param rts RT 缓存
 * @param renderExtent 本帧渲染网格（全分辨率）
 * @return SAMPLED_IMAGE heap 槽；Error = RT 创建 / 槽缺失
 */
export std::expected<uint32_t, Error> ensureWaterHistorySlot(
	RenderTargetCache& rts, vk::Extent2D renderExtent);

/**
 * HDR bloom 链的四张 RT 的槽集合（G1；`ensureBloomSlots` 的返回）。
 *
 * 四张全部 sampled + storage 双槽（compute 写、后续段 / tonemap 读）。三个 1/4 分辨率档的
 * extent 口径 = `resolvedRtExtent({0,0}, kBloomScale, renderExtent)`（与执行器逐帧装配同一
 * 个函数，不手写 floor）；`out` 是全分辨率。
 */
export struct BloomSlots {
	RtgiStorageTarget prefiltered;  ///< `bloom_prefiltered`（1/4）
	RtgiStorageTarget blurH;        ///< `bloom_blur_h`（1/4）
	RtgiStorageTarget blurV;        ///< `bloom_blur_v`（1/4）
	RtgiStorageTarget out;          ///< `bloom_out`（全分辨率；tonemap 的色输入）
};

/**
 * HDR bloom（G1）：确保四张 RT（名字/格式 = `kBloom*Name` / `kBloomFormat` 单一真相源，
 * rgba16_sfloat offscreen、storageImage=true）并返回 **sampled + storage 双槽** 四枚。
 *
 * 消费者 = BloomPass 四个节点体（storage 槽烘进 compute mapping）+ `tonemap_bloom` 变体条目
 * （`out` 的 sampled 槽）+ planBloom（图声明）。调用时序 = `assembleHdrAoChain` 内、
 * `addTonemapEntry("tonemap_bloom")` 之前；门关（bloom.enabled=false）时**不调用**。
 * 🔴 规格必须与执行器逐帧 `ensureOffscreenAttachments` 对 storageImage 附件的那份逐项一致
 * （sampled 在前、storage 由 ensure 归一化追加），否则 `checkSpec` 当场报漂移。
 * @param rts RT 缓存
 * @param renderExtent 本帧渲染网格（全分辨率；1/4 档由本函数按 `kBloomScale` 算）
 * @return 四张图的 sampled/storage 槽 + generation；Error = RT 创建 / 槽缺失
 */
export std::expected<BloomSlots, Error> ensureBloomSlots(
	RenderTargetCache& rts, vk::Extent2D renderExtent);

/**
 * 标准透射（P2b）：确保 `transmission_color` RT（名字/格式 = kTransmissionColorName/
 * kTransmissionColorFormat 单一真相源，rgba16_sfloat offscreen、storageImage=true）并返回
 * **sampled + storage 双槽**。
 *
 * 消费者 = TransmissionCopyPass（storage 槽烘进 compute mapping）+ 透明段材质条目
 * （sampled 槽烘进 binding 55）+ planMaterialTransmission（图声明）。
 * 🔴 调用时序 = **C1 烘焙之前**（`wirePreBakeConsumerSlots`）：槽号一经烘进 mapping 即终身
 * 有效，晚领不报错、只是条目指到另一张图。规格必须与执行器逐帧 `ensureOffscreenAttachments`
 * 对 storageImage 附件的那份逐项一致（sampled 在前、storage 由 ensure 归一化追加），否则
 * `checkSpec` 当场报漂移。
 * 特性关（场景无 transmission>0）= **不调用**：不建 RT、不多领槽、默认场景逐位不变。
 * @param rts RT 缓存
 * @param renderExtent 本帧渲染网格（全分辨率）
 * @return sampled/storage 槽 + generation；Error = RT 创建 / 槽缺失
 */
export std::expected<RtgiStorageTarget, Error> ensureTransmissionColorSlot(
	RenderTargetCache& rts, vk::Extent2D renderExtent);

/**
 * A3d-1 材质标定 debug 视图：确保 `material_debug` RT（名字/格式 = kMaterialDebugAttachmentName/
 * kMaterialDebugFormat 单一真相源，rgba16_sfloat offscreen、storageImage=true）并返回
 * **sampled + storage 双槽**。消费者 = MaterialDebugPass（storage 槽烘进 compute mapping）+
 * planMaterialDebug（图声明）。门关（`material_debug = "off"`）= 不调用：不建 RT、不领槽。
 * @param rts RT 缓存
 * @param renderExtent 本帧渲染网格（全分辨率）
 * @return sampled/storage 槽 + generation；Error = RT 创建 / 槽缺失
 */
export std::expected<RtgiStorageTarget, Error> ensureMaterialDebugSlot(
	RenderTargetCache& rts, vk::Extent2D renderExtent);

/**
 * Phase 11 批 11.4：确保 SSAO 遮蔽量 RT（名字/格式 = kAoName/kAoFormat 单一真相源，
 * r8_unorm offscreen）并返回其 SAMPLED_IMAGE 堆槽（addTonemapEntry 烘焙 binding 6）。
 * 调用时序同 ensureSceneHdrSlot（其后），且**必须早于** addTonemapEntry。
 * @param rts RT 缓存（ensure/heapSlot）
 * @param swapchain 交换链层（extent）
 * @return ao RT 的 SAMPLED_IMAGE heap 槽；Error = RT 创建 / 槽分配失败
 */
export std::expected<uint32_t, Error> ensureAoSlot(
	RenderTargetCache& rts, Swapchain& swapchain);

/**
 * 债-178：确保接触阴影可见度 RT（名字/格式 = `kContactShadowName` / `kContactShadowFormat`
 * 单一真相源，r8_unorm offscreen，**渲染分辨率**）并返回其 SAMPLED_IMAGE 堆槽
 * （`addLightEntry` 烘 binding 17、`addContactShadowEntry` 写的那张图的采样侧）。
 * 调用时序同 `ensureAoSlot`，且**必须早于**两个 add*Entry（槽号一经烘进管线 binding 即终身
 * 有效，resize 换图只重写描述符内容）。
 *
 * 🔴 **门关不调用**（门 = configs/shadow.lua 顶层 `contact_shadow`，默认 false）：
 * 门关 = 不建附件、不建槽、图里没有这条 pass（**结构性**逐位不变，不是"有但旁路"），
 * 而 `light.frag` 的 binding 17 由调用点指向 1×1 白纹理（恒 1.0 = IEEE 精确旁路）。
 * @param rts RT 缓存（ensure/heapSlot）
 * @param swapchain 交换链层（extent）
 * @return contact_shadow RT 的 SAMPLED_IMAGE heap 槽；Error = RT 创建 / 槽分配失败
 */
export std::expected<uint32_t, Error> ensureContactShadowSlot(
	RenderTargetCache& rts, Swapchain& swapchain);

/**
 * 前向点光硬阴影：确保 `point_shadow` 旧 RGBA8 可见度 RT（名字/格式 = `kPointShadowName` /
 * `kPointShadowFormat` 单一真相源，offscreen，**渲染分辨率**）并返回其 SAMPLED_IMAGE 堆槽
 * （`addPointShadowEntry` 写那张图；P2-I I1 起真实消费走 binding 63 可见度 storage buffer，
 * 本槽仅保留旧图形态/条目映射兼容）。调用时序同 `ensureContactShadowSlot`，且**必须早于**
 * `addLightEntry`（槽号一经烘进 mapping 即终身有效，resize 换图只重写描述符内容）。门关
 * 不调用（门关 = 不建附件/槽，header `pointShadowWords = 0` 精确旁路）。
 * @return point_shadow RT 的 SAMPLED_IMAGE heap 槽；Error = RT 创建 / 槽分配失败
 */
export std::expected<uint32_t, Error> ensurePointShadowSlot(
	RenderTargetCache& rts, Swapchain& swapchain);

/**
 * 批 12.6 TAA：确保 taa_out / taa_hist 两块 RT（格式 = kTaaFormat 契约常量单一真相源，
 * rgba16_sfloat offscreen）并各领 SAMPLED_IMAGE 堆槽。
 * 调用时序同 ensureSceneHdrSlot，且**必须早于** addTaaEntry——槽号一经烘进管线 binding
 * 即终身有效，resize 换图只重写描述符内容（RenderTargetCache::ensure）。
 * 仅 TAA 开启时调用（门默认关 = 不领槽 = 堆槽布局与基线零差异）。
 * @param rts RT 缓存（ensure/heapSlot）
 * @param swapchain 交换链层（extent）
 * @return {taa_out 槽, taa_hist 槽}（addTaaEntry 的 binding 4/5）；Error = 建图失败
 */
export std::expected<std::array<uint32_t, 2>, Error> ensureTaaSlots(
	RenderTargetCache& rts, Swapchain& swapchain);

/**
 * 批 14.5 第三批：确保 AO 施加专用 pass 的 RT（名字/格式 = `kAoAppliedName` /
 * `kAoAppliedFormat` 单一真相源，rgba16_sfloat offscreen，**渲染分辨率**——它是时域滤波器的
 * 输入，必须与 scene_hdr / taa_out 同尺寸）并返回其 SAMPLED_IMAGE 堆槽。
 *
 * 调用时序同 `ensureTaaSlots`，且**必须早于** `addAoApplyEntry`。仅
 * `CompiledGraphResult::aoApplyDecorated` 为真时调用（门关 = 不领槽 = 堆槽布局与基线零差异）。
 * @return ao_applied RT 的 SAMPLED_IMAGE heap 槽；Error = RT 创建 / 槽分配失败
 */
export std::expected<uint32_t, Error> ensureAoAppliedSlot(
	RenderTargetCache& rts, Swapchain& swapchain);

/**
 * Phase 15 批 15.1 前半：确保 SSR apply pass 的 RT（名字/格式 = `kSsrAppliedName` /
 * `kSsrAppliedFormat` 单一真相源，rgba16_sfloat offscreen，**渲染分辨率**——它的消费者
 * （tonemap / taa / ao_apply / FSR）都在渲染网格上工作）并返回其 SAMPLED_IMAGE 堆槽。
 *
 * 调用时序同 `ensureAoAppliedSlot`，且**必须早于** `addSsrApplyEntry`。仅
 * `CompiledGraphResult::ssrDecorated` 为真时调用（门关 = 不领槽 = 堆槽布局与基线零差异）。
 * @return ssr_applied RT 的 SAMPLED_IMAGE heap 槽；Error = RT 创建 / 槽分配失败
 */
export std::expected<uint32_t, Error> ensureSsrAppliedSlot(
	RenderTargetCache& rts, Swapchain& swapchain);

/**
 * Phase 15 批 15.3 子步 B：确保 SSR trace pass 的 RT（名字/格式/缩放 = `kSsrTraceName` /
 * `kSsrTraceFormat` / `kSsrTraceScale` 单一真相源，rgba16_sfloat offscreen，**半渲染分辨率**
 * ——march 本体跑在半分辨率网格上，成本随像素数走）并返回其 SAMPLED_IMAGE 堆槽。
 *
 * extent 计算与执行器逐帧装配共用 `scaleRtExtent`（两处各写一份 floor = 每帧重建 RT）。
 * 调用时序同 `ensureSsrAppliedSlot`，且**必须早于** `addSsrTraceEntry`（槽号烘进 binding）。
 * 仅 `CompiledGraphResult::ssrDecorated` 为真时调用（门关 = 不领槽 = 零差异）。
 * @return ssr_trace RT 的 SAMPLED_IMAGE heap 槽；Error = RT 创建 / 槽分配失败
 */
export std::expected<uint32_t, Error> ensureSsrTraceSlot(
	RenderTargetCache& rts, Swapchain& swapchain);

/**
 * GTAO（`ao.gtao`，docs/ssgi_gtao_plan.md 阶段 2）：确保半分辨率 `gtao_raw` RT
 * （名字/格式/缩放 = `kGtaoRawName` / `kAoFormat`（r8_unorm）/ `kGtaoScale`，
 * storageImage=true）并返回 **sampled + storage 双槽**。
 *
 * 规格必须与 `planGtao` 的图附件声明逐项一致（执行器逐帧 `ensureOffscreenAttachments`
 * 从图声明派生；两侧漂了 `checkSpec` 当场报漂移/每帧重建）。extent 口径 = `scaleRtExtent`
 * （与执行器逐帧装配同一个函数）。
 * 消费者 = `GtaoTraceBody`（storage 槽写 `g_aoOut`）+ `addGtaoUpsampleEntry`（sampled 槽烘
 * `gtaoRawTex`）。仅在 `gtaoDecorated` 为真时调用（门关 = 不领 RT、不领槽）。
 * @param rtCache RT 缓存（ensure / heapSlot / storageSlot）
 * @param renderExtent 本帧渲染网格（全分辨率；半分辨率由 `scaleRtExtent(..., kGtaoScale)` 现算）
 * @return sampled/storage 槽 + generation；Error = RT 创建 / 槽缺失
 */
export std::expected<RtgiStorageTarget, Error> ensureGtaoRawSlot(
	RenderTargetCache& rtCache, vk::Extent2D renderExtent);

/**
 * SSGI（`gi.ssgi`，docs/ssgi_gtao_plan.md 阶段 3）：确保半分辨率 `ssgi_raw` RT
 * （名字/格式/缩放 = `kSsgiRawName` / `kSsgiRawFormat`（rgba16_sfloat）/ `kSsgiScale`，
 * storageImage=true）并返回 **sampled + storage 双槽**。
 *
 * 规格必须与 `planSsgi` 的图附件声明逐项一致（执行器逐帧 `ensureOffscreenAttachments`
 * 从图声明派生；两侧漂了 `checkSpec` 当场报漂移/每帧重建）。extent 口径 = `scaleRtExtent`
 * （与执行器逐帧装配同一个函数）。
 * 消费者 = `SsgiTraceBody`（storage 槽写 `g_ssgiOut`）+ `addSsgiApplyEntry`（sampled 槽烘
 * `ssgiRawTex`）。仅在 `ssgiDecorated` 为真时调用（门关 = 不领 RT、不领槽）。
 * @param rtCache RT 缓存（ensure / heapSlot / storageSlot）
 * @param renderExtent 本帧渲染网格（全分辨率；半分辨率由 `scaleRtExtent(..., kSsgiScale)` 现算）
 * @return sampled/storage 槽 + generation；Error = RT 创建 / 槽缺失
 */
export std::expected<RtgiStorageTarget, Error> ensureSsgiRawSlot(
	RenderTargetCache& rtCache, vk::Extent2D renderExtent);

/**
 * SSGI 阶段 4（批 4B）：确保时域/空间滤波链的五张半分辨率 `rgba16_sfloat` 附件：
 *  - `ssgi_temp` / `ssgi_guide` / `ssgi_filtered`：storage 双槽（compute 写）；
 *  - `ssgi_hist` / `ssgi_guide_hist`：history 单采样槽 + generation（帧末 commit blit 写）。
 * 规格必须与 `planSsgi` 的图附件声明逐项一致（storageImage / history 位），extent 口径 =
 * `scaleRtExtent(renderExtent, kSsgiScale)`（与 `ensureSsgiRawSlot` 同一口径）。
 * @param rtCache RT 缓存
 * @param renderExtent 本帧渲染网格（全分辨率；半分辨率由 `kSsgiScale` 现算）
 * @return 五张槽 + history generation；Error = RT 创建 / 槽缺失
 */
export std::expected<SsgiTemporalSlots, Error> ensureSsgiTemporalSlots(
	RenderTargetCache& rtCache, vk::Extent2D renderExtent);

/**
 * ReSTIR DI 的直出图 `rtgi_di_out`（full-res RGBA16F，compute 写）。
 * 与全分辨率 storage 图同规格（不 scale），无门关占位：
 * 本图只在 `rtgi.di` 门开且 pass 落图时申报，调用方只有 `RtgiDiFinal` 一个。
 * @return 采样槽 + storage 槽 + generation；Error = RT 创建 / 描述符缺失
 */
export std::expected<RtgiStorageTarget, Error> ensureRtgiDiOutSlot(
	RenderTargetCache& rtCache, vk::Extent2D renderExtent);

/**
 * ReSTIR DI 的 **full-res storage 图**通用 ensure（`rtgi_di_out` / reservoir / 表面历史共用）。
 * 与 `ensureRtgiDiOutSlot` 同规格（全分辨率、不 scale），格式名由调用方给（out/surf = signal、
 * reservoir = moment）。名字/格式必须与图侧附件行同值（否则执行器逐帧按图重建 ⟹ generation 漂）。
 * @param attName    附件名（吃 contracts 的 `kRtgiDi*Name`）
 * @param formatName 格式名（`kRtgiSignalFormat` / `kRtgiMomentFormat`）
 */
export std::expected<RtgiStorageTarget, Error> ensureRtgiDiStorageSlot(
	RenderTargetCache& rtCache, vk::Extent2D renderExtent, std::string_view attName,
	std::string_view formatName);

/**
 * ReSTIR DI 的**跨帧历史**附件（`rtgi_di_hist_res0/1` / `rtgi_di_surf_hist0/1`）：采样槽 +
 * generation。规格 = 默认 sampled 档（无 storage；写者是帧末 commit blit），逐字同
 * `ensureRtgiHistoryTarget`，只是把格式名解析收在本侧（不把它散到节点体）。
 * @param attName    附件名（吃 contracts 的 `kRtgiDiHist*Name` / `kRtgiDiSurfHist*Name`）
 * @param formatName 格式名（reservoir = `kRtgiMomentFormat`；surf = `kRtgiSignalFormat`）
 */
export std::expected<RtgiHistoryTarget, Error> ensureRtgiDiHistorySlot(
	RenderTargetCache& rtCache, vk::Extent2D renderExtent, std::string_view attName,
	std::string_view formatName);

/**
 * 实时 RTGI 去噪第一刀：取 à-trous **中间图**（`rtgi_atrous_a` / `rtgi_atrous_b`）的
 * **SAMPLED_IMAGE** 堆槽（下一轮的 `g_prev` 与上一轮的输出写槽）。
 *
 * 与共享 storage 图同规格（共用 `rtgiStorageSpec`），**按名参数化**：A/B 是**同一条
 * 契约的三个实例中的两个**（同格式、同缩放、同 storage+sampled 双 view，只有链上位置不同），
 * 与 signal/accum 那条「两条同值契约不合并」不冲突——那条的判据是「各自还要一份名字/格式
 * 常量」，这里格式与缩放**就是**共用的 `kRtgiSignalFormat`/`kRtgiSignalScale`，只有名字进来。
 * @param name 附件名（`kRtgiAtrousAName` / `kRtgiAtrousBName`；调用方只有装饰器拆出的节点体，
 *             门关 = 构造首行早退，无占位需求）
 * @return 该图的 SAMPLED_IMAGE 堆槽；Error = RT 创建 / 无采样描述符
 */
export std::expected<RtgiStorageTarget, Error> ensureRtgiAtrousSlot(
	RenderTargetCache& rtCache, vk::Extent2D renderExtent, std::string_view name);

/**
 * 实时 RTGI：取 `rtgi_diffuse`（第 3 轮 à-trous 输出，**半分辨率链内部数据**）的
 * **SAMPLED_IMAGE** 堆槽——`rtgi_upsample` 的 `g_diffuse` 输入。
 *
 * 与 `ensureRtgiAtrousSlot` 同规格（同一契约的第三个实例）。全分辨率联合双边上采样那一刀
 * （§6 刀 7）之后消费者 binding 52 改指 `rtgi_diffuse_full`，本图退为链内部：只有 upsample
 * 读它，所以**没有 enabled 形参**（门关 = 所有调用方首行早退；占位描述符的需求跟着 binding 52
 * 挪到 `ensureRtgiDiffuseFullSlot`）。
 * @param rtCache     RT 缓存（ensure / heapSlot）
 * @param renderExtent 当前**渲染**网格（半分辨率由 `resolvedRtExtent` 现算）
 * @return `rtgi_diffuse` 的 SAMPLED_IMAGE 堆槽；Error = RT 创建 / 无采样描述符
 */
export std::expected<RtgiStorageTarget, Error> ensureRtgiDiffuseSlot(
	RenderTargetCache& rtCache, vk::Extent2D renderExtent);

/**
 * 实时 RTGI 全分辨率联合双边上采样（§6 刀 7）：取 `rtgi_diffuse_full`（= 消费者 binding 52 的
 * **稳定名**）的 **SAMPLED_IMAGE** 堆槽。
 *
 * ## 两档
 *
 *  - `enabled = true`：全分辨率（跟随渲染网格）、`storageImage=true` + 一个全图 SAMPLED_IMAGE
 *    项（与 `rtgiStorageSpec` 同规格，extent 不同）；
 *  - `enabled = false`：ensure 一枚 1×1 `rtgi_diffuse_full_fallback`（默认 sampled 规格）并返回
 *    它的槽——binding 52 恒声明 ⟹ 恒要合法描述符（mapping 必须存在、内容门关不被观测；
 *    这条占位从前两代 `rtgi_accum_fallback` / 半分辨率 `rtgi_diffuse` 关档分支一路继承过来，
 *    消费者换指哪张图，占位就跟到哪儿）。
 *
 * 🔴 **调用时序 = `bakePipelineEntries` 之前**（transparent 条目要烘 binding 52，mapping 烘后
 * 不能换槽），且**必须早于** `addLightEntry`。resize 不换槽，启动期取一次终身有效。
 * @param rtCache     RT 缓存（ensure / heapSlot）
 * @param renderExtent 当前**渲染**网格（本图是全分辨率 ⟹ 直接用它，不再 scale）
 * @param enabled     实时链是否真的落图（= 图事实 `rtgiTraceDecorated`，不是配置意图）
 * @return binding 52 的 SAMPLED_IMAGE 堆槽；Error = RT 创建 / 无采样描述符
 */
export std::expected<RtgiStorageTarget, Error> ensureRtgiDiffuseFullSlot(
	RenderTargetCache& rtCache, vk::Extent2D renderExtent, bool enabled);

/**
 * 实时 RTGI 的探针先验（history-fix）：`rtgi_fixed`（一阶矩，rgba16f）的采样 + storage 槽。
 * 与 `ensureRtgiAtrousSlot` 同一规格（同格式同缩放同 storage+sampled），第三个实例直接复用。
 * @param rtCache RT 缓存
 * @param renderExtent 当前**渲染**网格（半分辨率由 `resolvedRtExtent` 现算）
 * @return 采样槽 + storage 槽 + generation；Error = RT 创建 / 描述符缺失
 */
export std::expected<RtgiStorageTarget, Error> ensureRtgiFixedSlot(
	RenderTargetCache& rtCache, vk::Extent2D renderExtent);

/**
 * 实时 RTGI 的探针先验（history-fix）：`rtgi_fixed2`（二阶矩，rgba32f）的采样 + storage 槽。
 * 与二阶矩图同规格（同 `kRtgiMomentFormat`、同半分辨率），只有名字不同。
 * @param rtCache RT 缓存
 * @param renderExtent 当前**渲染**网格
 * @return 采样槽 + storage 槽 + generation；Error = RT 创建 / 描述符缺失
 */
export std::expected<RtgiStorageTarget, Error> ensureRtgiFixed2Slot(
	RenderTargetCache& rtCache, vk::Extent2D renderExtent);

/**
 * 实时 RTGI 的**跨帧历史**附件（`rtgi_hist` / `rtgi_hist2`）：取采样槽 + 当前 generation。
 * 规格 = 默认 sampled 档（aspect eColor + 一个全图 SAMPLED_IMAGE 项，**无 storage**）——
 * 写者是帧末 commit/commit2 blit，不是 compute。调用方按名传（各历史的规格只差名字与格式，格式由调用方给）。
 * @param rtCache RT 缓存
 * @param name    附件名
 * @param extent  该附件 extent（半分辨率，由 `resolvedRtExtent` 算）
 * @param format  该附件格式
 * @return 采样槽 + generation；Error = RT 创建 / 无采样描述符
 */
export std::expected<RtgiHistoryTarget, Error> ensureRtgiHistoryTarget(
	RenderTargetCache& rtCache, std::string_view name, vk::Extent2D extent,
	vk::Format format);

/**
 * ReSTIR GI 第 1 段（门 `rtgi.realtime`）的三张 reservoir 图：采样 + storage 槽 + generation。
 *
 * 就是 `ensureRtgiMomentSlot` 的**按名参数化薄壳**（同 `kRtgiMomentFormat`、同半分辨率、同
 * `rtgiStorageSpec`）。开这一个函数的理由不是新规格，是**格式名解析要收在 rtslot 这一侧**
 * （`resolveRgFormat` 散到第二个模块 = 两份格式真相源）。
 *
 * 🔴 三张图**必须全领到**：少一张 = 节点体拿 0 号槽烘 shader object，而"0 号槽恰好是别的图"
 * 时 VVL 不响、画面只是某个通道错。调用点因此是一个循环 + 一个失败出口，不是三段独立判空。
 * @param rtCache      RT 缓存（ensure / heapSlot / storageSlot）
 * @param renderExtent 当前**渲染**网格（半分辨率由 `resolvedRtExtent` 现算，不传半尺寸）
 * @param attName      附件名（吃 `kRestirReservoirNames`，不写字面量）
 * @return 采样槽 + storage 槽 + generation；Error = RT 创建 / 描述符缺失
 */
export std::expected<RtgiStorageTarget, Error> ensureRestirStorageSlot(
	RenderTargetCache& rtCache, vk::Extent2D renderExtent, std::string_view attName);

/**
 * denoise 形状去噪尾（门 `rtgi.denoise_shape`）的**二阶矩档**附件：采样 + storage 槽 + generation。
 *
 * 与 `ensureRestirStorageSlot` 逐字同型——也是 `ensureRtgiMomentSlot` 的按名参数化薄壳
 * （同 `kRtgiMomentFormat`、同半分辨率、同 `rtgiStorageSpec`），**没有新规格**。
 *
 * 为什么不直接复用那个名字更长的（它功能完全相同）：那条链的接口注释钉的是
 * `kRestirScale == kRtgiSignalScale` 这条**它自己的**同值不变式，而本尾的缩放常量本来就是
 * `kRtgiSignalScale` 本体、不需要那条对账；更要紧的是**归属**——从去噪节点体里调一个叫
 * `ensureRestir*` 的函数，会让"这张 RT 属于哪条链"在代码里说不清，而排查 RT 漂移时那正是
 * 第一个要问的问题。多一个三行薄壳换一条清楚的归属，比省三行值。
 *
 * 🔴 用途只有三处，且都必须与图声明**同格式**（执行器 `ensureOffscreenAttachments` 的规格
 * 是从图上的 `att.format` 派生的，两侧不一致 `checkSpec` 的项数/规格对账当场报漂移）：
 *  ① `rtgi_denoise_accum2`（temporal 的第二条输出，storageImage=true）；
 *  ② à-trous 的 `g_m2` 两档（门关 `rtgi_fixed2` / 门开 `rtgi_denoise_accum2`）——两档同格式
 *    正是本刀把 accum2 从 rgba16f 改回 rgba32f 的**推论**，节点体因此只需按名领一次槽。
 *  ③ `rtgi_fixed_variance`（P2a 分通道档里 resolve 的第四条输出，同格式同缩放）——它顶掉的
 *    正是 ② 门关档那张 `rtgi_fixed2`，所以复用同一个规格是**构造性**的而不是顺手。
 * @param rtCache      RT 缓存（ensure / heapSlot / storageSlot）
 * @param renderExtent 当前**渲染**网格（半分辨率由 `resolvedRtExtent` 现算，不传半尺寸）
 * @param attName      附件名（吃 `kRtgiDenoiseAccum2Name` / `kRtgiFixed2Name`，不写字面量）
 * @return 采样槽 + storage 槽 + generation；Error = RT 创建 / 描述符缺失
 */
export std::expected<RtgiStorageTarget, Error> ensureRtgiDenoiseMomentSlot(
	RenderTargetCache& rtCache, vk::Extent2D renderExtent, std::string_view attName);

/**
 * 去噪尾的**半分辨率 aux 图**（viewZ / normal+roughness / YCoCg / 去噪输出）的采样 + storage
 * 槽 + generation。与 `ensureRtgiDenoiseMomentSlot` 同型，只是格式名由调用方给（`kRtgiDenoise*Format`）。
 *
 * 🔴 格式名必须与图侧附件表的行同值：执行器逐帧装配吃 `att.format`，本函数吃调用方传的
 * `formatName`；两侧漂了 = 启动期按 A 建、逐帧按 B 重建 ⟹ generation 每帧变 ⟹ 历史/AI 判据
 * 恒失效。调用点因此**只准**传 contracts 里的 `kRtgiDenoise*Format`，不写字面量。
 * @param rtCache      RT 缓存
 * @param renderExtent 当前渲染网格（半分辨率由 `resolvedRtExtent` 现算）
 * @param attName      附件名（吃 contracts 里的 `kRtgiDenoise*Name`）
 * @param formatName   格式名（吃 contracts 里的 `kRtgiDenoise*Format`）
 * @return 采样槽 + storage 槽 + generation；Error = RT 创建 / 描述符缺失
 */
export std::expected<RtgiStorageTarget, Error> ensureRtgiDenoiseAuxSlot(
	RenderTargetCache& rtCache, vk::Extent2D renderExtent, std::string_view attName,
	std::string_view formatName);

/**
 * Phase 14 批 14.4：确保逐像素速度场 RT（名字/格式 = kVelocityName/kVelocityFormat
 * 单一真相源，rgba16_sfloat offscreen）并返回其 SAMPLED_IMAGE 堆槽。
 *
 * 调用时序同 ensureTaaSlots，且**必须早于** addVelocityEntry——堆槽号一经烘进管线 binding
 * 即终身有效（`RenderTargetCache` 跨 resize 复用槽号）。
 * 仅速度场开启时调用（门默认关 = 不领槽 = 堆槽布局与基线零差异）。
 * @param rts RT 缓存（ensure/heapSlot）
 * @param swapchain 交换链层（extent = **渲染**分辨率，批 14.3 起 ≠ 后缓冲）
 * @return velocity RT 的 SAMPLED_IMAGE heap 槽；Error = RT 创建 / 槽分配失败
 */
export std::expected<uint32_t, Error> ensureVelocitySlot(
	RenderTargetCache& rts, Swapchain& swapchain);

/**
 * Phase 11 批 11.2：阴影图 RT（d32_sfloat depthOffscreen，aspect = eDepth）并返回其
 * SAMPLED_IMAGE 堆槽。extent = 2·mapSize（候逇 4 级 2×2 图集，切到 4 级时不需重建描述绑定）。
 *
 * **为何启动期必须建（而不是由 drawFrame 的 ensureOffscreenAttachments 顺手建）**：光照管线条目
 * 在启动期就把这个堆槽烘进 binding mapping，而堆槽号是 drawFrame 里首次 ensure 时才分配的——
 * 推荐顺序是先建实现。这与 ensureAoSlot / ensureSceneHdrSlot 同轴（启动期先领槽，每帧
 * ensure 命中缓存复用）。
 *
 * 消费方 = deferred light 条目（含 IZB/PCSS/EVSSM 变体）的 binding 12/13（forward 模型条目
 * 已随刀②.2 删除），与 shadow.slang 的声明成对。
 * @param rts RT 缓存（ensure/heapSlot）
 * @param mapSize 单块边长（图集整幅 = 2·mapSize）
 * @return 阴影图的 SAMPLED_IMAGE heap 槽；Error = RT 创建 / 槽分配失败
 */
export std::expected<uint32_t, Error> ensureShadowMapSlot(RenderTargetCache& rts, uint32_t mapSize);

/**
 * EVSSM 矩图的**图属 RT 附件规格工厂**（单一来源；plan 与节点体启动期 ensure 同吃这一份）。
 *
 * 形状：`evssm_moments`、offscreen、rgba16_sfloat、`kShadowMapSize²`、`kEvssmMipLevels` 级
 * mip、usage = STORAGE|SAMPLED、描述符 = 每 mip 一枚 STORAGE_IMAGE（General）+ 一枚全 mip
 * SAMPLED_IMAGE（ShaderReadOnly，与 light pass 的图布局转换一致）。extent 与 shadow_map
 * 同源（`kShadowMapSize`），不是窗口尺寸。
 * @return 未编译的图附件声明（plan 直接 append；节点体经 `compiledAttachmentFromDesc` +
 *         `graph_rt_spec::rtSpecFor` 转成 RT 缓存规格）
 */
export RgAttachmentDesc evssmMomentsAttachmentDesc();

/**
 * 共享 Hi-Z 深度金字塔的**图属 RT 附件规格工厂**（单一来源；plan 与后续节点体 ensure 同吃
 * 这一份）。形状：`hi_z`、offscreen、`rg32_sfloat`、extent = {0,0}（跟随渲染分辨率）、
 * `kHiZMipLevels` 级 mip、usage = STORAGE|SAMPLED、描述符 = 前 `kHiZMipLevels` 项 per-mip
 * STORAGE_IMAGE（General）+ 末项全 mip SAMPLED_IMAGE（ShaderReadOnly）。
 * @return 未编译的图附件声明（plan 直接 append；节点体经 `compiledAttachmentFromDesc` +
 *         `graph_rt_spec::rtSpecFor` 转成 RT 缓存规格）
 */
export RgAttachmentDesc hiZAttachmentDesc();

/**
 * 可替换上采样节点（阶段 1 `aa.fsr`）的**图属 RT 附件规格工厂**（单一来源；plan、
 * 启动期 ensure、节点体构造期 ensure 三处同吃这一份）。
 * 形状：`upscale_out`、offscreen、rgba16_sfloat、extent = {0,0}、extentScale = 0、
 * **extentBase = swapchain**（上屏分辨率）、storageImage = true（采样槽 + storage 槽）。
 * @return 未编译的图附件声明
 */
export RgAttachmentDesc upscaleOutAttachmentDesc();

/**
 * 阶段 3 自家上采样（`upscale.fsr_own`）的**图属附件规格工厂单源**：23 枚附件
 * （`upscale_tables` 资源表顺序：19 内部 + 3 中间共享 + `upscale_out`）。
 *
 * 规格（格式/extent 规则/mip/history/reserved/storageImage/描述符链）逐行由
 * `upscale_tables::upscaleResourceSpecs()` 派生；plan 落图、节点体构造期 ensure、A0 结构面
 * 三处吃这一份，避免"plan 声明 A、节点体 ensure B"那类槽号错配。
 * `binding` = `UpscaleBinding` 数值（调用方转回枚举查物理角色）。
 */
export struct RgUpscaleOwnAttachmentDesc {
	int32_t binding = 0;  ///< `UpscaleBinding` 数值（A0 契约值）
	RgAttachmentDesc desc;  ///< 图附件声明
};

/**
 * @return 23 枚自家上采样图属附件声明（顺序 = `upscale_tables` 资源表序）
 */
export std::vector<RgUpscaleOwnAttachmentDesc> upscaleOwnAttachmentDescs();

/**
 * 阶段 3B-1：登记自家上采样可训练参数缓冲（`kUpscaleParamBufferName`，`RgAttachmentKind::buffer`）
 * 的字节数到图侧 buffer 注册表（首编译之前调用；尺寸单一来源 = 生成契约
 * `UpscaleTrainableParams` 的 sizeof）。句柄不在此处：owner 运行时构造时 registerBufferHandle。
 */
export void registerUpscaleParamBufferAttachment();

/**
 * 阶段 3B-2a/3B-2b-1/3B-2b-2b/3B-2b-2c/3B-2b-2d/阶段 4 切片 2：训练图（`upscale.train`）图属图像
 * 附件规格。基础 14 枚（GT `training_gt` / 梯度 `training_dloss` / 块部分和
 * `training_loss_partial` / rcas 邻接 `training_rcas_dinput` / dParams 块部分和
 * `training_dparams_partial` / pass7 adjoint 块部分和 `training_accum_partial` / pass7 HR 局部
 * 梯度 `training_accum_dmask_local` + `training_accum_dluma_local` / LR 邻接
 * `training_accum_dmask` + `training_accum_dluma` / pass6 mask 邻接贡献
 * `training_instability_dmask` / pass5 4 旋钮块部分和 `training_reactivity_partial`；除
 * render 网格那几枚与 r32_sfloat dluma 两枚外均为输出分辨率 rgba32_sfloat；
 * `training_loss_readout` 为 1×1、`training_dparams_readout` 为 3×1 镜像）。
 * `temporal=true`（`loss="l2_temporal"`）追加末尾 5 枚：`training_prev_out`（history
 * rgba16_sfloat、无 storage）、`training_prev_gt`、`training_velocity`（render 网格）、
 * `training_temporal_diff`、`training_prev_out_dgrad`（切片 3a：时间维 warp 转置 adjoint 的
 * dL/d prev_out，输出分辨率 rgba32_sfloat）。plan 侧由 Lua 声明；节点体构造期按本工厂 ensure
 * （同 `upscaleOutAttachmentDesc` 单源规矩）。
 * @param temporal 是否返回 l2_temporal 形态（末尾追加 5 枚；false = 既有 14 枚逐位不变）
 * @return 14 或 19 枚图像附件声明（前 14 枚顺序不变）
 */
export std::vector<RgAttachmentDesc> trainingImageAttachmentDescs(bool temporal = false);

/**
 * 阶段 3B-2a/3B-2b-1/3B-2b-2b/阶段 4 切片 2/3a：登记训练 graph 的 buffer 附件字节数
 * （`training_gt_buffer` / `training_prev_gt_buffer` = 输出分辨率 `rgba32_sfloat` 原始字节 =
 * W*H*16；`training_velocity_buffer` = render 网格 `rgba32_sfloat` 原始字节；
 * `training_prev_out_dgrad_accum` = 输出分辨率 × `sizeof(TrainingAccumCell)` 24B；
 * `training_loss_scalar` = 16B float4 标量；`training_dparams` = 生成契约
 * `sizeof(UpscaleTrainableParamGrads)` 36B）。
 * 首编译之前调用；句柄由 training 运行时构造期 registerBufferHandle。
 * @param outputExtent 上屏/输出分辨率（GT 必须与之同尺寸，构造期 fail-fast 校验）
 * @param renderExtent 渲染网格（velocity 上传缓冲字节数来源）
 */
export void registerTrainingGraphAttachments(vk::Extent2D outputExtent, vk::Extent2D renderExtent);

/**
 * 点光 EVSSM 深度图集的图属 RT 附件规格工厂（`point_evssm_depth`、depthOffscreen、
 * d32_sfloat、atlasSize²；单 mip，默认 sampled 描述符 = SRO）。atlasSize =
 * `pointEvssmAtlasLayout(min(maxLights, kPointShadowEvssmMaxLights), faceResolution).atlasSize`。
 * @param maxLights 图集灯预算（内部夹到契约上限 8）
 * @param faceResolution 单面边长
 * @return 未编译的图附件声明
 */
export RgAttachmentDesc pointEvssmDepthAttachmentDesc(uint32_t maxLights,
	uint32_t faceResolution);

/**
 * 点光 EVSSM 矩图的图属 RT 附件规格工厂（`point_evssm_moments`、offscreen、rgba16_sfloat、
 * atlasSize²、`layout.mipLevels` 级 mip、usage = STORAGE|SAMPLED、描述符 = 每 mip 一枚
 * STORAGE_IMAGE（General）+ 一枚全 mip SAMPLED_IMAGE（SRO））。与深度图集共用同一份布局算术
 * （`pointEvssmAtlasLayout`），extent/mip 随策略参数走。
 * @param maxLights 图集灯预算（内部夹到契约上限 8）
 * @param faceResolution 单面边长
 * @return 未编译的图附件声明
 */
export RgAttachmentDesc pointEvssmMomentsAttachmentDesc(uint32_t maxLights,
	uint32_t faceResolution);

/**
 * 把 `RgAttachmentDesc` 声明转成 `RgCompiledAttachment` 形态的纯值视图（只用于启动期
 * `graph_rt_spec::rtSpecFor` 消费：aspect/frameStartDiscard 由 kind 推导，与编译期
 * `registerAttachment` 同一条 `aspectOf`/`frameStartDiscards` 来源）。不是第二个编译入口。
 * @param desc 图附件声明
 * @return 编译期同形记录（不含图内 slot）
 */
export RgCompiledAttachment compiledAttachmentFromDesc(const RgAttachmentDesc& desc);

}  // namespace Knodax
