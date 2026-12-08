export module render_graph;

import rlstd;
import rlvk;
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
//   storageImageRead  → General / ShaderRead / ComputeShader
//   storageImageWrite → General / ShaderWrite / ComputeShader
//   （storageRead / storageWrite 两档无布局 = buffer 档专属，见 RgAttachmentKind::buffer）
//
// 帧首规则（与既有实践逐位对齐，见 docs/vulkan概念.md "colorToDrawBarrier 的
// oldLayout"）：swapchain/depth 类 attachment 每帧首写 = oldLayout eUndefined +
// src TopOfPipe/eNone（内容按 loadOp 重建，旧布局不关心）；offscreen（持久图）
// 帧首 oldLayout = 上帧末真实布局（执行器跨帧追踪），src 仍 TopOfPipe/eNone
// （帧间已由 fence 同步）。帧内跨 pass 转换 src = 上次 usage 的 stage/access。
//
// blit pass（kind=blit）：无绘制，inputs[0](transferRead) → outputs[0]
// (transferWrite) 整幅拷贝（RGL_OFFSCREEN DIAG 转正的通路）。

namespace RGL {

/**
 * offscreen attachment 格式词表成员判定 = compile 校验入口（"inherit" 与全部具名为 true）。
 * 词表（字符串 → vk::Format，小写下划线命名，表驱动、扩展 = impl 加一行）：
 * "inherit" = 随 swapchain 格式（执行器解析 fallback）；具名覆盖 Phase 7 G-buffer 类
 * 显式 RT 需求（rgba8_srgb/rgba8_unorm/b8g8r8a8_srgb/rgb8_srgb/rg16_snorm/rg16_unorm/
 * rgba16_sfloat/rgb16_sfloat/r32g32b32_sfloat/rgba32_sfloat/r32_sfloat/rg32_sfloat/
 * r32_uint/r8_unorm）。
 * @param name 格式名（小写下划线）
 * @return true = 词表内（含 "inherit"）
 */
export bool isKnownRgFormat(const std::string& name);
/**
 * 执行器物化 vk::Format："inherit"→inheritFallback，具名→词表映射值（颜色词表
 * `rgFormatTable` 未命中再查深度词表 `kDepthRgFormats`，两表分立见其注释）。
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
 * 词表（实现侧 rgDepthFormatTable，与颜色词表同样住在 impl——`vk::Format::eXxx` 枚举常量
 * 在模块接口分区里**不可见**：rlvk 的 GMF 头是"可达但名字不可见"，写出来直接编译报错）：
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
 * 跨 pass 补丁（B2-5）：「改**已存在** pass 的某条 usage 的 storeOp」这件事的数据化。
 *
 * 为什么存在：highlight 装饰要在 depth 消费者之前插一个 load+store 的 pass，
 * 于是**前一个写 depth 的 pass** 的 storeOp 必须从 `dontCare` 改成 `store`——那是跨 pass
 * 的补丁，不是新 pass 自己的属性。B2-5 之前它只活在启动期装饰里（一次性、不可撤）；要能在
 * 安全点动态插拔 highlight，补丁就得是**可申报、可记录、可还原**的数据，于是抽出来。
 *
 * 🔴 `originalStoreOp` 是这条数据化的**承重字段**，不是备注：撤回要还原成「申报前它是什么」，
 * 而那个值只有在** pristine desc 上**才问得到（补丁一旦落下就再也问不到原值）。所以它由
 * `planHighlightDecoration` 在算计划时读出、随补丁一起携带，并由两处的试落盘**核对**：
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
 * 图外消费者的一条**读声明**（S2c / 债-213）：外部读者在挂点声明「读哪个附件、要什么布局」。
 *
 * 🔴 为什么它必须落到图上而不是靠某条图内 pass 的副作用：FSR 在 tonemap 之前读 depth/色，
 * 而图里最后一条 depth 写把布局留在 `DepthStencilAttachmentOptimal`；此前靠
 * `velocity_skinned` 顺手给 tonemap 加一条 depth sampleRead 把布局转回
 * `ShaderReadOnlyOptimal`——那是**依赖另一条 pass 的副作用**（关掉 object_motion 就复现）。
 * 声明挂在实现描述上（`aa.fsr`），由 `compileFeatures` 收集，`compileRenderGraph` 吞回不变量
 * 与转换：图代发这一条**图像**布局转换，buffer / AS 的 barrier 仍由模块发（plan-only 红线）。
 *
 * @note 第一版 `usage` 只接受 `sampleRead`；其余档编译期拒。
 */
export struct RgExternalRead {
	std::string attachment;              // 显式附件名；空 = 用锚点 pass 的首个 sampleRead 色输入
	RgUsage usage = RgUsage::sampleRead; // 第一版只允许 sampleRead（→ eShaderReadOnlyOptimal）
};

/**
 * 一个图外图像消费者在**图内挂点**的边界声明（S2c / 债-213）。
 *
 * 挂点 = `(anchorKind, anchorState)` 必须**恰好命中一个** pass；0 个或多个都是编译期错误，
 * 不静默挑一个（与 `OffGraphSchedule::build` 的锚点口径一致）。`reads` 与
 * `readAnchorColorInput` 至少给一项，否则消费者没有读需求，声明没有意义。
 *
 * @note 名字非空且全局唯一；`compileFeatures` 按 active 项收集时也会查重。
 */
export struct RgExternalConsumer {
	std::string name;                    // "fsr_upscale"
	RgPassKind anchorKind = RgPassKind::drawLight;
	std::string anchorState;             // kTonemapState
	std::vector<RgExternalRead> reads;
	bool readAnchorColorInput = false;   // 锚点 pass 的首个 sampleRead 色输入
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
 * deferred 光照"）。合并会把"查询面"与"改图前判据"搅在一起（同 `decorate_rtgi` 里那条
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
 * 缺了也不报错），不是「compile 会拒的形态」——两条不同类，论证全文见 `decorateSsrPass`
 * 那条段头注释。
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
// 两份（`render_graph:decorate_helpers` 返回整条 `RgPassAttachment` ／
// `render_graph_feature_compiler:helpers` 返回 `std::string`）、`isColorAttachment` /
// `sampledColorName` / `swapchainColorConsumerIndex` 各两份（`render_graph:decorate` 的匿名
// namespace ／ `:helpers` 的导出版）。四对谓词体逐字同义**而不同源** ⟹ 改一处漂一处；而锚点
// 判据漂了的形态不是文案错，是「插入点整条挪位 → 图形态错、compile 照样过、画面静默错」
// （`planHighlightDecoration` 的 forward/deferred 破口就是同一条判据的两次形状）。
// 消费方跨**两个模块**（`render_graph` 的装饰分区 + `render_graph_feature_compiler` 的 plan），
// 单源只能住在两者的公共依赖上 = 本模块主接口（先例 = 上面的 `rgDeferredLightIndex`，
// 它收口的正是同一个「装饰器与 plan 各有一份」形态）。
//
// ⚠ 这四条的名字**故意**不带 `graph` 前缀 ⟹ 不在 source_checks 的 `graph_fact_predicate_checks`
// 扫描面内（口径同上面两条 `rg*`：那条护栏判的是「编译图的查询面」，这里吃的是**装饰前**的
// `RgGraphDesc`）。其中 `swapchainColorConsumerIndex` 另有护栏 =
// `decoration_order_predicate_checks`，其锚点名 = 本函数名（改名要同步改
// `tools/checks/config.py` 的 `DECORATION_ORDER_ANCHOR`，与本仓对「扫描面随搬家同步」的口径一致）。

/**
 * **desc 侧**的 depth 写者反查：`insertIdx` 之前**最后一个**带 `depthWrite` 输出的 pass
 * （P1-d 单源；收口前两版同义并存，见本组段头）。
 *
 * 为什么从 `borrowDepthFromPriorWriter`（边查边改）拆成纯查询：B2-5 起「改前驱 storeOp」这件事
 * 要能被**记录 + 还原**（撤 pass 时必须还原成原值），于是补丁得先算成数据（`RgStoreOpPatch`）
 * 再由 apply 落盘 —— 边查边改的函数产不出「原值是什么」这条信息。带副作用那一半仍留在
 * `render_graph:decorate_helpers` 的 `borrowDepthFromPriorWriter`（它改的是 desc，不是判据）。
 *
 * 🔴 **返回整条 `RgPassAttachment` 而不是名字**（收口时以这一版为准）：`planHighlightDecoration`
 * 还要读 `storeOp`（只在真的需要改时才发补丁，且补丁的 `originalStoreOp` **只能在这里**读）；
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
 * 批 14.4 自 `decorateTaaPass` 抽出为**共享锚点判据**（taa 装饰器与 velocity 的 plan 认同一个
 * 消费者；各写一份必然漂移）。🔴 **两条条件必须一起用**：deferred 图里「首个 sampleRead 色
 * 附件的 pass」是 light，它采的是 G-buffer 不是成片 ⟹ 只写后半句就是 2026-10-18 修掉的那个
 * 高亮破口（见 `planHighlightDecoration`）。
 *
 * 刻意要求「写 swapchain」：自定义 blit 上屏图用 blit 上屏（transferRead 不是 sampleRead）
 * ⟹ 返回 nullopt，链上装饰器都自动不参与该图形态。
 *
 * 这条是本模块装饰纪律里**用得最多**的锚点：凡调用它的装饰器都必须同时问
 * `graphDecoratedTooLate`（护栏 = source_checks 的 `decoration_order_predicate_checks`）。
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
 * 交付场景（bistro 0 BLEND）完全看不出来 → `docs/透明混合管线_plan.md` §0。
 *
 * @param passes 编译图 pass 序列
 * @return true = 至少一个 pass 的 drawSource == "transparent"
 */
export bool graphDrawsTransparentSegment(std::span<const RgPassPlan> passes);

/**
 * FSR 色输入优先级链 `ao_applied > taa_out > ssr_applied > scene_hdr` 的**唯一来源**（L2）。
 *
 * 为什么这是「一个事实」而不是三枚布尔：AO 必须乘在时域滤波**之前**（批 13.6 实测：乘在之后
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
 *    ⚠ 补它当时的触发形态写的是「`ssr + aa=fsr + 图无 ao 附件`（= `decorateAoApplyPass` 跳过
 *    条件 2）」——**那条跳过条件已随债-129 S3-A 删除，这个形态今天到不了了**：同配置下 ao_apply
 *    会照插 ao 引用，缺附件直接被 `compileRenderGraph` 拒掉、进程起不来。论证与「为什么仍然
 *    保留这一档」逐条记在 `render_graph_facts.cppm` 的实现处，本处不重述。
 *    ⟹ 本档现在是**门控性质**造成的不可达，不是链本身错了：门控一变它就可能重新可达，而两条链
 *    的结构同序是硬要求（删档 = 重新打开上面那个洞）。
 * ⟹ 单测以「四枚附件在/不在的 **16 种组合**」钉住两链同解（期望值按装配层那条链的**顺序覆盖**
 * 写法独立算出，不抄本函数）。🔴 **加第五档时必须同步两处**：`assembleHdrAoChain` 要按档**条件
 * 领建 RT 堆槽**（门关 = 堆槽零变化，那是逐位性质），所以它吃不了本函数，16 组合表是当前形态下
 * 能做到的最强判据——把两处真正合一（链只问一次、槽按答案领）是 S1b 的候选收口对象。
 *
 * @param attachments 编译图附件表
 * @return 色输入；nullopt = 四档都不在图里（= FSR 没有色输入可接）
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
 * 校验 + 布局链推导 + barrier 计划生成（RgGraphDesc → CompiledRenderGraph）。
 * 失败返回带定位信息的 RenderGraphInvalid Error（名字引用、同 pass 读写冲突、
 * 读先于写、后续使用的写丢 store、swapchain 永不写等，见 impl）。
 *
 * `externalConsumers` = S2c 的**图外图像消费者声明**（第一版只有 `aa.fsr`）：编译器在每条
 * 声明的锚点 pass 之前补必要的 `sampleRead` 图像布局转换（缺声明 = 不补，缺锚点/缺附件 =
 * 编译期拒绝）。默认空 = 既有调用点行为逐位不变。
 * @param desc 渲染意图声明
 * @param externalConsumers 图外消费者边界声明（可空）
 * @return 编译产物；校验失败返回 Error
 */
export [[nodiscard]] std::expected<CompiledRenderGraph, Error> compileRenderGraph(
	const RgGraphDesc& desc, std::span<const RgExternalConsumer> externalConsumers = {});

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
 * picking pass 装饰（Phase 10 批 10.5，D3/D10）：给图追加 object-id offscreen 附件
 * （r32_uint，clear 0 = 未命中）+ 一个 picking drawMesh pass（state="picking"、
 * drawSource="opaque" —— 执行器以克隆管线条目重放 opaque 段，见 vkrenderer），插在
 * **首个带 depth 输出的 opaque drawMesh pass 之后**（scene depth 已写 = 点选做 depth
 * 测试得可见层；picking 管线侧 depthWrite=false，不污染后续 transparent 段）。
 * 调用点 = main 装配层且 `diagnostics.picking` 门控（默认关 = 不调用 = 图逐位同，D10）。
 * 🔴 债-129 S3-C：调用点拿到 false = **抛 std::runtime_error 拒启动**（旧行为是 warn 后继续跑 =
 * 点选静默不可用）。本装饰的返回契约不变（false = 「落没落」的单一来源，单测直接吃它）。
 * ⚠ 内建 deferred 图（offscreen 变体 2026-10-18 刀①已删、forward 图本体刀②.2 已删）
 * **有**这种 pass ⟹ 本装饰支持它。缺它的只有自定义 passes（无带 depth 输出的 opaque
 * drawMesh pass = 必无落点）。
 * @param desc 图声明（原地修改：追加 attachment + pass）
 * @return true = 已装饰；false = 图形态不支持（desc 未被修改）
 */
export bool decoratePickingPass(RgGraphDesc& desc);

/**
 * 高亮装饰（Phase 10 批 10.7）：往图里加一个 highlight drawMesh pass
 * （state="highlight"、drawSource="opaque" —— 执行器以克隆管线重放并**按 objectSlot 集合过滤**
 * opaque 段，只画选中实体及其子树的 draw，见 vkrenderer）。
 *
 * 与 picking pass 的三点关键差异：
 *  1. **不新增附件**——写既有场景色附件（loadOp=load 保留已渲画面）+ 既有 depth
 *     （loadOp=load，depthWrite=false 见 state_kit highlightState），高亮以 alpha
 *     混合叠加在成片上。故格式/尺寸天然与被高亮内容一致，无 RT 分配开销。
 *  2. **插在「首个采样场景色附件的 pass」之前**（内建 deferred 图 = tonemap 前，
 *     自定义 blit 上屏图 = composite blit 前），而非图末——图末会落在 tonemap 之后，此时色附件
 *     已无人采样，高亮画了也不可见。附件名由消费 pass 的 sampleRead 输入反查，不硬编码。
 *  3. 借 depth 前把上一个写 depth 的 pass 的 storeOp 从 dontCare 改成 store（自定义图可按
 *     「depth 后续无人用」声明 dontCare；内建 deferred 图本来就是 store，补丁幂等）——
 *     否则高亮读到未定义内容。
 *
 * 本函数算计划、`applyHighlightPlan` 落图（B2-5 拆两步；类型与"为什么拆 plan/apply"见
 * `RgHighlightPlan`）。消费方 = main_impl::compileGraphOrThrow（启动期装饰，且
 * `diagnostics.picking` 门控：默认关 = 不调用 = 图逐位同，维持 D10 的 BIT-IDENTICAL 基线）
 * + `DynamicRenderGraph::declarePass`（运行期插回）。两条路必须同源，否则 A→B→A 往返
 * 逐位相同的判据就成了自证。
 * 纯函数：不改 desc、不抛（不适用 ⇒ `applicable == false`）。
 */
export RgHighlightPlan planHighlightDecoration(const RgGraphDesc& desc);

/**
 * 把装饰计划落到 desc 上（B2-5；唯一写路径）。
 * @return true = 已落；false = 计划不适用，或插入点相对本 desc 已失效（desc 未被修改）
 */
export bool applyHighlightPlan(RgGraphDesc& desc, const RgHighlightPlan& plan);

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
/**
 * 阴影 pass 装饰（Phase 11 批 11.2 基建，2026-09-29）：追加 `shadow_map`
 * （kind=depthOffscreen，格式/尺寸 = kShadowMapFormat/kShadowMapSize）+ 一个 **depth-only**
 * drawMesh pass（state="shadow"、drawSource="shadow"），插在**图首**——阴影深度不依赖相机
 * 深度，放最前使 barrier 推导最短，且保证它先于任何读阴影图的 pass。
 *
 * 阴影段（`drawSource="shadow"`）现在真的有 draw：载体 = `FrameDrawList::shadowCalls`
 * （逐 cascade 分段，边界数组 `shadowBoundaries`、取段 `shadowSegment(c)`；源几何与主视野
 * 不同 ⟹ 独立向量不拼进 calls，见 frame_draw_list.cppm 该字段注释）。
 *
 * 调用点 = main_impl::compileGraphOrThrow，**无条件装饰**（不再由 diagnostics 门控：光照管线
 * 条目无条件把阴影图的描述槽烘进去，图里必须无条件有这张图与其布局链，否则开关时采样它报
 * VVL）。门控在**渲染侧** = `configs/shadow.lua` 的 `mode`（形态表 drawAtlas，唯一真相源见
 * docs/shadow_routes_plan.md）：`mode = "none"` 或无投影体 ⟹ 段内零 draw、只清深度（近乎免费）、
 * 图内全是 1.0 = 无遮挡 ⟹ 采样结果恒为全亮 ⟹ 成片逐位不变（D10 纪律换了落点，没换）。
 * @param desc 图声明（原地修改：追加 attachment + 图首插 pass）
 * @param mapSize 阴影图边长（调用方传入 scene_data::kShadowMapSize —— 图模块不认识
 *        scene data 契约，故不做隐式依赖；1 级 cascade = 整幅，将来 4 级走 2×2 tile
 *        时本值是图集整幅边长、每 tile = 本值/2）
 *        ⚠ 本函数**不校验它**：extent 用这个入参、分块尺寸却用常量 kShadowMapSize 推，
 *        两者只在 mapSize == kShadowMapSize 时自洽（判据 = tests 组 8 的隐式耦合用例）。
 */
export void decorateShadowPass(RgGraphDesc& desc, uint32_t mapSize);

/**
 * **装饰次序判据（债-129 S3）**：图里已有 `taa` 或 `ao_apply` pass ⟹ 现在装饰**太晚了**。
 *
 * 它是**旧轨链装饰器**那条落图次序不变量的结构性护栏。今天还剩的问者 = `decorateSsrPass`
 * （判据本体的出处）与 `planHighlightDecoration`。
 * ⚠ `velocity` / `velocity_skinned` 已不走这里（P2-a，2026-12-08 旧装饰器退场）：它们的次序由
 * 目录的 `after`/`before` + `checkAdoptionOrder` 裁决（拒绝码 `orderConflict`）。ssr / taa /
 * ao_apply 的旧轨判据要等 P2-c 才并进同一份目录次序，所以**两轨并存是当前实况**。
 *
 * 为什么次序会决定图形态：链上装饰器都锚同一个 `swapchainColorConsumerIndex`（= tonemap）
 * 并用 `desc.passes.insert(begin() + consumerIdx, …)` 插入 ⟹ **锚点是对"当前 desc"求值的**，
 * 先装饰的那个把 tonemap 顶后一格，后装饰的就落在更靠后的一格。把 ssr 挪到 taa 之后：taa 先
 * 插到 tonemap 前，ssr 再插到（已后移的）tonemap 前 ⟹ ssr 夹在 taa 与 tonemap 之间、**吃不到
 * 时域滤波**——而图 compile 照样过、无 hazard、无 warning、**画面静默错**（§项目哲学 4：这正是
 * "让错的东西编不过"要管的那一类）。
 *
 * 🔴 **只要链上每个成员在"那两个已在图里"时都拒绝，"taa / ao_apply 最后"就是涌现性质**——
 * 不需要给它们自己加判据（它们本来就该在最后，问它们"是不是太晚"没有意义）。
 *
 * 🔴 **不许复制判据**：两份同构循环 = 两个真相源，是本债反复登记的反模式。
 * 护栏 = source_checks 的 `decoration_order_predicate_checks`：凡定义体调用
 * `swapchainColorConsumerIndex` 的装饰器必须调用本判据，**豁免名单由本函数体里的
 * `kXxxPassName` 推出**（不在任何地方抄那份名单）。
 *
 * ⚠ 与 `decorateAoApplyPass` 的「taa 在图里就跳过」**语义不同**：那条是**互斥**（AO 施加点
 * 只能有一个），本判据是**时序**（SSR 与 TAA 串联而非互斥）。
 *
 * @param desc 图声明（**只读**；判据在装饰之前求值，吃的是 desc 而不是编译图——与上面
 *        「图事实查询面」那族吃 `RgCompiledAttachment` / `RgPassPlan` 的谓词不同轴）
 * @return true = 图里已有 `taa` / `ao_apply` pass = 装饰太晚，调用方不得插本 pass
 */
export bool graphDecoratedTooLate(const RgGraphDesc& desc);

/**
 * **TAA 图装饰（批 12.6）**：往图里插入时域历史链的三件套，返回 false = 图形态不支持。
 *
 * 产物形状（角色反查，内建 deferred 图与自定义图通用，纪律同本模块 picking / highlight）：
 *  ① 两个附件：`taa_out`（offscreen rgba16_sfloat，本帧 TAA 结果）+
 *     `taa_hist`（同上但 **history=true**，跨帧历史）；
 *  ② `taa` pass（kind=drawLight、state="taa"）插在**最终上屏消费者之前**——即"写 swapchain
 *     且 sampleRead 色附件"的那个 pass（两条路线都是 tonemap）。读 scene_hdr + depth +
 *     `taa_hist`，写 `taa_out`；
 *  ③ 把该消费者的色输入从 `scene_hdr` **改写为 `taa_out`**（tonemap 因此吃时域滤波结果）；
 *  ④ 帧末追加 `taa_commit`（kind=blit）：`taa_out` → `taa_hist` 整幅拷贝，
 *     使下一帧的 `taa_hist` = 本帧结果。
 *
 * 为何用"两图 + 帧末 copy"而不是单图原地：同 pass 读写同图 = feedback loop（编译期拒 +
 * Vulkan 非法）；静态图（启动期编译一次）也不能逐帧换附件角色。copy 代价 = 一次全屏
 * RGBA16F blit。双图奇偶交替可省掉它，但要执行器支持按帧跳 pass（侵入大）→ 记债
 * `git:docs/archive/taa_plan.md` §7 第 4 条。
 *
 * 与 picking / highlight 装饰的次序契约：本装饰**必须最后调**（在 highlight 之后），
 * 否则 highlight 插进 taa 与 tonemap 之间会让高亮吃不到时域滤波。
 * @param desc 图声明（原地修改）
 * @return true = 已装饰；false = 图里没有"写 swapchain 且采色"的 pass（自定义 blit 上屏图）
 */
export bool decorateTaaPass(RgGraphDesc& desc);

/**
 * 批 14.5 第三批：插「AO 施加」专用全屏 pass（附件契约见 `kAoAppliedName`）。
 *
 * 做的事 = 三件套的简化版：一个附件（`ao_applied`）+ 一个全屏 pass（state="ao_apply"，
 * 读成片与 ao 写 ao_applied）+ 把「写 swapchain 且采色」那个 pass（tonemap）的色输入
 * 换成 `ao_applied`。**没有**帧末 copy（不跨帧）。
 *
 * **跳过条件（一条，命中即不插、返回 false）**：
 *  1. 图里已有 `taa` pass —— AO 施加点就在它里面（批 13.6），再插本 pass = **双施**。
 *     Phase 13 已冻结，taa.frag 一字不动，所以解耦靠"谁在图里谁负责"而不是改 taa。
 * （另有一条与 taa / velocity / ssr **共用**的锚点判据：找不到「写 swapchain 且 sampleRead
 *  色附件」的 pass 也不插 —— 自定义 blit 上屏图 `transferRead ≠ sampleRead`。）
 *
 * 🔴 **债-129 S3-A 换契约**：原第 2 条「图里没有 `ao` 附件 ⟹ 没有可见度可乘 ⟹ 跳过」**已删**。
 *  缺输入附件**不再**返回 false（旧行为 = 包装层打一条 debug 然后降级继续跑 = AO 施加点静默
 *  退回 tonemap 内 = 能力静默不生效，正是本债的病），而是**照插**，判定交回
 *  `compileRenderGraph`，由它硬拒：名不在附件表 → `references unknown attachment 'ao'`；名在
 *  表里但插入点之前无人写过它 → `reads 'ao' before any write in the frame`。两种都是**正确的
 *  启动失败**（§项目哲学 4：让错的东西编不过 > 让错的东西被看见；旧 skip 自述的「怕装饰出引用
 *  不存在附件的 pass」恰恰是要的编译错误，不该成为不申报的理由）。
 * ⟹ 门关（TAA 关 + FSR 关）时本装饰**不插**，AO 仍由 tonemap 施加 = **图逐位不变**（红线）。
 *
 * **次序契约**：必须在 picking / highlight / taa 三个装饰**之后**调。本 pass 是真正的
 * 成片消费者（sampleRead 色附件），先插会让后续装饰的锚点搜索认错消费点（同 velocity
 * 那条纪律，只是 velocity 靠"不采色"天然免疫，本 pass 采色、免疫不了）。
 *
 * @param desc 图声明（原地修改）
 * @return true = 已装饰；false = 上面那条互斥命中，或找不到锚点（两种都不动图）。
 *         🔴 缺 `ao` 附件**不在**其列 —— 见上面的换契约说明，照插后由 compile 硬拒。
 */
export bool decorateAoApplyPass(RgGraphDesc& desc);

// 🔴 **P2-b（2026-12-08，长程计划 §7 T6）退场的三枚旧图装饰**：`applyRtaoChannel` /
// `decorateContactShadowPass` / `decoratePointShadowPass` 的声明与定义都已删除（`rgl/` 内早已
// 零生产调用者）。四枚效果现在只有一条来路 = feature plan + `applyFeaturePlan`，feature id 与
// 计划函数见 `render_graph_feature_compiler_plans.cppm::featurePlanFunction`：
//  `contact_shadow.ss`（读 depth）/ `contact_shadow.rt`（不读）/ `point_shadows.rt` / `ao.rtao`。
// 原先由 `return false` 表达的「图不支持」改成 `RgRefusal`（`missingAnchor` / `missingRole`）。
// 契约（形状、幂等、锚点按角色不按名字、色附件排 inputs 末尾）留在那些 plan 函数的注释里，
// 退场理由与共享原语的存活情况 → `render_graph_decorate.cppm` 的段尾说明。

/**
 * Phase 15 批 15.1 前半：插「SSR（屏幕空间反射）」专用全屏 pass。**批 15.3 子步 B 起 =
 * 双 pass**（附件契约见 `kSsrTraceName` / `kSsrAppliedName`，拆分论证 → ssr_trace.frag 文件头）。
 *
 * 做的事 = 两附件 + 两全屏 pass + 一次消费者改写：
 *  - `ssr_trace` pass（state="ssr_trace"，半分辨率 extentScale）：读 light 的成片与
 *    G-buffer/深度，march 后写 premultiplied 反射贡献；
 *  - `ssr` pass（apply，state="ssr" **沿用原名**——消费者链/日志/smoke 判据吃的名字零改动）：读
 *    scene_hdr + ssr_trace + gbuffer_metalrough，粗糙度感知模糊后加法写 ssr_applied；
 *  - 把「写 swapchain 且采色」那个 pass（tonemap）的色输入换成 `ssr_applied`。
 * 插入次序 = light → **trace → apply** → [taa | ao_applied] → tonemap（两 pass 一起插在
 * 消费者之前，trace 紧邻 apply 之前）。没有帧末 copy（不跨帧）。
 *
 * **跳过条件（三条，任一命中即不插、返回 false，图不变）**：
 *  1. 图里已有 `taa` 或 `ao_apply` pass —— **装饰太晚**（调用序不变量的结构性护栏：症状
 *     从不可观测的「SSR 建在时域滤波之后」变成可观测的「SSR 消失」）。与 ao_apply 的
 *     「taa 在图里就跳过」**语义不同**：那条是互斥（施加点唯一），本条是时序（串联）。
 *     🔴 判据本体自债-129 S3 起住在 `graphDecoratedTooLate`（导出谓词，与 highlight 配方共用
 *     这一份；velocity 的次序则由目录 after/before + `checkAdoptionOrder` 判）；本装饰原跳过
 *     条件 1 的那个循环就是它的出处，抽出去是纯抽取。
 *  2. 找不到「写 swapchain 且 sampleRead 色附件」的消费者（自定义 blit 上屏图用 blit
 *     上屏，transferRead ≠ sampleRead）——与 taa / velocity / ao_apply 同一锚点判据。
 *  3. 图里没有 **kGBufferAttachments 契约表的全部通道**（缺一即跳过）。**这就是 SSR 的
 *     deferred-only 边界**：当年 D1 对等豁免拍板 forward 不跟（`docs/phase15_plan.md` §0.1；
 *     forward 图已随刀②.2 删除，这条边界自此是唯一形态）。
 *     🔴 **查全表（含不被采样的 `emissive`）而不是只查 trace 真正引用的那四个**，理由是
 *     「契约表就是契约」：缺任何一通道 ⟹ 这张图**不是 `deferredRenderGraphDesc` 产出的那张**，
 *     本装饰就不该往上贴。注意它**不是**在防编译错误 —— `emissive` 不被任何 pass 引用，
 *     缺了它 `compileRenderGraph` 照样放行。
 *     ⚠ 本判据与债-129 S3-A 删掉的那四条 A 类 skip **不同类**：它拦的不是「compile 会拒的
 *     形态」，而是「compile 放过的不完整契约」。拿它当「A 类也该留」的依据是误读。
 *     （旧文案在此处写的理由是「半张契约表会装饰出引用不存在附件的 pass，跳过比装饰出悬空
 *     引用**保守**」——那条与 S3-A 的口径正好相反，已删；见 `decorateSsrPass` 实现段头。）
 *
 * 🔴 **债-129 S3-A 换契约**：原第 4 条「插入点之前没有可 store 的 depth 写者 ⟹ 跳过」**已删**。
 *  借不到 depth 时不再返回 false，而是引用规范名 `kDepthName` 照插，判定交回
 *  `compileRenderGraph`：图里没这张附件 → `references unknown attachment 'depth'`（报错落在
 *  `ssr_trace`，depth 只有 trace 读）；有附件但插入点之前没人写 → `reads 'depth' before any
 *  write in the frame`。旧行为是 warn + 本次运行无 SSR = 能力静默不生效。按 usage 反查到的
 *  名字仍然优先，所以内建 deferred 图**行为不变**（逐位实测五档全等）。
 * ⟹ 门关（`runtime.ssr.enabled = false`，默认）= 根本不调本函数 = 图里没有这两个 pass，
 *    **结构性**逐位不变（不是"有但旁路"——运行时分支挡不住 slang 的浮点重排，教训原文在
 *    `shaders/light.frag.slang` 的 IZB_CONSUME 注释）。
 *
 * **次序契约**：必须在 velocity / taa / ao_apply 三个装饰**之前**调（apply 读 light 的
 * 产物 scene_hdr，且这三个装饰器都动态读「消费者当前的色附件」⟹ SSR 先插它们自动读到
 * ssr_applied，链自己接成 scene_hdr → ssr_applied → [taa_out | ao_applied] → tonemap）。
 * 与 ao_apply 的关键差别：ao_apply 的「taa 在图里就跳过」是**互斥**（AO 施加点只能有一个），
 * 本装饰的跳过条件 1 是**时序**——SSR 与 TAA 是串联（TAA 读到含 SSR 的成片 = 正确，时域
 * 滤波该滤最终画面），那条只是把"调用序挪错"变成可观测失败，不改变正确顺序下的行为。
 *
 * @param desc 图声明（原地修改）
 * @return true = 已装饰；false = 按上面三条跳过（图不变）。🔴 缺 depth 附件**不在**其列 ——
 *         见上面的换契约说明，照插后由 compile 硬拒。
 */
export bool decorateSsrPass(RgGraphDesc& desc);

/**
 * 实时 RTGI 链第一刀（吞吐 spike）：插「`rtgi_trace` 计算 pass + `rtgi_signal` 半分辨率
 * storage-image 输出」，锚点 = 图里的 **deferred 光照 pass**，插在它**之前**。
 * 设计出处 = `docs/rtgi_realtime_plan.md` §3.1（插在哪）+ §6 刀 2（本刀只测毫秒数）。
 *
 * ## 为什么锚 light 而不是链上那个共享锚点
 *
 * `decorateSsrPass` / `decorateTaaPass` / velocity plan / `decorateAoApplyPass` 四处编辑锚的是
 * 「写 swapchain 且 sampleRead 色附件」的 pass（= tonemap），因为它们要接进**成片消费者链**。本 pass 不在那条链上：
 * 它的消费者是 **light**（light 要采 GI 的那张图），而它读的 depth /
 * gbuffer_normal 由 **geometry** 写。所以锚点 = `kind == drawLight && state == kDeferredLightState`
 * 的那条 pass，插在它之前 = 天然满足「geometry 之后（有 G-buffer 可读）、light 之前（light 才用得上）」。
 * 复用 `swapchainColorConsumerIndex` 会**错**：那个判据找的是 tonemap，插在那里本 pass 就读不到
 * 本帧 G-buffer 了（G-buffer 在 light 之后已被 transparent 段之后复用/覆盖）。
 *
 * ## 图里现在有四条 pass（时域这一刀起）
 *
 * `rtgi_trace`（写 `rtgi_signal`）→ `rtgi_temporal`（读 signal + hist，写 `rtgi_accum`）→
 * …既有 pass… → 帧末 `rtgi_commit`（blit：accum → hist）。前两条插在 light **之前**且相邻
 * （temporal 读 trace 本帧刚写的 signal，插反了就是「读前置」的编译期拒），第三条 append 在
 * 图末（present 之前）。历史提交用 blit 而**不是**乒乓两张 accum 的原因 →
 * `kRtgiAccumName` 那族常量的声明处。
 *
 * ## 消费者 = light 与 transparent，读的是 `rtgi_accum`（不是 signal）
 *
 * 本装饰除了插上面那三条 pass，还给 `state ∈ {light, transparent}` 的 pass **追加**一条
 * `rtgi_accum` 的 sampleRead 输入（追加在末尾，🔴 不插首位——`sampledColorName` 取的是首个
 * sampleRead 色附件，虽然它查的是 tonemap，保持纪律比"今天恰好查不到"便宜）。两条理由：
 *  ① `rtgi.slang` 的实时分支真的在采它（门 = scene data `aoParams.z`），不声明这条边 = 采样时
 *     布局未转换的 VVL 错误（与 decorateShadowPass 那条「不接编译器就不会为它生成布局转换」同理）；
 *  ② 布局链由这条声明生成：temporal 写 accum（eGeneral）→ light 读 accum（ShaderReadOnly）→
 *     commit blit 读 accum（TransferSrcOptimal）。`rtgi_signal` 从此**只被 temporal 读**，
 *     不再出现在任何消费者身上（上一刀的那条边在本刀被换掉，不是新增一条）。
 *
 * 图编译器的「附件从未被读」warning 现在**真的**有了消费者，不需要为它加任何东西。
 * ⚠ 画质层面：本刀之后交付图吃的是**时域累积**的 L，不再是裸 1 spp。判据 = 与 GT 的均值/RMS
 *   LSB 改善 + 相邻帧残差下降（`docs/rtgi_realtime_plan.md` §6 刀 4 的原始判据；history-fix
 *   与 variance 仍未做，拖影与远景鬼影是已知残余）。
 *
 * ## 跳过条件（两条，任一命中即不插、返回 false，图不变）
 *  1. 图里没有 deferred 光照 pass（锚点未命中）——自定义图没写 `state="light"` 的 drawLight。
 *  2. 图里**不**逐一有 `kGBufferAttachments` 契约表的全部通道 —— 与 `decorateSsrPass` 跳过条件 3
 *     **同一条边界**（实时 GI 是 deferred-only）与**同一条理由**：查全表（含本 pass 不读的
 *     albedo/position/emissive）判的是「这张图是不是 `deferredRenderGraphDesc` 产出的那张」，
 *     而 `emissive` 那种不被引用的通道缺了 `compileRenderGraph` **照样放行**，所以这条不是
 *     在防编译错误。判据本体与 ssr 逐字同（一份 `all_of` + 一份 `any_of`）。
 *
 * 🔴 与 ssr 那条的**不同**：本装饰**不**调 `graphDecoratedTooLate`。那条判据管的是「插在
 * taa / ao_apply 之后会吃不到时域滤波」，而本 pass 的输出不进成片链（刀 3 接消费者时接的是
 * light / transparent，仍在 tonemap 之前）⟹ 与 taa / ao_apply 无先后关系。source_checks 的
 * `decoration_order_predicate_checks` 只约束**调用了共享锚点判据**的装饰器，本装饰不调它，
 * 因此不在该规则的受约束面内（不是漏网：那条规则的盲区清单里写的正是"新装饰器若自己手写一份
 * 找消费者的逻辑就扫不到"，而本装饰找的是**另一个**消费者，不是手写了一份找 tonemap 的逻辑）。
 *
 * @param desc   图声明（原地修改）
 * @param skyNee 门 `rtgi.sky_nee`（对照臂内部的分支：生产段多一条 `rtgi_skynee`）。
 *               🔴 `restir = true` 时本参数**被忽略**（实验臂不读它）——两门同时开的互斥判点在
 *               `computeFeatureActivation`，本函数不重复判，但结构上也不依赖它没漏判。
 * @param restir 门 `rtgi.restir`（ReSTIR GI 第 1 段）。true = 生产段换成
 *               `restir_init → restir_resolve` 两条 + 三张 reservoir 附件，**不**申报
 *               signal/accum/accum2/hist/hist2、**不**发帧末两条 `rtgi_commit*`；
 *               去噪尾（à-trous ×3 + upsample）与消费者边一字不改。
 *               false = 逐字原行为（出厂默认，四枚锚的前提）。
 * @return true = 已装饰；false = 上面两条之一未过（图不变）。🔴 两条都是「这张图不是我们要贴的
 *         那张」，不是「资源不够」——缺 depth 附件那种形态由 `compileRenderGraph` 硬拒（同
 *         `decorateSsrPass` 的债-129 S3-A 换契约，不重述）。
 */
/**
 * 实时链（两条臂）的图装饰：附件申报 + pass 插入 + 消费者输入边。
 * @param skyNee  门 `rtgi.sky_nee`（对照臂内的天空亮格显式采样那条 pass）。
 * @param restir  门 `rtgi.restir`（实验臂：替换整条生产段）。
 * @param spatial 门 `rtgi.restir_spatial`（实验臂**第 3 段**：同帧空间重采样）。
 *        🔴 只在 `restir` 为真时被读；它决定三件事，而三件必须同进同退：
 *        ① spatial 的四张附件**申报与否**（申报了不插 = 四张白分配的半分辨率 RGBA32F
 *           + 每帧一条"never used by any pass"警告，实测出现过）；
 *        ② `restir_spatial` 那条 pass 插不插；
 *        ③ `restir_resolve` 的四张输入名（走 `restirResolveImageNames`，节点体同源）。
 *        蕴含判据（`restir_spatial` 而 `restir` 关 = 拒启动）在 `computeFeatureActivation`。
 * @param nrdShape 门 `rtgi.nrd_shape`（**NRD 形状去噪尾**：两条恒等 pass 夹住 à-trous 三轮）。
 *        🔴 同样只在 `restir` 为真时被读（本门蕴含 `restir`，判点在 `computeFeatureActivation`；
 *        对照臂那条调用传的是 `false`，与 `spatial` 同形）。它为真时决定三件事，三件同进同退：
 *        ① `rtgi_nrd_radiance` / `rtgi_nrd_diffuse` 两张附件申报与否；
 *        ② `rtgi_nrd_pack`（à-trous 之前）与 `rtgi_nrd_unpack`（à-trous 之后、upsample 之前）
 *           两条 pass 插不插；
 *        ③ à-trous 三轮的 `g_m1` 输入名（`rtgi_nrd_radiance` ↔ `rtgi_fixed`）与 upsample 的
 *           `g_diffuse` 输入名（`rtgi_nrd_diffuse` ↔ `rtgi_diffuse`）。
 *        节点体吃**同一个 bool** 选同一枚堆槽（`RtgiAtrous` / `RtgiUpsample` 的构造参数）。
 * @param nrdSplitTail 门 `rtgi.nrd_split_tail`（**P2a：自研尾的分通道档**，2026-11-18）。
 *        只在 `restir && nrdShape` 时被读。它为真时决定两件事，两件同进同退：
 *        ① 附件 `rtgi_fixed_variance` 申报与否（判点 = `rtgiFixedVarianceName`，唯一实现点）；
 *        ② `restir_resolve` 的**第三条**输出边（同一次 dispatch 写，不另开 pass）。
 *        ⚠ 本刀（P2a 第 1 步）**没有任何 pass 读它**：`g_out`/`g_out2` 的通道语义仍是旧的，
 *        门开档画面与门关逐位相同（这条是第 1 步的验收，不是遗漏）。
 *        节点体侧的同一个合取在 `main_gi.cppm` 折（两边各折一次 = 与 `nrdTail` 同形），
 *        反向锚点 = `tests/test_restir_gi.cppm` 的源树用例。
 * 债-204：原 `wetSpecFilter` 配置位随 spec 链一并删除（能力组那条 pass 不在图里）。
 */
export bool decorateRtgiTracePass(RgGraphDesc& desc, bool skyNee, bool restir, bool spatial,
	bool nrdShape, bool nrdSplitTail = false);

/**
 * ReSTIR DI Stage 4c-2 的图装饰：在 deferred `light` pass **之前**插四条 full-res compute pass
 * （`rtgi_di_initial` → `rtgi_di_temporal` → `rtgi_di_spatial` → `rtgi_di_final`），申报 15 张
 * 附件（含 final 写回的 shade 两张），并在图末追加四条历史提交 blit（reservoir 源 = shade）。
 *
 * 与 `decorateRtgiTracePass` 同一条锚点/跳过纪律：
 *  ① 图里没有 `kind=drawLight` 且 `state=light` 的 pass → 返回 false（不改图）；
 *  ② `kGBufferAttachments` 契约表不齐 → 返回 false；
 *  ③ depth 按角色反查（`borrowDepthFromPriorWriter`），借用不到时用规范名。
 * TLAS / DI 灯 buffer 不进图边（节点体按堆槽绑定），所以本函数不要求它们当附件。
 *
 * 门关（`rtgi.di=false`）时**调用方不调本函数** ⟹ 附件 / 三条 pass / 四条 commit 都不落图
 * （结构性逐位不变）。
 * @return true = 已插 pass + 附件 + commit；false = 上面任一条跳过条件命中。
 */
export bool decorateRtgiDiPass(RgGraphDesc& desc);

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
 * 前向点光硬阴影：确保 `point_shadow` 可见度 RT（名字/格式 = `kPointShadowName` /
 * `kPointShadowFormat` 单一真相源，rgba8_unorm offscreen，**渲染分辨率**）并返回其
 * SAMPLED_IMAGE 堆槽（`addLightEntry` 烘 binding 19；`addPointShadowEntry` 写的那张图）。
 * 调用时序同 `ensureContactShadowSlot`，且**必须早于** `addLightEntry`（槽号一经烘进 binding
 * 即终身有效，resize 换图只重写描述符内容）。门关不调用（门关 = 不建附件/槽、binding 19 指
 * 1×1 白纹理 = 逐位旁路）。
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
 * 实时 RTGI：取 `rtgi_signal` 的 **SAMPLED_IMAGE** 堆槽（trace 节点体与 temporal 节点体共用）。
 *
 * ## 为什么这是一条共享函数（而不是 trace 模块自己 ensure、装配层再写一份规格）
 *
 * 同一张 `rtgi_signal` 有两个 ensure 方：启动期的 trace 节点体（要 storage 槽烘 shader object）与
 * temporal 节点体（要**采样**槽读它），而 `RenderTargetCache::checkSpec` 对「同名不同规格」是
 * **项数对账当场报错**（首建 2 项、后续 1 项 = 响亮失败）。两份规格 = 一定漂，所以规格只写
 * 一次在本函数里，两侧都调它（先例 = `ensureSsrTraceSlot` 与执行器共用 `scaleRtExtent` 那条
 * 「两处各写一份 floor = 每帧重建」的教训）。
 *
 * 规格 = 按 `kRtgiSignalName` / `kRtgiSignalFormat` / `kRtgiSignalScale` ensure 半分辨率 RT，
 * `storageImage = true` + 一个全图 SAMPLED_IMAGE 项（与执行器 `ensureOffscreenAttachments` 给
 * storageImage 附件装配的那份**逐项一致**），返回**采样**槽（不是 storage 槽——trace 的
 * `g_out` 要的是 `storageSlot()`，由调用方自己再取一次）。
 *
 * 🔴 **只有门开路径**（2026-11-05 收账）：原「`enabled = false` 退 1×1 `rtgi_signal_fallback`」
 *    的关档分支与那个占位名常量**已删**。它的存在理由（binding 52 恒声明要一枚合法描述符）在
 *    时域那一刀 binding 52 改指 `rtgi_accum` 后就没了调用方，而两个节点体都在门关时首行早退
 *    （传进来的 enabled 恒 true）——躺在公开面上的死分支与"必须同步"的注释是同一类东西
 *    （AGENTS 项目哲学）。binding 52 的门关占位现在由 `ensureRtgiDiffuseFullSlot` 的关档分支交付。
 *
 * 🔴 **调用时序 = `bakePipelineEntries` 之前**（transparent 模型条目要烘 binding 52，mapping
 * 烘后不能换槽），且**必须早于** `addLightEntry`。resize 不换槽（缓存跨重建复用槽号），故启动期
 * 取一次终身有效。
 * @param rtCache     RT 缓存（ensure / heapSlot）
 * @param renderExtent 当前**渲染**网格（半分辨率由 `resolvedRtExtent` 现算，不传半尺寸——
 *                    传两个尺寸 = 两个真相源，缩放公式就有两份）
 * @return signal 的 SAMPLED_IMAGE 堆槽；Error = RT 创建 / 无采样描述符
 */
export std::expected<RtgiStorageTarget, Error> ensureRtgiSignalSlot(
	RenderTargetCache& rtCache, vk::Extent2D renderExtent);

/**
 * 天空亮格显式采样（门 `rtgi.sky_nee`）：取 `rtgi_signal_nee` 的采样 + storage 槽。
 *
 * 与 `ensureRtgiSignalSlot` **同规格同缩放**（共用 `rtgiStorageSpec` 与 `resolvedRtExtent` 口径），
 * 只有名字进来——它就是「trace 的本帧 L 加上 A 格那一项」的落点，数据产品同轴。
 * 🔴 **只有门开路径**：门关时这条 pass 与这张附件都不在图里（装饰器不落它），两个调用方
 * （`RtgiSkyNee` 取 storage 槽、`RtgiTemporal` 取采样槽）也都在门开分支上 ⟹ 没有关档占位需求
 * （逐字同 `ensureRtgiSignalSlot` 那条 2026-11-05 收账的理由）。
 * 规格唯一落点与 `checkSpec` 项数对账纪律逐字同那边：两份规格只要项数不同就当场报漂移，
 * 那是**要的**响亮失败。
 * @param rtCache RT 缓存
 * @param renderExtent 当前**渲染**网格（半分辨率由 `resolvedRtExtent` 现算）
 * @return 采样槽 + storage 槽 + generation；Error = RT 创建 / 描述符缺失
 */
export std::expected<RtgiStorageTarget, Error> ensureRtgiSignalNeeSlot(
	RenderTargetCache& rtCache, vk::Extent2D renderExtent);

/**
 * ReSTIR DI 的直出图 `rtgi_di_out`（full-res RGBA16F，compute 写）。
 * 与 `ensureRtgiSignalNeeSlot` 同规格，只是 extent **不 scale**（全分辨率）且无门关占位：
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
 * 实时 RTGI 时域累积：取 `rtgi_accum`（一阶矩）的 **SAMPLED_IMAGE** 堆槽（à-trous 三 pass 的
 * `g_m1`；binding 52 全分辨率上采样那一刀起改指 `rtgi_diffuse_full`，见
 * `ensureRtgiDiffuseFullSlot`）。
 *
 * ## 为什么与 `ensureRtgiSignalSlot` 同型（而不是复用它）
 *
 * 两档的**形状**相同（半分辨率、`storageImage=true` + 一个全图 sampled 项），但它们是**两张
 * 不同的图**：`rtgi_signal` 是 trace 的本帧内部信号（只有 temporal 读），`rtgi_accum` 是时域
 * 后、空间滤波前的矩（temporal 写、à-trous 读 + commit blit 读）。复用一个函数就得给它加一个
 * "哪张图"的参数，而那个参数的两个取值各自还要一份名字/格式常量 —— 收成两个函数、共用同一段
 * 规格构造（`rtgiStorageSpec`），比参数化更便宜（判据同 `kRtgiSignalScale` 与 `kSsrTraceScale`
 * 刻意不合并那条：同值的两条契约不是同一条契约）。
 *
 * 🔴 **只有门开路径**（2026-11-05 去噪刀收账）：原 `enabled=false` 的 1×1 fallback 分支与
 *    `kRtgiAccumFallbackName` 已删——binding 52 换指 `rtgi_diffuse` 后该分支没了调用方
 *    （两个节点体门关时首行早退），门关占位改由后续的 `ensureRtgiDiffuseFullSlot` 关档分支交付。
 *
 * 规格漂移的防线与另一条完全相同：本函数是 `rtgi_accum` 规格的**唯一落点**，启动期节点体
 * 烘 shader object 与执行器逐帧 `ensureOffscreenAttachments` 都吃它，两份规格只要项数不同，
 * `RenderTargetCache::checkSpec` 的项数对账就当场报漂移（那是**要的**响亮失败）。
 * @param rtCache     RT 缓存（ensure / heapSlot）
 * @param renderExtent 当前**渲染**网格（半分辨率由 `resolvedRtExtent` 现算）
 * @return accum 的 SAMPLED_IMAGE 堆槽；Error = RT 创建 / 无采样描述符
 */
export std::expected<RtgiStorageTarget, Error> ensureRtgiAccumSlot(
	RenderTargetCache& rtCache, vk::Extent2D renderExtent);

/**
 * 实时 RTGI 去噪第一刀：取 à-trous **中间图**（`rtgi_atrous_a` / `rtgi_atrous_b`）的
 * **SAMPLED_IMAGE** 堆槽（下一轮的 `g_prev` 与上一轮的输出写槽）。
 *
 * 与 `ensureRtgiAccumSlot` 同规格（共用 `rtgiStorageSpec`），**按名参数化**：A/B 是**同一条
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
 * 实时 RTGI 去噪第一刀：取 `rtgi_accum2`（二阶矩，**rgba32_sfloat**）的 **SAMPLED_IMAGE** 堆槽
 * （à-trous 三 pass 的 `g_m2`）。
 *
 * 与 `ensureRtgiAccumSlot` 同型（同半分辨率、同 `storageImage=true` + 一个全图 sampled 项），
 * 差别只有名字与格式常量（`kRtgiMomentFormat`）；**没有 enabled 形参**——binding 52 不指它，
 * 门关时无人需要占位描述符，两个调用方（temporal 节点体取 storage 槽、à-trous 节点体取采样槽）
 * 都在门开路径上（门关 = 构造首行早退）。规格唯一落点与 `checkSpec` 对账纪律逐字同那边。
 * @param rtCache     RT 缓存（ensure / heapSlot / storageSlot）
 * @param renderExtent 当前**渲染**网格（半分辨率由 `resolvedRtExtent` 现算）
 * @return accum2 的 SAMPLED_IMAGE 堆槽；Error = RT 创建 / 无采样描述符
 */
export std::expected<RtgiStorageTarget, Error> ensureRtgiAccum2Slot(
	RenderTargetCache& rtCache, vk::Extent2D renderExtent);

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
 * 与 `ensureRtgiAccum2Slot` 同规格（同 `kRtgiMomentFormat`、同半分辨率），只有名字不同。
 * @param rtCache RT 缓存
 * @param renderExtent 当前**渲染**网格
 * @return 采样槽 + storage 槽 + generation；Error = RT 创建 / 描述符缺失
 */
export std::expected<RtgiStorageTarget, Error> ensureRtgiFixed2Slot(
	RenderTargetCache& rtCache, vk::Extent2D renderExtent);

/**
 * 实时 RTGI 的**跨帧历史**附件（`rtgi_hist` / `rtgi_hist2`）：取采样槽 + 当前 generation。
 * 规格 = 默认 sampled 档（aspect eColor + 一个全图 SAMPLED_IMAGE 项，**无 storage**）——
 * 写者是帧末 commit/commit2 blit，不是 compute。调用方按名传 `kRtgiHistName` /
 * `kRtgiHist2Name`（两张图的规格只差名字与格式，格式由调用方给）。
 * @param rtCache RT 缓存
 * @param name    附件名（`kRtgiHistName` / `kRtgiHist2Name`）
 * @param extent  该附件 extent（半分辨率，由 `resolvedRtExtent` 算）
 * @param format  该附件格式（hist = `kRtgiSignalFormat`；hist2 = `kRtgiMomentFormat`）
 * @return 采样槽 + generation；Error = RT 创建 / 无采样描述符
 */
export std::expected<RtgiHistoryTarget, Error> ensureRtgiHistoryTarget(
	RenderTargetCache& rtCache, std::string_view name, vk::Extent2D extent,
	vk::Format format);

/**
 * ReSTIR GI 第 1 段（门 `rtgi.restir`）的三张 reservoir 图：采样 + storage 槽 + generation。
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
 * NRD 形状去噪尾（门 `rtgi.nrd_shape`）的**二阶矩档**附件：采样 + storage 槽 + generation。
 *
 * 与 `ensureRestirStorageSlot` 逐字同型——也是 `ensureRtgiMomentSlot` 的按名参数化薄壳
 * （同 `kRtgiMomentFormat`、同半分辨率、同 `rtgiStorageSpec`），**没有新规格**。
 *
 * 为什么不直接复用那个名字更长的（它功能完全相同）：那条链的接口注释钉的是
 * `kRestirScale == kRtgiSignalScale` 这条**它自己的**同值不变式，而本尾的缩放常量本来就是
 * `kRtgiSignalScale` 本体、不需要那条对账；更要紧的是**归属**——从 NRD 节点体里调一个叫
 * `ensureRestir*` 的函数，会让"这张 RT 属于哪条链"在代码里说不清，而排查 RT 漂移时那正是
 * 第一个要问的问题。多一个三行薄壳换一条清楚的归属，比省三行值。
 *
 * 🔴 用途只有三处，且都必须与图声明**同格式**（执行器 `ensureOffscreenAttachments` 的规格
 * 是从图上的 `att.format` 派生的，两侧不一致 `checkSpec` 的项数/规格对账当场报漂移）：
 *  ① `rtgi_nrd_accum2`（temporal 的第二条输出，storageImage=true）；
 *  ② à-trous 的 `g_m2` 两档（门关 `rtgi_fixed2` / 门开 `rtgi_nrd_accum2`）——两档同格式
 *    正是本刀把 accum2 从 rgba16f 改回 rgba32f 的**推论**，节点体因此只需按名领一次槽。
 *  ③ `rtgi_fixed_variance`（P2a 分通道档里 resolve 的第四条输出，同格式同缩放）——它顶掉的
 *    正是 ② 门关档那张 `rtgi_fixed2`，所以复用同一个规格是**构造性**的而不是顺手。
 * @param rtCache      RT 缓存（ensure / heapSlot / storageSlot）
 * @param renderExtent 当前**渲染**网格（半分辨率由 `resolvedRtExtent` 现算，不传半尺寸）
 * @param attName      附件名（吃 `kRtgiNrdAccum2Name` / `kRtgiFixed2Name`，不写字面量）
 * @return 采样槽 + storage 槽 + generation；Error = RT 创建 / 描述符缺失
 */
export std::expected<RtgiStorageTarget, Error> ensureRtgiNrdMomentSlot(
	RenderTargetCache& rtCache, vk::Extent2D renderExtent, std::string_view attName);

/**
 * 真 NRD 尾的**半分辨率 aux 图**（viewZ / normal+roughness / YCoCg / NRD 输出）的采样 + storage
 * 槽 + generation。与 `ensureRtgiNrdMomentSlot` 同型，只是格式名由调用方给（`kRtgiNrd*Format`）。
 *
 * 🔴 格式名必须与图侧附件表的行同值：执行器逐帧装配吃 `att.format`，本函数吃调用方传的
 * `formatName`；两侧漂了 = 启动期按 A 建、逐帧按 B 重建 ⟹ generation 每帧变 ⟹ 历史/AI 判据
 * 恒失效。调用点因此**只准**传 contracts 里的 `kRtgiNrd*Format`，不写字面量。
 * @param rtCache      RT 缓存
 * @param renderExtent 当前渲染网格（半分辨率由 `resolvedRtExtent` 现算）
 * @param attName      附件名（吃 contracts 里的 `kRtgiNrd*Name`）
 * @param formatName   格式名（吃 contracts 里的 `kRtgiNrd*Format`）
 * @return 采样槽 + storage 槽 + generation；Error = RT 创建 / 描述符缺失
 */
export std::expected<RtgiStorageTarget, Error> ensureRtgiNrdAuxSlot(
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

}  // namespace RGL
