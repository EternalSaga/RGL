export module render_graph;

import rlstd;
import rlvk;
import pass_vocabulary;  // 下面 à-trous 接线表的 static_assert（state 名必须已登记）
import vkerror;
import vk_swapchain;  // Swapchain&（rtslot 装配分区取 extent，架构债务续账步骤 2）
import render_target_cache;  // RenderTargetCache&（G-buffer/scene_hdr 装配，架构债务续账步骤 2）
import ddgi_volume;  // DdgiVolumeDesc（decorateDdgiPasses 的 extent 来源——rlbase 的纯值类型，
                     // 依赖只向下；装饰器**不自己算第二份图集尺寸**，见那个函数的参数注释）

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

// Phase 6：渲染意图图（声明 → 编译 → 执行三层中的"编译"层）。
//
// 定位：纯 C++ 数据结构 + GraphCompiler，零 Lua、零 entt、零 Vulkan 句柄——
// 输入 RgGraphDesc（attachment/pass 拓扑，可由 Lua/硬编码/测试构造），输出
// CompiledRenderGraph（逐 pass 的渲染附件描述 + barrier 计划），由 Renderer
// （执行层）在录制期消费。barrier 自动推导 = 本模块核心：attachment 的布局链
// 从 pass 声明的读写 usage 推导，执行器不再手写布局转换（Frostbite 第一代
// 全自动图的唯一保留核心；aliasing/pass fusion/多线程录制明确不做，见
// docs/archive/next_roadmap.md Phase 6）。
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
// 帧首规则（与既有实践逐位对齐，见 docs/技术概念.md "colorToDrawBarrier 的
// oldLayout"）：swapchain/depth 类 attachment 每帧首写 = oldLayout eUndefined +
// src TopOfPipe/eNone（内容按 loadOp 重建，旧布局不关心）；offscreen（持久图）
// 帧首 oldLayout = 上帧末真实布局（执行器跨帧追踪），src 仍 TopOfPipe/eNone
// （帧间已由 fence 同步）。帧内跨 pass 转换 src = 上次 usage 的 stage/access。
//
// blit pass（kind=blit）：无绘制，inputs[0](transferRead) → outputs[0]
// (transferWrite) 整幅拷贝（RGL_OFFSCREEN DIAG 转正的通路）。

namespace RGL {

/**
 * 附件种类：
 * - swapchain：后缓冲（image/view 由执行器录制期按 imageIndex 解析）；
 * - depth：深度图（Resources 持有）；
 * - offscreen：图属 transient RT（执行器按名确保分配；帧末布局跨帧追踪）；
 * - depthOffscreen：图属**深度** RT（阴影图类，批 11.2 基建）。与 offscreen 同为"执行器
 *   按名 ensure"，但三点不同，故不复用同一 kind：① 格式只收深度格式词表
 *   （offscreen 只收颜色词表——两侧各锁一侧，把"颜色 view 指向深度图"这类 invalid usage
 *   挡在编译期）；② aspect = eDepth（屏障 / view / 描述符全链走深度面）；③ 可带独立
 *   extent（见 `RgAttachmentDesc::extent`），阴影图分辨率与窗口解耦。
 */
export enum class RgAttachmentKind : uint8_t {
	swapchain,  // 后缓冲（image/view 由执行器录制期按 imageIndex 解析）
	depth,      // 深度图（Resources 持有）
	offscreen,  // 图属 transient RT（执行器按名确保分配；帧末布局跨帧追踪）
	depthOffscreen,  // 图属深度 RT（阴影图类；深度词表 + eDepth aspect + 可独立 extent）
	// 图属 **buffer**（批次 B2-3 本体；首发客户 = `MeshletCullService` 的两张表）。它与上面
	// 四档走**完全不同**的一条路，三条差别都是机制而非细节：
	//   ① **不进布局链**：buffer 没有 `VkImageLayout` ⟹ 编译产物里它**不产生任何
	//      `RgBarrierPlan`、也不进 beginRendering 条目**（结构性 plan-only 护栏，判据 =
	//      `tests/test_attachment_buffer.cppm`）。图对它的唯一产物是**校验**：谁产谁消、
	//      读前置、写上界对账。
	//   ② **资源不由图申请**：字节数与句柄都在归属模块手里，图只按名向 C++ 注册表要
	//      "有多少字节"（`registerBufferAttachment`）。名字**未注册即拒**，落点 =
	//      `render_graph_impl.cppm` 的 `registerAttachment`。这条双向规则同时杀掉那五类诱惑
	//      （scene data staging / heap host-write / pushData / 信号量 / fence 都不在表里），
	//      而不是靠列黑名单（`docs/compute_调研.md` §6 D1 第 4 条）。
	//   ③ **barrier 发射权仍在模块**（plan-only 红线，同文 §5.2）：模块走 `offgraph_sync`
	//      的边名发 barrier，图**一行命令都不代发**。
	// 🔴 批次 B2-4③′（D5 动态图第一刀）起图是**脏驱动派生件**，本档随两条新契约走：
	//   ④ 注册表**同名替换 = 尺寸漂移的正常路径**（不是冲突）：资源模块在 extent 漂移处
	//      重注册新字节，图在下个安全点重编译吃到它；注册字节必须 **>0**（拒绝面，
	//      `render_graph_impl.cppm`），0 字节 = 资源还没建就来声明附件，编译期即拒。
	//   ⑤ 附件**只准追加在 `RgGraphDesc::attachments` 末尾**（执行器侧 FrameCapturer /
	//      PickingService 构造期缓存既有 slot）；重编译后旧名 slot 不变由
	//      `Renderer::recompileGraphIfNeeded` 机器核对。
	buffer,
};

/**
 * 附件 kind 的可读名（**只服务报错归因**）。
 *
 * 为什么住在接口而不是 impl 分区：kind 是导出类型，「它叫什么」是它自己的属性；住在
 * 接口才能让任何按 kind 报错的位置共用同一份拼写。此前四个 `validateAttachment*` 各写
 * 一条三元式兜底（`kind == swapchain ? "swapchain" : "depth"`），加第五个 kind 后未知档
 * 会被叫成 `"depth"` / `"depthOffscreen"` = **归因错**，而附件注册发生在 main 启动流
 * 构造期，现场只剩这一行日志，归因错 = 查不到。
 *
 * 与 Lua 配置词表（`render_graph_config_impl` 的 `{"swapchain","depth","offscreen"}`）
 * **不是一件事**：那张表回答「Lua 里能写哪几档」（未登记的串响亮报错），本函数回答
 * 「这一档叫什么」，两者各自演化，不要合并。
 *
 * 🔴 穷尽 switch、**不许写 `default:`**：`-Wswitch` 只对「switch 缺 case」出声，写了
 * default 就永远不缺 —— 给本枚举加第五个值时这里必须编译不过（`-Wall` + `-Werror`），
 * 逼着改的人逐处回答每个按 kind 分派的位置。
 * @param kind 附件种类
 * @return 与枚举值一一对应的可读名
 */
export inline constexpr std::string_view kindName(RgAttachmentKind kind) {
	switch (kind) {
		case RgAttachmentKind::swapchain: return "swapchain";
		case RgAttachmentKind::depth: return "depth";
		case RgAttachmentKind::offscreen: return "offscreen";
		case RgAttachmentKind::depthOffscreen: return "depthOffscreen";
		case RgAttachmentKind::buffer: return "buffer";
	}
	return "?";  // 不可达（穷尽），消 -Wreturn-type
}

/**
 * attachment 在 pass 中的角色。写角色进 outputs，读角色进 inputs。
 * usage → {layout, stage, access} 推导规则单一真相源 = impl 的 usageInfo 查表（见模块头注释）。
 *
 * 🔴 **storage 两档是 buffer 附件的唯一合法引用方式**（批次 B2-3 本体），且这条规则是**双向**的
 * （`validatePassRef` 两侧各一条，各有单测）：
 *  · 非 buffer 附件用 storage 档引用 ⟹ 拒（image 的同步语义是**布局**，写成 storage 就是
 *    声明"这块 image 我不转布局"——那是静默的漏同步，VVL 里"布局对、缺顺序"正是盲区）；
 *  · buffer 附件用非 storage 档引用 ⟹ 拒（buffer 没有 colorWrite/depthWrite/sampleRead 的
 *    任何一种语义，能落到这里的一定是笔误）。
 * 为什么 storage 档**没有 layout**：`VkBuffer` 不在任何布局状态机里。所以 `usageInfo` 对这两档
 * 返回 `layout = nullopt`，而 `planBarrier` / `planBeginRenderingEntry` 见到 nullopt 直接早退
 * ⟹ **buffer 附件出现在 barrier 计划里这件事，在代码路径上写不出来**。这就是 §7.10 要的
 * "plan-only 的结构性护栏"，而不是一句注释。
 *
 * 🔴 **storageImage 两档与 storage 两档是相反的一条轴**（渲染图 compute pass 档第一刀）：它们
 * 作用在 **image** 附件上、**有**布局（`eGeneral`），是 compute 读写图属 RT 的唯一合法方式；
 * 且只准 `kind == compute` 的 pass 声明（`validatePassRef` 的第三条规则）。**不许拿它们替代
 * storage 两档**，也不许改造 storage 两档去支持 image——那会把上面那条"plan-only 做成类型"的
 * 结构性护栏拆掉（buffer 会重新出现在 image barrier 计划里）。
 */
export enum class RgUsage : uint8_t {
	colorWrite,    // 渲染颜色附件（dynamic rendering color attachment）
	depthWrite,    // 渲染深度附件（每 pass 至多一个）
	sampleRead,    // shader 采样读（图形 **与 compute** 两阶段；stage 见 usageInfo）
	transferRead,  // blit/copy 源读
	transferWrite, // blit/copy 目标写
	storageRead,   // compute/graphics shader 读 storage buffer（**仅 buffer 档**，无布局）
	storageWrite,  // compute/graphics shader 写 storage buffer（**仅 buffer 档**，无布局）
	// 图像 storage 两档（compute pass 档第一刀）：**仅非 buffer 附件 + 仅 compute pass**，
	// 布局 = eGeneral（storage 读写 image 的唯一合法布局），barrier 由图正常发（image 侧
	// 图一直在发 barrier，plan-only 红线只管 buffer/图外侧 → docs/rtgi_realtime_plan.md §3.5）。
	storageImageRead,   // compute shader 读 storage image（eGeneral）
	storageImageWrite,  // compute shader 写 storage image（eGeneral）
};

/** 加载操作（仅写角色有意义）：clear = 清值重建，load = 保留上帧内容。 */
export enum class RgLoadOp : uint8_t { clear, load };

/** 存储操作：store = 保留内容，dontCare = 可丢弃（后续再使用的写会被 compile 拒绝）。 */
export enum class RgStoreOp : uint8_t { store, dontCare };

/** 清除值：kind=depth 用 depth，其余用 color（执行器按 attachment kind 择一）。 */
export struct RgClearValue {
	std::array<float, 4> color{0.1f, 0.1f, 0.1f, 1.0f};
	float depth = 1.0f;
};

/**
 * 附件声明（RgGraphDesc.attachments 元素）：name 全局唯一（编译产物中的 slot 下标）；
 * kind 决定资源来源；format 仅 offscreen/depthOffscreen 可取词表具名格式（各查各表），
 * swapchain/depth 必须 "inherit"（格式由执行器固定，compile 校验）。
 */
export struct RgAttachmentDesc {
	std::string name;
	RgAttachmentKind kind = RgAttachmentKind::swapchain;
	std::string format = "inherit";  // "inherit" = 随 swapchain/depth 现有格式；
	                                 // offscreen 可用具名格式（词表见 isKnownRgFormat）
	// 图属 RT（offscreen / depthOffscreen）专属尺寸：{0,0} = 跟随 swapchain extent
	// （scene_hdr / G-buffer / ao 全是这一档，随窗口重建）；非 0 = **独立分辨率**。
	// 阴影图必须走独立档——把阴影图绑在窗口尺寸上是错的（窗口缩一半阴影 texel 跟着变，
	// 且每次 resize 白白重建整张阴影图）。swapchain/depth 附件必须留 {0,0}（compile 校验）。
	std::array<uint32_t, 2> extent{0u, 0u};
	// **跟随窗口的缩放档**（批 15.3 子步 B；仅 kind=offscreen 合法，compile 校验）：
	// 0 = 跟随（现状逐位不变）；(0,1] = 渲染 extent × 本值（向下取整、下限 1，口径唯一
	// 落点 = scaleRtExtent）。与上面静态 extent 的差别 = 它**随窗口/resize 走**——
	// ssr_trace 半分辨率 march 要的是「渲染网格的一半」这种派生尺寸，不是独立分辨率。
	// 两者同时给时 extent 优先（scale 只作用于「跟随」档）。写进本字段的 pass 其渲染区域
	// 随缩放后的 RT extent（SlotResolver::renderRectFor 第 ② 档，viewport/renderArea 同源）。
	float extentScale = 0.0f;
	// **跨帧历史附件**（TAA 类；仅 kind=offscreen 合法，compile 校验）：语义 =
	// "本帧第一手读它时，读的是**上一帧留下的内容**"。三处后果（都在 compile 落实）：
	//   ① 豁免"读前置"校验（普通附件本帧未写先读 = 报错，历史附件必须允许）；
	//   ② 帧内必须至少有一个 pass 写它（否则永远读未初始化图，只能编译期抓）；
	//   ③ 帧首读它的 barrier src 从 TopOfPipe/eNone 提到 **AllCommands/MemoryWrite**
	//      ——跨 submission 的 RAW 依赖（kFramesInFlight=2 下帧 N 与 N-1 可重叠，
	//      TopOfPipe 不建立任何依赖；论证见 docs/archive/taa_plan.md §2 gap ①）。
	bool history = false;
	// **compute 的 storage image 输出**（compute pass 档第二刀；仅 kind=offscreen 合法）：
	// true ⟹ 执行器装配这张 RT 时额外加 STORAGE usage + 一个 `eGeneral` 的 STORAGE_IMAGE
	// 描述符槽（`RenderTargetCache::storageSlot` 取）。compute pass 的 `storageImageWrite`
	// 输出必须由它承载——默认 sampled 档的 image usage 不含 STORAGE，storage view 直接非法。
	// 🔴 必须与**启动期** `ensure`（模块烘 shader object 时）用同一份规格：两边都从这里
	// 透传到 `RtAttachmentSpec::storageImage`，否则描述符项数漂移 = 每帧 ensure 报错。
	bool storageImage = false;
};

/**
 * 缩放 RT extent 的**口径唯一落点**（批 15.3 子步 B）：scale ≤ 0 = 原样跟随；否则
 * base × scale **向下取整、下限 1**。两处消费必须共用本函数——执行器逐帧装配
 * （Renderer::ensureOffscreenAttachments）与启动期领槽（ensureSsrTraceSlot）各写一份
 * floor = 两个真相源，漂移的形态 = 每帧 RT 重建（尺寸永远对不上缓存）。
 */
export inline constexpr vk::Extent2D scaleRtExtent(vk::Extent2D base, float scale) {
	if (scale <= 0.0f)
		return base;
	const auto one = [](uint32_t v, float f) {
		return std::max(1u, static_cast<uint32_t>(static_cast<float>(v) * f));
	};
	return {one(base.width, scale), one(base.height, scale)};
}

/**
 * 图属 RT（offscreen / depthOffscreen）的**解析后 extent**（这条算法只在这里定义一次）：
 * 独立 extent 非 0 优先，否则跟随 = `scaleRtExtent(base, extentScale)`。
 *
 * 为什么收成函数：「独立 extent 优先」这条规则此前只在执行器逐帧装配
 * （`Renderer::ensureOffscreenAttachments`）写了一份；能力观测批 1 出现第二个消费者
 * （`/state` 能力段的 width/height）后，抄公式 = 第二份真相源——`scaleRtExtent` 头注释
 * 记的教训（两处各写一份 floor = 每帧重建）同型。执行器与观测面吃同一个函数，
 * 「报的尺寸」与「真的建的尺寸」结构上不可能漂。
 * @param declaredExtent 编译产物透传的独立尺寸（{0,0} = 跟随）
 * @param extentScale    跟随档的缩放（≤0 = 原样跟随）
 * @param base           跟随基准（执行器与观测面都传**渲染网格**）
 * @return 实际 RT extent
 */
export inline constexpr vk::Extent2D resolvedRtExtent(std::array<uint32_t, 2> declaredExtent,
	float extentScale, vk::Extent2D base) {
	const auto follow = scaleRtExtent(base, extentScale);
	return {declaredExtent[0] != 0u ? declaredExtent[0] : follow.width,
		declaredExtent[1] != 0u ? declaredExtent[1] : follow.height};
}

/**
 * compute dispatch 组数的**口径唯一落点**（渲染图 compute pass 档第一刀）：逐轴
 * `ceil(extent / workgroup)`，z 轴按 extent.z = 1 算（图属 RT 恒单层），任何轴至少 1
 * （extent 为 0 的退化档也发 1 组——0 组 dispatch 是"看起来跑了其实没跑"的形态，
 * 而 1 组 + shader 侧越界守卫才是本项目一贯的写法）。
 *
 * 🔴 workgroup 任一轴为 0 = **调用方违约**（precheckComputePass 已在编译期拒掉带 0 的
 * workgroup，走到这里还拿到 0 = 有人绕过了预检）。返回**全 0** 而不是抛：本函数是
 * constexpr 纯函数（单测闭式可钉），而全 0 在录制期是"dispatch 参数为 0"的响亮错误形态，
 * 比静默按 1 处理诚实。判据 = tests/test_compute_pass.cppm。
 * @param extent    dispatch 覆盖的像素尺寸（执行器按 sizeFrom slot 现取）
 * @param workgroup 工作组三维尺寸（编译产物透传）
 * @return 逐轴组数 {x, y, z}；workgroup 含 0 = {0, 0, 0}
 */
export inline constexpr std::array<uint32_t, 3> computeDispatchGroups(vk::Extent2D extent,
	std::array<uint32_t, 3> workgroup) {
	if (workgroup[0] == 0u || workgroup[1] == 0u || workgroup[2] == 0u)
		return {0u, 0u, 0u};  // 调用方违约（见接口注释：不抛、不兜 1）
	const auto ceilDiv = [](uint32_t n, uint32_t d) {
		return std::max(1u, (n + d - 1u) / d);
	};
	// z 轴：图属 RT 恒 1 层深度，ceil(1/wgZ) 恒 1（wgZ ≥ 1 已由上方守卫保证）。
	return {ceilDiv(extent.width, workgroup[0]), ceilDiv(extent.height, workgroup[1]),
		ceilDiv(1u, workgroup[2])};
}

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
 * pass 内一条附件引用（RgPassDesc.outputs/inputs 元素）：attachment 名引用
 * RgAttachmentDesc；usage 定角色（写进 outputs / 读进 inputs）；loadOp 仅写角色
 * 有意义（读角色忽略）；clear 在 loadOp=clear 时生效。
 * 同一 attachment 在同一 pass 内至多出现一次（compile 拒绝读写 feedback）。
 */
export struct RgPassAttachment {
	std::string attachment;  // 引用 RgAttachmentDesc.name
	RgUsage usage = RgUsage::colorWrite;
	RgLoadOp loadOp = RgLoadOp::clear;   // 仅写角色有意义；读角色忽略
	RgStoreOp storeOp = RgStoreOp::store;
	RgClearValue clear{};
};

/**
 * pass 种类：
 * - drawMesh：执行 FrameDrawList 段（drawSource → 段边界映射由执行器完成）；
 * - blit：transferRead input → transferWrite output 整幅拷贝（无绘制）；
 * - drawLight（Phase 7 D1 / Phase 8 ①泛化）：固定全屏单 group draw——执行器按
 *   **state 名**绑定预建管线条目（该 kind 的 state 词表 = pass_vocabulary 的
 *   fullscreenPass 档），不走 FrameDrawList 段；outputs 恰一 colorWrite、
 *   inputs = sampleRead（barrier 自动）。
 * - compute（渲染图 compute pass 档第一刀 → docs/rtgi_realtime_plan.md §3.2）：**不
 *   beginRendering、不消费 FrameDrawList**——节点位置（在 pass 循环内、任何 render pass
 *   之外，barrier 之后）由图定，节点体由模块注册的 ComputeEntry::record 录（compute_registry
 *   模块）。图对它的产物 = 图像布局转换（storageImage* → eGeneral）+ 校验（谁产谁消、
 *   usage×kind×pass.kind 三方匹配）+ dispatch 尺寸来源（`RgComputeDesc::sizeFrom`）。
 *   state 词表 = pass_vocabulary 的 kComputePassStates（**独立于 StateKit 那张表**，
 *   compute 没有图形动态状态）。
 */
export enum class RgPassKind : uint8_t {
	drawMesh,  // 执行 FrameDrawList 段（drawSource → 段边界映射由执行器完成）
	blit,      // transferRead input → transferWrite output 整幅拷贝
	// 固定全屏单 group draw（Phase 8 ①起 state 名泛化，不再限 "light"）
	drawLight,
	// 图内 compute 节点：位置归图、节点体归模块 ComputeEntry（第一刀只做机制，不接生产 pass）
	compute,
};

/**
 * pass kind 的可读名（与 `kindName(RgAttachmentKind)` 同族：拼写 = **枚举名**）。
 *
 * ⚠ 与 Lua 配置词表**不是一件事**：`render_graph_config` 里 drawMesh 档写的是 `"draw"`
 * （历史别名），本函数回答「这一档叫什么」而不是「配置里怎么拼」——两张表各自演化，
 * 合并会让配置别名渗进观测面（理由逐条同附件 kindName 的头注释）。
 * 消费方 = `/state` 能力段的 pass kind 字段（`debug_rpc_capabilities`）。
 *
 * 🔴 穷尽 switch、**不许写 `default:`**（同附件档：加了新 kind 这里必须编译不过，
 * 逼着改的人逐处回答每个按 kind 分派的位置）。
 * @param kind pass 种类
 * @return 与枚举值一一对应的可读名
 */
export inline constexpr std::string_view kindName(RgPassKind kind) {
	switch (kind) {
		case RgPassKind::drawMesh: return "drawMesh";
		case RgPassKind::blit: return "blit";
		case RgPassKind::drawLight: return "drawLight";
		case RgPassKind::compute: return "compute";
	}
	return "?";  // 不可达（穷尽），消 -Wreturn-type
}

// pass.state / pass.draws 两个字符串字段的**全部合法值**已迁入叶子模块
// pass_vocabulary（2026-10-02）：state 名 = `kAllPassStates` 按 `RgStateScope` 分档
// 派生出 `kMeshPassStates`（drawMesh 用）与 `kFullscreenPassStates`（drawLight 用；
// state 名同时是 ShaderRegistry 固定条目名——"light" = deferred 逐灯 GGX、
// "ao" = 屏幕空间环境光遮蔽、"tonemap" = HDR→LDR ACES，执行器构造期按名取条目）；
// 段名 = `kAllDrawSources`。两档校验不可并成一张扁平表（否则 kind 与 state 串味的
// 图会放行到执行器深处）——理由与红线写在那张表的头注释里。

/**
 * `restir_resolve` 读哪四张图：门 `rtgi.restir_spatial` 的**唯一**名单主人。
 *
 * 🔴 存在理由（本仓实测过的静默错，不是假想）：一条 compute pass「读哪张图」由**两条独立的
 * 路**决定 —— 图侧的输入边（决定 barrier 与布局）与节点体的描述符映射（决定描述符**实际指向**
 * 哪张图）。它们之间没有任何编译期或运行期对账。只改一边的实测现场：spatial 每帧照跑
 * （profiler 里 mean 4.70 ms）、VVL errors=0 warnings=0、图编译零报错、出厂锚照旧，
 * 而交付面与"根本没有 spatial" **逐位相同**。图侧的输入边断言全绿 —— 它判的是**声明面**。
 * ⟹ 两处必须吃**同一个函数**，而不是各写一份三元表达式（各写一份 = 迟早要漂的那两份）。
 *
 * @param spatial 图事实 `rtgi.restir_spatial`（门开 = spatial 那条 pass 在图里）。
 *                🔴 与 `decorateRtgiTracePass` / `registerRestirProduction` 吃的是同一个 bool
 *                （配置一处取）。两处不同源 = 图里插了 pass 而描述符按另一档指。
 */
export inline constexpr auto restirResolveImageNames(bool spatial) {
	return spatial ? kRestirSpatialImageNames : kRestirTemporalImageNames;
}

/**
 * 帧末一条历史提交 = **pass 名 + 源 + 目的**三样绑成一个结构。
 *
 * 🔴 为什么不是三份平行列表（第 2 段那版就是）：本段从 4 条涨到 7 条（4 reservoir + 3 接收面），
 * 而"错位不会崩、不会报错"，只会让 normal 通道读到上一帧的 radiance —— 一整类不报错的垃圾。把三元组做成一个
 * 元素，错位这件事在**类型上**就表达不出来（先例 = `kRtgiAtrousStages` 的"接线 = 数据"）。
 */
export struct RgHistoryCommit {
    std::string_view passName;   ///< blit pass 名（不进 compute 词表，先例 = `kRtgiCommitPassName`）
    std::string_view source;     ///< 本帧写的图（transferRead）
    std::string_view destination;///< 下一帧读的历史（transferWrite）
};
/// spatial 门关时的七条历史提交（前四条源 = temporal 输出；后三条 = 当前帧接收面）。
export inline constexpr std::array<RgHistoryCommit, 7> kRestirCommits{{
    {"restir_commit0", kRestirTemporal0Name, kRestirHist0Name},
    {"restir_commit1", kRestirTemporal1Name, kRestirHist1Name},
    {"restir_commit2", kRestirTemporal2Name, kRestirHist2Name},
    {"restir_commit_meta", kRestirTemporalMetaName, kRestirHistMetaName},
    {"restir_commit_surface0", kRestirSurface0Name, kRestirSurfaceHist0Name},
    {"restir_commit_surface1", kRestirSurface1Name, kRestirSurfaceHist1Name},
    {"restir_commit_surface2", kRestirSurface2Name, kRestirSurfaceHist2Name},
}};

/// spatial 门开时的七条历史提交：前四条源 = **spatial 输出**（标准 ST-ReSTIR）。
///
/// 规格 §6.1：spatial 开时提交源必须是 spatial 四张（「提交 temporal 会让 spatial 的贡献
/// 永远进不了下一帧」），而下一帧 temporal 读的就是这份历史 ⟹ 下一帧 temporal 读的是上一帧
/// **最终的**（spatial 之后的）reservoir。这里不新增 blit，只把既有四条 `restir_commit*`
/// 的源从 temporal 换成 spatial；接收面三条不变。
export inline constexpr std::array<RgHistoryCommit, 7> kRestirCommitsSpatial{{
    {"restir_commit0", kRestirSpatial0Name, kRestirHist0Name},
    {"restir_commit1", kRestirSpatial1Name, kRestirHist1Name},
    {"restir_commit2", kRestirSpatial2Name, kRestirHist2Name},
    {"restir_commit_meta", kRestirSpatialMetaName, kRestirHistMetaName},
    {"restir_commit_surface0", kRestirSurface0Name, kRestirSurfaceHist0Name},
    {"restir_commit_surface1", kRestirSurface1Name, kRestirSurfaceHist1Name},
    {"restir_commit_surface2", kRestirSurface2Name, kRestirSurfaceHist2Name},
}};

/**
 * 按 `restir_spatial` 选提交表。
 *
 * 🔴 装饰器与测试必须吃同一份：各写一份三元表达式 = 两张会漂的真相源，而"提交源选错"的症状
 * 是历史读到上一帧的 temporal（spatial 门开时等于把标准 ST-ReSTIR 悄悄退回 temporal-only），
 * 画面照动、VVL 照静默。
 *
 * @param spatial 图事实 `rtgi.restir_spatial`（与装饰器/节点体同一个 bool）。
 * @return spatial 开 = `kRestirCommitsSpatial`（源 = spatial 四张）；关 = `kRestirCommits`
 *         （源 = temporal 四张）。三条接收面提交在两档里相同。
 */
export inline auto restirCommits(bool spatial) -> const std::array<RgHistoryCommit, 7>&
{
    return spatial ? kRestirCommitsSpatial : kRestirCommits;
}

/// ReSTIR DI 的**四条**帧末历史提交：本帧**最终**（final 写回后）reservoir → 下一帧 reservoir
/// 历史、本帧表面 → 下一帧表面历史。配对同样由 `RgHistoryCommit` 三元组表达（理由同上面
/// restir 那张表）。
///
/// 🔴 **reservoir 的源必须是 final 的写回**（`rtgi_di_shade_res0/1`），不是 initial 的
/// `rtgi_di_res0/1`、不是 temporal 的 `rtgi_di_tmp_res0/1`、也不是 spatial 的
/// `rtgi_di_spatial_res0/1`：
///   · 下一帧 temporal 要复用**本帧最终**（时域 + 空间合并后的 reservoir）；
///   · final 是目前图里唯一收口的 pass：它把天空 / 无效 / 灯类型不对的像素清成空
///     reservoir，那个清理**只写在 shade 两张里**。提交 spatial 会把这些清零丢掉，
///     让一条无效 reservoir 带着 M 继续跨帧累积——症状只是"偶发脏数据"，没有东西会响。
///   · 2026-11-13 起 final **不再改写可见性**（可见性复用已删除），所以 shade 与 spatial
///     的**有效像素**逐位相同；留 shade 这一对是为了保住"本帧最终只有一个写口"这条
///     不变量，不是因为内容不同。
/// 与规格 §6.1 的「下一帧 temporal 读上一帧最终输出」同一条裁决，也是 GI 链
/// `kRestirCommitsSpatial` 的同一条（源 = 本帧最终）。
export inline constexpr std::array<RgHistoryCommit, 4> kRtgiDiCommits{{
    {"rtgi_di_commit_res0", kRtgiDiShadeRes0Name, kRtgiDiHistRes0Name},
    {"rtgi_di_commit_res1", kRtgiDiShadeRes1Name, kRtgiDiHistRes1Name},
    {"rtgi_di_commit_surf0", kRtgiDiSurf0Name, kRtgiDiSurfHist0Name},
    {"rtgi_di_commit_surf1", kRtgiDiSurf1Name, kRtgiDiSurfHist1Name},
}};

/**
 * 一轮 à-trous 的**接线**（单一真相源）：pass/state 名、本轮输出、上一轮输入、步长。
 *
 * ## 为什么这张表住 render_graph（而不是装饰器或节点体）
 *
 * 接线是**图拓扑**（谁读谁、谁写谁），它的两个消费者都在图的边界上：装饰器（把 pass 与附件
 * 插进 desc）和节点体（把 `g_prev`/`g_out` 映射到堆槽）。装配层也要它来登记 `ComputeRegistry`
 * 条目。三处各写一份 = 加一轮要改三处，漏一处分别是「读前置编译期拒」「节点体接错图但能跑」
 * 「启动期 throw 点名 state」——三种都不在同一层，最难查的正是中间那种。
 * 表住 render_graph ⟹ 装饰器、节点体、装配层都 import 它（后两者本来就已经 import），
 * **加一轮只改这一张表 + 词表**（词表漏登记的护栏见下面 static_assert）。
 *
 * ## 为什么带 step 而不是让节点体算 `1 << round`
 *
 * step 是**接线的语义**（第几轮用多大支撑），不是节点体的实现细节；而且它必须与图序同源——
 * 表序 = 执行序（第 k 轮读第 k−1 轮），step 跟着表走，节点体只把它抄进 push。
 * `step` 的取值 = 1/2/4（à-trous 的逐轮加倍），改核/加轮次只改这张表。
 */
export struct RtgiAtrousStage {
	std::string_view passName;  ///< = state 名 = `ComputeRegistry` 条目名
	std::string_view outName;   ///< 本轮输出（storageImageWrite + sizeFrom 来源）
	std::string_view prevName;  ///< 本轮 `g_prev`（round 0 = `rtgi_fixed`，与 `g_m1` 同槽）
	uint32_t step;              ///< 本轮步长（1/2/4）
};

/**
 * 三轮 à-trous 的接线表（fixed→A→B→`rtgi_diffuse`，**表序 = 依赖序 = 执行序**）。
 * 🔴 反了就是「读前置」的编译期拒（阳性 = tests/test_render_graph.cppm 的 rtgi 用例）。
 * 🔴 下面的 static_assert 把「表里的 state 名」绑到 `pass_vocabulary::kComputePassStates`：
 *    加一轮而忘登记词表 → 编译期红，而不是启动期才 throw（后者要真设备才看得见）。
 */
export inline constexpr std::array<RtgiAtrousStage, 3> kRtgiAtrousStages{{
	{.passName = kRtgiAtrous0PassName, .outName = kRtgiAtrousAName,
		.prevName = kRtgiFixedName, .step = 1u},
	{.passName = kRtgiAtrous1PassName, .outName = kRtgiAtrousBName,
		.prevName = kRtgiAtrousAName, .step = 2u},
	{.passName = kRtgiAtrous2PassName, .outName = kRtgiDiffuseName,
		.prevName = kRtgiAtrousBName, .step = 4u},
}};
static_assert(std::ranges::all_of(kRtgiAtrousStages,
	[](const RtgiAtrousStage& s) { return isComputePassState(s.passName); }),
	"kRtgiAtrousStages 里的每个 passName 都必须在 pass_vocabulary::kComputePassStates 里"
	"（加轮次先登记词表，否则执行器构造期才会 throw）");

/**
 * specular 那一路的三轮 à-trous 接线表（P2a 第 2 步，门 `rtgi.nrd_split_tail`）。
 *
 * ## 为什么这是一张**独立的表**而不是给上面那张加一列
 *
 * 两路的差别**只有名字**：step / 轮数 / workgroup / SPV / guides（depth+normal）/ σ_l 的尺度档
 * 全部共用。加一列（`outNameSpec` / `prevNameSpec` …）会让"struct 里哪一列属于哪一路"变成运行期
 * 才看得出的事，而本仓对"两条路共用一份接线"的一贯表达 = **两张同型表 + 一个按档选表的函数**
 * （先例 = `kRestirCommits` / `kRestirCommitsSpatial` 那一对，判据同一条：选表点只有一处）。
 *
 * 🔴 两路的 step **必须逐字相同**（1/2/4）：两路走的是同一个 SPV、同一个滤波核形状，step 不同
 *    = 两条链的支撑半径不同，对撞读数里会掺进"核不一样"这一项。这条不靠注释：下面那条
 *    `static_assert` 逐轮比两表的 step，漂了编不过。
 * 🔴 round 0 的 `prevName` 仍是 `kRtgiFixedName` 这枚**哨兵**（不是 `_spec` 图）：装饰器
 *    `rtgiAtrousPassDesc` 里那条「round 0 不重复声明 prev 输入边」的判据吃的就是它（同一张
 *    附件在同一条 pass 里引用两次会被图编译拒），而节点体 `atrousInputNames` 在门开时把它换算成
 *    "本路的 accum"。改这枚哨兵 = round 0 多一条引用未申报图的边。
 */
export inline constexpr std::array<RtgiAtrousStage, 3> kRtgiAtrousStagesSpec{{
	{.passName = kRtgiAtrous0SpecPassName, .outName = kRtgiAtrousASpecName,
		.prevName = kRtgiFixedName, .step = 1u},
	{.passName = kRtgiAtrous1SpecPassName, .outName = kRtgiAtrousBSpecName,
		.prevName = kRtgiAtrousASpecName, .step = 2u},
	{.passName = kRtgiAtrous2SpecPassName, .outName = kRtgiDiffuseSpecName,
		.prevName = kRtgiAtrousBSpecName, .step = 4u},
}};
static_assert(std::ranges::all_of(kRtgiAtrousStagesSpec,
	[](const RtgiAtrousStage& s) { return isComputePassState(s.passName); }),
	"kRtgiAtrousStagesSpec 里的每个 passName 都必须登记进词表（与上面那张表同一条护栏）");
/** 两表的逐轮 step 相同、且**没有任何一轮的输出同名**（两路各写各的图）。仅用于编译期。 */
constexpr bool rtgiAtrousSpecTablesWellFormed() {
	if (kRtgiAtrousStages.size() != kRtgiAtrousStagesSpec.size())
		return false;
	for (size_t i = 0; i < kRtgiAtrousStages.size(); ++i) {
		if (kRtgiAtrousStages[i].step != kRtgiAtrousStagesSpec[i].step)
			return false;
		if (kRtgiAtrousStages[i].outName == kRtgiAtrousStagesSpec[i].outName)
			return false;
	}
	return true;
}
static_assert(rtgiAtrousSpecTablesWellFormed(),
	"两路的轮数与逐轮 step 必须相同（同一个 SPV、同一个核形状；step 不同 = 对撞读数里掺进核之差），"
	"且同一轮的两路输出不许同名（同名 = specular 那一路把 diffuse 的中间结果盖掉）");

/**
 * **一条 signal 路**用到的六张图的名字（P2a 第 2 步：diffuse 路 / specular 路各一份）。
 *
 * ## 为什么这是一条缝（判据 = "一个决定、六个消费点"）
 *
 * 「这一路读哪张写哪张」被两侧各吃三次：装饰器挂边（pack 的输出边、temporal 的三入三出、
 * à-trous 的 m1/m2/len）、节点体领槽（同名各领一次）。两路各写一份 = 六处 × 两路 × 两侧 =
 * 二十四处可以互相判得不一样，而这类"图边指 A 而描述符指 B"在本仓是**实测过的静默错**
 * （画面向、compile 过、VVL 静默）。收成一枚 struct 之后，档 → 名字只有一次映射，
 * 两侧吃的是**同一个返回值**。
 *
 * 🔴 `specPath` 的入参**不是**配置位，而是"这一路是谁"：它由装配层折好的 `splitTailArm` 决定
 *    specular 那一路**存不存在**（`rtgiNrdSplitTailNames` 那一侧），本函数不知道也不该知道门。
 * ⚠ `filtered` 这一枚在两条路上不对称是**刻意**的：diffuse 路的 `filtered` = `rtgi_diffuse`
 *    之后**还**要过 `rtgi_nrd_unpack` 的出口（并在那里与 specular 合成），specular 路的
 *    `filtered` = `rtgi_diffuse_spec` **就是** unpack 的 `g_specular` 输入，没有下一站。
 */
export struct RtgiNrdSignalNames {
	std::string_view radiance;  ///< pack 的本路输出（temporal 的 `g_radiance`）
	std::string_view accum;     ///< temporal 的本路一阶矩（à-trous 的 `g_m1`）
	std::string_view accum2;    ///< temporal 的本路二阶矩（à-trous 的 `g_m2`）
	std::string_view len;       ///< temporal 的本路帧数（à-trous 的 `g_len`）
	std::string_view fast;      ///< temporal 的本路快历史（今天只有下一帧的自己读）
	std::string_view filtered;  ///< 本路 à-trous 末轮的输出
};

/** 上面那条映射的**唯一实现点**（纯映射、constexpr、不发任何调用）。 */
export constexpr RtgiNrdSignalNames rtgiNrdSignalNames(bool specPath) {
	if (!specPath)
		return {kRtgiNrdRadianceName, kRtgiNrdAccumName, kRtgiNrdAccum2Name, kRtgiNrdLenName,
			kRtgiNrdFastName, kRtgiDiffuseName};
	return {kRtgiNrdRadianceSpecName, kRtgiNrdAccumSpecName, kRtgiNrdAccum2SpecName,
		kRtgiNrdLenSpecName, kRtgiNrdFastSpecName, kRtgiDiffuseSpecName};
}

/**
 * 一条 signal 路的**接线表**按档选表（装饰器 / 节点体 / 装配层三处共用，判据同 `kRestirCommits`）。
 * @param specPath true = specular 那一路（只有分通道档存在；门关档装配层根本不会问它）
 */
export constexpr auto rtgiAtrousStages(bool specPath) -> std::span<const RtgiAtrousStage> {
	return specPath ? std::span<const RtgiAtrousStage>{kRtgiAtrousStagesSpec}
	                : std::span<const RtgiAtrousStage>{kRtgiAtrousStages};
}

/**
 * NRD 自研尾的**递归历史**住在哪一轮（表下标）：第 `kRtgiNrdRecursionRound` 轮 à-trous 的输出
 * 除了喂下一轮，**还**是帧末 `rtgi_nrd_commit` 的源 = 下一帧 temporal 的颜色历史
 * （`docs/denoiser_mechanism_spec.md` §2，SVGF 的递归历史）。
 *
 * 🔴 **这条事实有四个消费者，只能有一个落点**：① 装饰器挂那条 commit 的源边（读
 * `kRtgiAtrousStages[kRtgiNrdRecursionRound].outName`）；② 节点体决定那一轮输出的 `.a` 要不要
 * 带 viewZ（`rtgi_realtime_denoise.cppm`，因为 temporal 的深度判据吃历史 `.a`）；③④ 两侧各自的
 * 测试锚。写成两处字面量 `0` 的话，"改轮次"这件事就会只改一半：现场是**颜色历史的 `.a` 变成
 * 常数 1.0** ⟹ 每帧 disocclusion 全判"历史不可用" ⟹ 递归静默失效，而画面照动、VVL 照静默
 * （本仓那类不响亮错的标准形态）。判据 = `tests/test_restir_gi.cppm` 的
 * 「nrd 自研尾递归历史源树契约」，两条变异（源接回 accum / `.a` 不再透传）各自红一条。
 */
/**
 * NRD 自研尾**实际做空间滤波的 à-trous 轮数**（M3 缩核，2026-11-16）：前 `kRtgiNrdAtrousRounds`
 * 轮正常跑 5×5 孔洞核（step 1、2），其余轮退化成逐字节拷贝（push 位 `copyOnly`，见
 * `rtgi_atrous.comp.slang` 那枚字段的注释）。`kRtgiAtrousStages` 本身**不变**（仍三轮），
 * 变的只有"门开档每轮干什么"。
 *
 * ## 为什么这枚常量住 render_graph 而不是节点体
 *
 * 它和 `kRtgiAtrousStages` 是同一族事实（"第几轮用多大支撑"），而那张表的消费者有三个
 * （装饰器 / 节点体 / 装配层）。轮数写进节点体 = 加轮次要改两处，漏一处的现场是"最后一轮
 * 又被滤了一遍"（画面照动，只有读数会发现）。与 step 同一个理由，见上面那段。
 *
 * ## 为什么留 2 轮、以及为什么**不是** 1 轮
 *
 * `docs/denoiser_mechanism_spec.md` §4.1 M3 给的是"5×5×3 → 5×5×2（step 1,2）"。留 1 轮的话
 * 等效空间支撑只剩 5×5（step1），而 M1 的递归历史只是把支撑**跨帧**摊开——帧内太弱会直接把
 * 噪声放回交付面。取 2 = 帧内支撑 5→9、跨帧再摊，两侧都还在。
 *
 * 🔴 必须 `>= 1`：轮数为 0 ⟹ 门开档三轮全退化成拷贝 ⟹ `rtgi_nrd_accum` 未经任何空间滤波就
 *    上屏并**进入颜色历史**（M1 那条递归把模糊的来源换成"没有模糊"），而图上一条断言都不会红。
 *    下面那条 static_assert 就是这个下界的机器判据。
 */
export inline constexpr size_t kRtgiNrdAtrousRounds = 2u;
static_assert(kRtgiNrdAtrousRounds >= 1u && kRtgiNrdAtrousRounds <= kRtgiAtrousStages.size(),
	"kRtgiNrdAtrousRounds 必须落在 [1, kRtgiAtrousStages.size()]（0 = 门开档完全不滤波、"
	"超过表长 = 没有任何一轮被缩，两种都是静默错）");

export inline constexpr size_t kRtgiNrdRecursionRound = 0u;
/** 上面那一轮在接线表里的**输出附件名**（装饰器挂 commit 源边、节点体定 `.a` 档共用的取值入口；
 *  写成函数而不是常量，是为了让"它 = 接线表里那一轮的 outName"这件事是个可被源树锚点切体的函数体，
 *  而不是跨行的初始化式——跨行初始化式数 token 的判据会把换行/缩进当内容，一漂就假红/假绿）。 */
export inline constexpr std::string_view rtgiNrdRecursionOutName() {
	return kRtgiAtrousStages[kRtgiNrdRecursionRound].outName;
}
/**
 * **spec 那一路**的递归轮输出名（P2b 第 2 步：spec 的历史提交要吃自己那一路的第 0 轮输出）。
 *
 * 🔴 轮次**必须**与 diffuse 那一路同一个值（都取 `kRtgiNrdRecursionRound`，两表逐轮同 step 已由
 *    `rtgiAtrousSpecTablesWellFormed` 那条 static_assert 钉住）：两路走同一个 SPV，一路取第 0 轮、
 *    另一路取第 1 轮 = 两条链的颜色历史来自不同强度的滤波，而画面照动。
 * ⚠ 与上面那条刻意分成两个函数、不写成带默认值的参数：源树锚点比的是**函数体字面量**，
 *    合并会让 diffuse 那条锚跟着改形（而那条锚是既有的回归网）。
 */
export inline constexpr std::string_view rtgiNrdRecursionOutSpecName() {
	return kRtgiAtrousStagesSpec[kRtgiNrdRecursionRound].outName;
}

/**
 * à-trous 的 `g_len`（σ_l 亮度项的**逐像素历史长度**输入，2026-11-16 本刀）读哪张图；
 * **返回空 = 本档不吃这张图**（门关：legacy 尾与出厂档）。
 *
 * ## 为什么这枚决定住 render_graph 而不是两侧各写一份
 *
 * 「à-trous 读不读 `rtgi_nrd_len`」是**一个事实、两个消费点**：① 装饰器据此给每条 à-trous pass
 * 挂不挂那条 `sampleRead` 边（漏挂 = 采样时布局未转换，VVL 红）；② 节点体据此领不领那枚
 * SAMPLED_IMAGE 堆槽（不领 = `makeMappedCompute` 少一条 mapping，启动期 throw）。
 * 两侧各写一份 `nrdShape ? kRtgiNrdLenName : ...` 就是两份会漂的真相源，而"只改一边"的现场
 * 要么响亮（throw / VVL）要么静默（图边指 A 而描述符指 B）——与上面 `rtgiNrdRecursionOutName`
 * 那条"四个消费者一个落点"是同一条纪律，先例 = 本文件 `restirCommits(bool)` 的按门选表。
 *
 * ## 为什么空串而不是 `std::optional` / 一个 bool + 一张名表
 *
 * 两个消费点对"没有输入"的处置**不同**（装饰器 = 不发边；节点体 = 把 `g_len` 别名到本轮
 * `g_m1` 已有的采样槽，因为 SPV 无条件声明了 binding 6，mapping 必须覆盖它），所以这里只回答
 * "读哪张图"，不回答"怎么处置没有"。空 `string_view` 就是"没有"的最小载体：`std::string_view`
 * 本来就在两侧手上（`atrousInputNames` 的另外三枚同型），换 optional 会让四个字段变成两种类型。
 *
 * 🔴 **门关返回空**这件事本身是"legacy 尾与出厂档逐位不变"的机器落点之一：门关既不发边也不
 *    领新槽，`rtgi_nrd_len` 那张图在门关档**根本不存在**（`:decorate_rtgi_nrd` 整段不落地），
 *    所以"别名到 g_m1"在类型上与尺寸上都自洽。判点 = `tests/test_restir_gi.cppm` 的
 *    「σ_l 逐像素 1/√A 源树契约」①（把这一行的短路删掉 ⟹ 门关去领一张不存在的图）。
 */
export constexpr auto rtgiAtrousLenName(bool nrdShape) -> std::string_view {
	if (!nrdShape)
		return {};
	return kRtgiNrdLenName;
}

/**
 * 真命中距离附件 `rtgi_hitdist` 的**存在判据**（P1：补 NRD 合同里 hitDist 那一半）。
 *
 * 🔴 **尾存在 ⟺ 本附件存在** ⟺ resolve 的 push 位 `outHitDist` 为 1，两处必须同源：装饰器按它
 * 申报附件 + 挂 resolve 的输出边 + pack 的输入边，装配层按它给 push 位与描述符（判点 =
 * `appendRtgiAttachments` / `appendRtgiDenoiseTail` 里那条同形合取）。空串 = 不申报、不发边、
 * 节点体走别名支，取值只准走本函数 —— 各写一份的现场与 `rtgiAtrousLenName` 那条完全同型
 * （图边指 A 而描述符指 B）。
 *
 * ## 为什么这张图不由 pack 自己写（"pack 反正已经算出了 viewZ 和 hitT"这条直觉不成立）
 *
 * pack 只在尾存在时进图 ⟹ 写者会变成「一条按名取的**采样**槽」，即「一张由采样写入、由 storage
 * 读取的图」；而全仓所有 signal 附件都是 **storage 写 + 采样读**（`kRtgiNrdAttachmentRows` 那张
 * 表的格式列就是这条口径的登记表）。写者换成生产段末条 pass（= resolve，它今天已经是
 * `rtgi_fixed`/`rtgi_fixed2` 的写者）零风险，且米制距离在链上**只有它**能算（trace 臂在尾存在时
 * 根本不在图里，见 `:decorate_rtgi` 头注释那两条臂）。
 *
 * ## 为什么存**原始米制**而不是归一化值（跨消费者口径）
 *
 * 归一化用哪一组参数是**消费者侧**的决定：P1.5 起两条消费路（pack 的 `radiance.w` 与 external 臂
 * 的 `rtgi_fixed2.a`）共用 `nrdNormHitDist` + **同一枚**米刻度 `rtgi.denoise.hitdist_meter_scale`，
 * 但那是**消费者侧**的两个调用点；附件里存的仍是米制原件，换一个消费者换参数不必反解。
 * 附件里存归一化值 = 第二个人要换参数时得反解回米制（`h·f/(1−h)`，fp16 下在 h→1 处失真）。
 */
export constexpr auto rtgiHitDistName(bool nrdTail) -> std::string_view {
	if (!nrdTail)
		return {};
	return kRtgiHitDistName;
}

/**
 * 二阶矩附件 `rtgi_fixed_variance` 的**存在判据**（P2a：分通道档下矩不被 specular 顶掉）。
 *
 * 🔴 形状逐字同上面 `rtgiHitDistName`（同一类静默错只有一个来源才堵得住）：入参是**已经折好**
 * 的合取「自研尾的分通道档」= `restir && nrdShape && nrd_split_tail`。图侧折**一**
 * 次（`decorateRtgiTracePass` 定义处，裸 bool 只在那里同时在手上），折好的值同时给
 * `appendRtgiAttachments` 与 `insertRestirPasses`；节点体侧折一次（`main_gi.cppm`）。
 * 本函数**不**自己读配置：装饰器不读配置是 `:decorate_rtgi` 头注释里那条纪律（第二个读配置的
 * 地方 = 两条路径可以各自认为该自己上）。
 *
 * 空串 = 三件事同时不发生：装饰器不申报附件、resolve 不挂那条输出边、节点体把 `g_out3`
 * **别名**到 `rtgi_fixed2` 的 storage 槽并保证一次都不写（SPV 无条件声明 binding 16）。
 *
 * 入参叫 `splitTail` 而不叫 `nrdSplitTail`：本函数只回答"这张附件在不在"，门名住在调用点；
 * 与 `rtgiAtrousLenName(bool nrdShape)` / `rtgiHitDistName(bool nrdTail)` 同形（参数名 = 那条
 * 合取的名字，不是配置键的名字）。
 */

export constexpr auto rtgiFixedVarianceName(bool splitTail) -> std::string_view {
	if (!splitTail)
		return {};
	return kRtgiFixedVarianceName;
}

/**
 * spec 那一路的方差附件 `rtgi_fixed_variance_spec` 的**存在判据**（P2b，2026-11-18）。
 *
 * 🔴 与上一条**同一个入参、同一个折好的合取**（`restir && nrdShape && nrd_split_tail`），刻意**不新开一枚配置位**：两张方差图的"在不在"是同一个决定的两半
 *   —— 少一张的现场是那条 à-trous 输入链断掉（本仓的白墙），多一张的现场是门关档逐位锚红。
 *   判点分家 = 允许两者单独漂，那正是这两种现场共同的前提。
 * 空串时同样三件事不发生：不申报附件、resolve 不挂那条输出边、节点体把 `g_out4` **别名**到
 *   `rtgi_fixed2` 的 storage 槽并保证一次都不写（SPV 无条件声明 binding 17）。
 */
export constexpr auto rtgiFixedVarianceSpecName(bool splitTail) -> std::string_view {
	if (!splitTail)
		return {};
	return kRtgiFixedVarianceSpecName;
}

/**
 * temporal 的 `g_moments` 输入**读哪张图**（P2a 第 2 步建、P2b 起按路）——一个决定，三处共用。
 *
 * 🔴 三个取值：
 *   - 门关档（两路都问这个）= `rtgi_fixed2`：本帧的二阶矩 `O² + var·weightSum²`，与 `m1 = O` 同域；
 *   - 分通道档 diffuse 路 = `rtgi_fixed_variance`：**diffuse 交付域**的方差；
 *   - 分通道档 spec 路 = `rtgi_fixed_variance_spec`：**spec 交付域**的方差。
 *   后两个是**纯方差**（不是二阶矩），因为那一档的 `m1` 换成了 demod 信号，`var = max(0, m2 − m1²)`
 *   只能在消费侧现拼 `m2 = m1² + var`。三侧各自的现场：
 *   - 图侧：本函数的返回值就是那条输入边的附件名（`rtgiNrdTemporalPassDesc`）；
 *   - 节点体：同一个返回值决定领哪枚采样槽；
 *   - shader：`push.splitTail` 决定"按方差拼"还是"直接当 m2"。
 *   三者不同源 = 本仓那条"图边指 A 而描述符指 B"的静默错，而且这次连数值口径都一起错
 *   （把方差当二阶矩减 = σ_l 塌成 eps，画面糊成一片而一条断言都不红）。
 * 🔴 P2b 起**两路不再共用一张**：P2a 的"共享 variance"是近似（`var` 属于组合出射 `O`，而 spec
 *   的交付要再除 `F0`），实测的代价 = 阳性锚两格 spec 极值 1242 / 292。换算式 →
 *   `restir_resolve.comp.slang` 那对写点；名字的两处登记 = 上面两条 `rtgiFixedVariance*Name`。
 * ⚠ 与上面两条 `rtgiFixedVariance*Name` 的区别只在"空串时给谁"：那两张附件**不存在**的档，
 *   这条输入边仍然要在（temporal 恒读一张矩源），所以这里回落到 `rtgi_fixed2`。
 */
export constexpr std::string_view rtgiNrdMomentsName(bool splitTail, bool specPath) {
	const auto varianceName = specPath ? rtgiFixedVarianceSpecName(splitTail)
	                                   : rtgiFixedVarianceName(splitTail);
	return varianceName.empty() ? kRtgiFixed2Name : varianceName;
}

/**
 * 湿面权重附件 `rtgi_wet_weight` 的**存在判据**（P4a，2026-11-19，能力组
 * `rtgi.denoise.wet_spec_filter`）。形状逐字同上面 `rtgiFixedVarianceName`：入参是**已经折好**的
 * 合取「分通道档 且 湿面能力组开」，本函数不读配置（第二个读配置的地方 = 两条路径各自决定）。
 *
 * 空串 = 三件事同时不发生：装饰器不申报这张附件、pack 不挂那条输出边、节点体把 binding 14
 * **别名**到 `g_outRadiance` 的存储槽并保证一次都不写（SPV 无条件声明它）。
 *
 * 🔴 为什么这张图**不挤进** `guides0` 的空闲格：guides0 的四格是有契约载荷的（viewZ / roughness /
 *   confidence / valid，读者 = `rtgi_nrd_temporal`），借一格 = 下一刀动 guides 时两个消费者互相
 *   解释对方的语义 —— 本仓登记过的"同一张图两种语义"就是这个形态。
 * ⚠ 权重只在**分通道档**有意义（它乘的是 spec 那一路的滤波强度），所以合取里的 `splitTail`
 *   不是冗余：门关/外部档根本没有那条 pass 与那条读边。
 */
export constexpr auto rtgiWetWeightName(bool wetSpecFilter) -> std::string_view {
	if (!wetSpecFilter)
		return {};
	return kRtgiWetWeightName;
}

/**
 * **spec 那一路交给 unpack 的是哪张图**（P4a 的唯一名字选择点，形如 `rtgiNrdMomentsName`）。
 *
 * 一个决定、三处共用，三处必须同一个返回值：
 *   - 图侧：`rtgiNrdUnpackPassDesc` 挂的那条 `g_specular` 输入边的附件名；
 *   - 节点体：`RtgiNrdUnpack` 按同一个返回值领那枚采样槽（领错 = 描述符指 A 而图边指 B，
 *     本仓实测过的静默错）；
 *   - 新 pass：它的**输入**恒是 `rtgi_diffuse_spec`（三轮的输出），输出才是本函数的返回值。
 *
 * ⚠ 关档返回 `rtgi_diffuse_spec`（不是空串、也不是"回落"）：那张图在**两档都在**，差别只是
 *   有没有被再压一次。与 `rtgiNrdMomentsName` 那条"空串时回落"的形态不同，别照抄。
 * @param wetSpecFilter 折好的合取（`splitTail && wet_spec_filter`）；调用方不许在这里再判一次门
 */
export constexpr std::string_view rtgiNrdSpecFilteredName(bool wetSpecFilter) {
	return wetSpecFilter ? kRtgiDiffuseSpecWetName : kRtgiDiffuseSpecName;
}

/**
 * 一条 signal 路**读哪四张跨帧历史**（P2b，2026-11-18）：按路选表，唯一实现点。
 *
 * ## 为什么这是一条缝（判据 = "一个决定、六个消费点"）
 *
 * 与 `rtgiNrdSignalNames(bool specPath)` 同一条理由：这四张被图侧（temporal 的四条输入边、
 * 四条 commit 的目的端）与节点体侧（四枚采样槽、四枚 generation）**共用**，两路各抄一份
 * 字面量 = 十六处可以互相判得不一样，而这类错法的现场是"换代判据去比另一条链的 generation"
 * ——不崩、不报错，只是那条链的历史静默失效。
 *
 * 🔴 顺序**必须**与两张 contracts 表逐字对齐（`kRtgiNrdHistNames` / `kRtgiNrdHistSpecNames`）：
 *    下标承重（节点体 `histGenerations[i]` 与 `kRtgiNrdHistSpecs[i]` 按同一个 i 走）。判据 =
 *    `rtgi_nrd_impl.cppm` 那条「同序同数」的 static_assert + `:decorate_rtgi_nrd` 那条按名逐个比。
 * ⚠ `specPath = true` 的四张只在分通道档存在（门关/外部三档根本不在图里），而本函数**不判门**：
 *    `specPath` 只回答"哪一路"，与 `rtgiNrdSignalNames` 同一条纪律（门的合取住在折点）。
 */
export constexpr auto rtgiNrdHistNames(bool specPath) -> std::span<const std::string_view> {
	return specPath ? std::span<const std::string_view>{kRtgiNrdHistSpecNames}
	                : std::span<const std::string_view>{kRtgiNrdHistNames};
}

/**
 * compute pass 的**声明块**（渲染图 compute pass 档第一刀）。
 *
 * 图只登记两件事：工作组尺寸 + 「dispatch 从哪个附件取尺寸」。图**不知道**也不该知道
 * shader 本体、描述符、push 布局——那些全在模块的 ComputeEntry 里（compute_registry 模块，
 * `docs/rtgi_realtime_plan.md` §3.2 第 7 条：图负责节点的位置/附件/布局转换/校验，回调只
 * 负责绑 shader object、填 push、发 dispatch）。
 *
 * ⚠ 指定初始化（AGENTS 红线二）。
 */
export struct RgComputeDesc {
	// 工作组三维尺寸（x/y/z 均 ≥1，precheckComputePass 拒 0）。默认 8×8×1 = 本项目
	// 图像类 compute 的常用档（IZB/EVSSM/mip 链同族）。
	std::array<uint32_t, 3> workgroup{8u, 8u, 1u};
	// dispatch 尺寸来源：**必须是本 pass 的一个 storageImageWrite 输出附件名**
	// （precheckComputePass 拒其余形态）。取该附件自己的 extent（SlotResolver::
	// extentForSlot）——半分辨率 RT（extentScale=0.5）的 dispatch 天然跟着走，
	// 图不猜、模块不重复算（同 scaleRtExtent 的「两处各写一份 = 两个真相源」教训）。
	std::string sizeFrom;
};

/**
 * pass 声明（RgGraphDesc.passes 元素）：name 必填；kind 定执行语义；
 * state = RenderState 名（名字字符串，零 handle，执行器解析；drawMesh 必填，blit 忽略；
 * 合法值 = pass_vocabulary 按 kind 分档的 state 子集）；drawSource = FrameDrawList 段名
 *（drawMesh 必填；合法值 = kAllDrawSources）。outputs = 写角色、inputs = 读角色。
 */
export struct RgPassDesc {
	std::string name;
	RgPassKind kind = RgPassKind::drawMesh;
	std::string state;       // RenderState 名（名字字符串，零 handle，执行器解析）；
	                         // drawMesh 必填，blit 忽略；合法值见 pass_vocabulary::kAllPassStates
	std::string drawSource;  // FrameDrawList 段名（合法值见 pass_vocabulary::kAllDrawSources）；drawMesh 必填
	// 本 pass 的渲染区域（viewport + scissor）相对附件原点的偏移 / 尺寸。
	// 默认 {0,0,0,0} = 跟随本 pass 的渲染区域（交易窗口尺寸，或写 depthOffscreen 时
	// 该 RT 自己的 extent）——**既有 pass 逐位不变**。
	// 用途：阴影图集的 4 个分块（各一级一个 pass）同临一张图、各只渲染自己那一块
	// 子矩形——每个 pass 一张图 = 4 张独立图 + 4 套附件/堆槽/绑定（立项时 forward/deferred
	// 两路还要 ×2 = 8 个端；forward 已随刀②.2 删除，图集决策不受影响）。子矩形同时是
	// **renderArea**（限定 clear 与渲染区）。
	std::array<uint32_t, 4> viewport{0u, 0u, 0u, 0u};  // {x, y, w, h}；w == 0 = 跟随渲染区域
	// compute 声明块（仅 kind == compute 消费；其余档恒默认值 = 无人读它）。
	RgComputeDesc compute;
	std::vector<RgPassAttachment> outputs;
	std::vector<RgPassAttachment> inputs;
};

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
 * 渲染意图的完整声明：attachments 下标 = 编译产物中的 slot；passes 线性序 = 执行序
 *（骨架版不做拓扑排序/死 pass 消除，脚本序即 GPU 序）。
 */
export struct RgGraphDesc {
	std::vector<RgAttachmentDesc> attachments;
	std::vector<RgPassDesc> passes;
};

export using RgAttachmentSlot = uint32_t;
export constexpr RgAttachmentSlot kRgNoAttachment = 0xFFFFFFFFu;

/**
 * 编译后的附件记录（slot = 向量下标）：kind/format 透传声明，aspect 按 kind
 * 推导（depth/depthOffscreen → eDepth，其余 → eColor）；frameStartDiscard 定帧首写
 * 是否走"内容丢弃"规则（swapchain/depth/depthOffscreen = true；offscreen = false 需
 * 跨帧追踪布局）。
 */
export struct RgCompiledAttachment {
	std::string name;
	RgAttachmentKind kind = RgAttachmentKind::swapchain;
	std::string format = "inherit";
	// 独立 RT 尺寸透传（0 = 跟随 swapchain）：执行器装配 RT 时消费（批 11.2 阴影图）。
	// 非图属 RT 恒 {0,0}（registerAttachment 已校验）。
	std::array<uint32_t, 2> extent{0u, 0u};
	// 跟随缩放档透传（批 15.3 子步 B；0 = 跟随）：执行器装配 RT（scaleRtExtent）与
	// renderRectFor（渲染区域随缩放后 extent）消费。非图属 RT 恒 0（registerAttachment 已校验）。
	float extentScale = 0.0f;
	vk::ImageAspectFlags aspect = {};
	// 帧首写是否走"内容丢弃"规则（swapchain/depth/depthOffscreen = true；offscreen = false
	// 需追踪布局。depthOffscreen 归"丢弃"档：阴影图每帧整幅 clear，无跨帧内容依赖）
	bool frameStartDiscard = false;
	// 跨帧历史附件（透传 RgAttachmentDesc::history；true ⟺ kind==offscreen）。
	// 消费方 = planBarrier（帧首 barrier src 提档）+ 执行器 RT 装配（历史图不得 discard）。
	bool history = false;
	// compute 的 storage image 输出（透传 RgAttachmentDesc::storageImage；仅 offscreen）。
	// 消费方 = 执行器 RT 装配（`ensureOffscreenAttachments` 走带 STORAGE 的规格）。
	bool storageImage = false;
};

/**
 * 录制期一条 attachment 布局转换（执行器物化为 ImageMemoryBarrier2，
 * image/view/oldLayout 由执行器按 slot 解析——编译器只产语义计划）。
 * oldLayout 来源：oldLayoutDiscard = true → eUndefined（帧首丢弃）；
 * false → 执行器追踪布局（帧首 = 上帧末；帧内 = 本帧上一条针对同
 * attachment 的计划的 newLayout）。srcStage/srcAccess = 上次 usage 的
 * stage/access（帧首 = TopOfPipe/eNone）。
 */
export struct RgBarrierPlan {
	RgAttachmentSlot attachment = kRgNoAttachment;
	vk::ImageAspectFlags aspect = {};
	// oldLayout 来源：true = eUndefined（帧首丢弃）；false = 执行器追踪布局
	// （帧首 = 上帧末；帧内 = 本帧上一条针对同 attachment 的计划的 newLayout）
	bool oldLayoutDiscard = false;
	vk::ImageLayout newLayout = vk::ImageLayout::eUndefined;
	vk::PipelineStageFlags2 srcStage = {};
	vk::PipelineStageFlags2 dstStage = {};
	vk::AccessFlags2 srcAccess = {};
	vk::AccessFlags2 dstAccess = {};
};

/** 一个渲染附件在 beginRendering 中的条目（layout/loadOp/storeOp/clear 已定）。 */
export struct RgAttachmentPlan {
	RgAttachmentSlot slot = kRgNoAttachment;
	vk::ImageLayout layout = vk::ImageLayout::eUndefined;
	vk::AttachmentLoadOp loadOp = vk::AttachmentLoadOp::eClear;
	vk::AttachmentStoreOp storeOp = vk::AttachmentStoreOp::eStore;
	vk::ClearValue clearValue{};
};

/**
 * 编译后的 pass 计划：barriers = 本 pass 前发射的布局转换（单 DependencyInfo 批量）；
 * colors 顺序 = 声明 outputs 中 colorWrite 序 = color index；depth = 至多一个
 * depthWrite 条目；blitSource/blitTarget = blit pass 的 transferRead/transferWrite
 * 两端（仅 kind=blit 有值；**storageImageWrite 不进 blitTarget**——compute 不调
 * beginRendering，它的输出只产 barrier，见 planBeginRenderingEntry）；
 * computeWorkgroup/computeSizeSource = compute pass 的 dispatch 参数（仅 kind=compute
 * 非零，其余档 = 默认值）。
 */
export struct RgPassPlan {
	std::string name;
	RgPassKind kind = RgPassKind::drawMesh;
	std::string state;
	std::string drawSource;
	std::vector<RgBarrierPlan> barriers;  // 本 pass 前发射（单 DependencyInfo 批量）
	std::array<uint32_t, 4> viewport{0u, 0u, 0u, 0u};  // 见 RgPassDesc::viewport（{0,0,0,0} = 跟随渲染区域）
	std::vector<RgAttachmentPlan> colors;  // 顺序 = Lua outputs 中 colorWrite 序 = color index
	std::optional<RgAttachmentPlan> depth;
	std::optional<RgAttachmentSlot> blitSource;
	std::optional<RgAttachmentSlot> blitTarget;
	// compute 档透传（渲染图 compute pass 档第一刀）：workgroup = RgComputeDesc::workgroup
	// 原样；sizeSource = sizeFrom 解析出的 slot（执行器按它现取 extent，图不猜尺寸）。
	// 非 compute pass 恒 {0,0,0} / kRgNoAttachment（判据 = 出厂图逐位不变 + 单测）。
	std::array<uint32_t, 3> computeWorkgroup{0u, 0u, 0u};
	RgAttachmentSlot computeSizeSource = kRgNoAttachment;
};

/**
 * 编译产物（compileRenderGraph 输出，Renderer 录制期消费）：
 * attachments（slot 表）+ passes（执行序）+ 帧末 present 转换 + submit wait stage。
 * - presentTransition：帧末 swapchain → PresentSrcKHR（无 swapchain 写入的图 =
 *   nullopt，执行器跳过；present 语义本身仍归执行器）；
 * - swapchainWaitStage：submit 的 imageAvailable wait stage = swapchain 附件在
 *   命令流中首次实际使用的 dstStage（编译期派生；现单段直渲 =
 *   ColorAttachmentOutput、自定义 blit 上屏图 = Transfer，与旧手工分支逐位一致）；
 * - warnings：非致命提示（如 attachment 从未被任何 pass 引用）。
 */
export struct CompiledRenderGraph {
	std::vector<RgCompiledAttachment> attachments;
	std::vector<RgPassPlan> passes;
	// 帧末 swapchain → PresentSrcKHR（无 swapchain 写入的图 = nullopt，
	// 执行器跳过 ⑫；present 语义本身仍归执行器）
	std::optional<RgBarrierPlan> presentTransition;
	// submit 的 imageAvailable wait stage = swapchain 附件在命令流中首次实际使用
	// 的 dstStage（编译期派生；现单段直渲 = ColorAttachmentOutput、自定义 blit
	// 上屏图 = Transfer，与旧手工分支逐位一致）
	vk::PipelineStageFlags2 swapchainWaitStage = vk::PipelineStageFlagBits2::eTopOfPipe;
	std::vector<std::string> warnings;
};

/**
 * **图事实层**判据：编译图里是否有 deferred 光照 pass（`kind == drawLight` 且
 * `state == kDeferredLightState`）。
 *
 * 它与已删除的配置层 `RgGraphVariant::deferred` **从来是两件事**（2026-10-02 收口：此前
 * IZB 与 EVSSM 各写一份逐字相同的 `any_of` 现推）：消费方要的是"有没有人在跑 deferred
 * 光照 / 有没有 G-buffer 可消费"，不是"配置里 variant 写了什么"——自定义 Lua 图可以在
 * 内建 deferred 之外手写（或不写）light pass。原「两个真相源的分歧交给 gate_lint 交叉
 * 校验」随 variant 枚举删除（2026-10-18 刀②.1，docs/archive/图变体收敛_plan.md §4/§6.1-2：
 * 没有消费者的真相源）——**图事实自此是这一判据的唯一来源**。
 * @param passes 编译图 pass 序列（`CompiledRenderGraph::passes`）
 * @return true = 图里有 deferred 光照 pass
 */
export bool graphHasDeferredLight(std::span<const RgPassPlan> passes);

// ── 图事实查询面（债-129 S1a）──────────────────────────────────────────────────
// 「图里有没有 X」「X 的槽位是几」由本面**唯一**提供：配置层 / 装配层 / 工具层是消费者，
// 不是申报点（裁决句 → `docs/archive/配置正交性_plan.md` §5.2）。此前 6 处消费者各写一份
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
 * FSR 色输入的角色解析结果（L2）。
 * @see graphFsrColorInput
 */
export struct RgFsrColorInput {
	RgAttachmentSlot slot = kRgNoAttachment;
	/// 选中的是 `taa_out` ⟹ 该图内容位移为 0（TAA 自己 un-jitter 过），FSR 的
	/// `jitterOffset` **必须取 0**，否则 FSR 再 un-jitter 一次 = 只糊不报错。
	/// 这条不变量此前只活在 `Renderer::initFsr` 的分支注释里。
	bool baseSpace = false;
};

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
 * FSR 三个输入附件的解析结果（L2）——「FSR 接得起来」里**纯图事实**的那一半。
 *
 * 🔴 `complete()` 是装配层 `computeFsrUsable` 与 `Renderer::initFsr` **唯一共享的判据**：
 * 收口前两处各写一份条件集（4 条 vs 3 条，且色输入那半漏了 `ao_applied` 档），
 * 漂移的代价按原注释是「垃圾画面且不指名」。现在共享的不是函数名而是**判据本体**。
 *
 * 🔴 不含设备能力（`shaderFloat16`）与「velocity 装饰是否落图」：前者是设备事实（GateEnv
 * 那一档），后者在 S1b 之前只有装饰器知道（**附件在图里 ≠ 有人在写它**）。本面只回答
 * 「图长什么样」。
 *
 * @see graphFsrInputs
 */
export struct RgFsrInputs {
	std::optional<RgFsrColorInput> color;      ///< 色输入（优先级链结果，含基空间判定）
	std::optional<RgAttachmentSlot> velocity;  ///< 逐像素速度场（`kVelocityName`）
	std::optional<RgAttachmentSlot> depth;     ///< 深度（按名查，`kDepthName`）
	/** @return true = 三个输入都在图里 */
	bool complete() const {
		return color.has_value() && velocity.has_value() && depth.has_value();
	}
};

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
 * @param desc 渲染意图声明
 * @return 编译产物；校验失败返回 Error
 */
export [[nodiscard]] std::expected<CompiledRenderGraph, Error> compileRenderGraph(const RgGraphDesc& desc);

/** 缺省图 = forward HDR 链（defaultRenderGraph / defaultRenderGraphDesc）已删
 *  （2026-10-18 图变体收敛刀②.2，`docs/archive/图变体收敛_plan.md` §5：选路只剩「文件有
 *  attachments/passes = 自定义图，否则 = 内建 deferred」，forward 图在生产侧不可达后
 *  连本体一起删除；原 5-pass 图声明见本文件的 2026-10-18 之前版本，git history 可查）。
 */

/**
 * offscreen 图变体已删（2026-10-18 刀①，`docs/archive/图变体收敛_plan.md` §0/§2：三段渲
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
 * （state="highlight"、drawSource="opaque" —— 执行器以克隆管线重放并**按材质过滤**
 * opaque 段，只画选中材质的 draw，见 vkrenderer）。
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
 * 它是 main_impl 那条调用序不变量（`ssr → velocity → taa → ao_apply`）的**结构性**护栏。
 * 为什么调用序会决定图形态：链上装饰器都锚同一个 `swapchainColorConsumerIndex`（= tonemap）
 * 并用 `desc.passes.insert(begin() + consumerIdx, …)` 插入 ⟹ **锚点是对"当前 desc"求值的**，
 * 先装饰的那个把 tonemap 顶后一格，后装饰的就落在更靠后的一格。把 velocity 挪到 ao_apply
 * 之后（`aa="fsr"` 同时开这两者）：ao_apply 先插到 tonemap 前，velocity 再插到（已后移的）
 * tonemap 前 ⟹ velocity 夹在 ao_apply 与 tonemap 之间、**吃不到时域滤波**——而图 compile
 * 照样过、无 hazard、无 warning、**画面静默错**（§项目哲学 4：这正是"让错的东西编不过"要管的
 * 那一类）。变异红线 A 实测：挪错 ⟹ 启动被拒且消息点名本判据。
 *
 * 🔴 **只要链上每个成员在"那两个已在图里"时都拒绝，"taa / ao_apply 最后"就是涌现性质**——
 * 不需要给它们自己加判据（它们本来就该在最后，问它们"是不是太晚"没有意义）。
 *
 * 🔴 **单一来源**：`decorateSsrPass`（原跳过条件 1 = 判据本体的出处）与 `decorateVelocityPass`
 * 同吃本函数。两份同构循环 = 两个真相源，是本债反复登记的反模式，**不许复制**。
 * 护栏 = source_checks 的 `decoration_order_predicate_checks`：凡定义体调用
 * `swapchainColorConsumerIndex` 的装饰器必须调用本判据，**豁免名单由本函数体里的
 * `kXxxPassName` 推出**（不在任何地方抄那份名单）。
 *
 * ⚠ 与 `decorateAoApplyPass` 的「taa 在图里就跳过」**语义不同**：那条是**互斥**（AO 施加点
 * 只能有一个），本判据是**时序**（SSR / velocity 与 TAA 串联而非互斥）。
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
 * `docs/archive/taa_plan.md` §7 第 4 条。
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
 * 装饰器那条纪律，只是 velocity 靠"不采色"天然免疫，本 pass 采色、免疫不了）。
 *
 * @param desc 图声明（原地修改）
 * @return true = 已装饰；false = 上面那条互斥命中，或找不到锚点（两种都不动图）。
 *         🔴 缺 `ao` 附件**不在**其列 —— 见上面的换契约说明，照插后由 compile 硬拒。
 */
export bool decorateAoApplyPass(RgGraphDesc& desc);

/**
 * `ao.mode = "rtao"`（ray-traced AO 通道）的图装饰：把**既有的** `ao` pass 换成 rtao 通道。
 * 做三件事：① pass 的 `name` 与 `state` 一起改成 `"rtao"`；② 给它追加一条 `gbuffer_normal`
 * 的 sampleRead 输入；③ 幂等（已经是 rtao 通道就返回 true）。
 * **不新增 pass、不动出口附件规格与附件名（仍 `kAoName`）、不动消费者。**
 *
 * ## 为什么改的是 pass **身份**，而不是「同一条 pass 换烘一份 SPV」（2026-11-06 换轨）
 *
 * 上一刀的做法是后者（`ao` pass 的 frag 变体，门 `rtao.enabled`），实测出债-184：两条通道的
 * **施加点本来就不同**（SSAO 乘 IBL 漫反射、RTAO 乘 GI 间接漫反射），共用一枚 pass 身份 ⟹
 * 装配层看不出「现在跑的是哪条」，配置面（`ao.in_lighting` × `rtao.enabled`）能写出四种组合、
 * 其中两种静默无效。改成一枚枚举 + 一枚 state 之后：pass 身份、管线条目、SPV、施加点四者
 * **同生同死**，「哪条通道在跑」在执行器按 state 查条目那一步写死（查不到 = Renderer 构造期
 * throw 点名 state，那条核对是既有机制）。完整理由 → `pass_vocabulary::kRtaoState`。
 *
 * ## 为什么必须有 gbuffer_normal 那条边（而不是"shader 采得到就行"）
 *
 * `ao` pass 原先只声明 `depth` 一个输入，`rtao.frag` 要多读一张 `gbuffer_normal`（oct 法线，
 * 走 `scene.slang::octDecode` 单一来源）。而 pass 序是 `geometry → ao → light`：geometry 把
 * gbuffer_normal 写在 COLOR_ATTACHMENT_OPTIMAL 里，转到 SHADER_READ_ONLY 的那条 barrier 今天
 * 由 **light** 的 sampleRead 声明生成。`ao` 排在 light **之前** ⟹ 不追加这条边，RTAO 采到的
 * 就是一张从未转布局的图（VVL 报布局不符）。同 `decorateShadowPass` 那条纪律：
 * 「不接编译器就不会为它生成布局转换」。
 *
 * ## ssao 档 = 不调用 = 图逐位不变
 *
 * 与 ssr / taa / velocity / ao_apply / rtgi_trace 同一条结构性旁路纪律：不选 rtao 档就连这条
 * 输入都不存在（四枚截图锚的前提）。追加的输入排在 `inputs` **末尾**——`sampledColorName` 取的
 * 是「首个 sampleRead **色**附件」，而本装饰追加的正是色附件，插首位会让下游 taa / ao_apply
 * 装饰认错场景色（ssr 那条「色恒排首位」纪律的反面）。
 *
 * ## 两条判据（任一不过返回 false，图不动；调用方 `decorateRtaoOrThrow` 抛并拒启动）
 *  1. 图里没有 `state == "ao"` 的 pass —— 自定义图没写 AO pass，rtao 通道没有可改的对象；
 *  2. 图里没有 `kGBufferNormalName` 附件 —— 这张图不是 deferred 图（RTAO 与 SSR / 实时 GI
 *     同一条 deferred-only 边界）。**这条 compile 不替你拒**：gbuffer_normal 在自定义图里
 *     可以合法缺席，而缺席时本装饰若照加，报的是「引用不存在的附件」而不是「这张图没 G-buffer」。
 *
 * @param desc 图声明（原地修改）
 * @return true = rtao 通道已在位（本次装饰或先前已装饰）；false = 两条判据之一未过，图未修改
 */
export bool applyRtaoChannel(RgGraphDesc& desc);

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
 *     🔴 判据本体自债-129 S3 起住在 `graphDecoratedTooLate`（导出谓词，**与 velocity 装饰器
 *     共用这一份**；本装饰原跳过条件 1 的那个循环就是它的出处，抽出去是纯抽取）。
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
 * `decorateSsrPass` / `decorateTaaPass` / velocity / ao_apply 四个装饰器锚的是「写 swapchain 且
 * sampleRead 色附件」的 pass（= tonemap），因为它们要接进**成片消费者链**。本 pass 不在那条链上：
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
 *               `decorateRtgiTraceOrThrow`，本函数不重复判，但结构上也不依赖它没漏判。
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
 *        蕴含判据（`restir_spatial` 而 `restir` 关 = 拒启动）在 `decorateRtgiTraceOrThrow`。
 * @param nrdShape 门 `rtgi.nrd_shape`（**NRD 形状去噪尾**：两条恒等 pass 夹住 à-trous 三轮）。
 *        🔴 同样只在 `restir` 为真时被读（本门蕴含 `restir`，判点在 `decorateRtgiTraceOrThrow`；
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
 * @param wetSpecFilter P4a 能力组（`rtgi.denoise.wet_spec_filter`）的原始配置位。与
 *        `nrdSplitTail` 在函数入口折成 `splitTailArm && wetSpecFilter`；只在分通道档那一支
 *        被读（能力组读的是 `_spec` 那一路的输出，那条链只在分通道档存在）。
 */
export bool decorateRtgiTracePass(RgGraphDesc& desc, bool skyNee, bool restir, bool spatial,
	bool nrdShape, bool nrdSplitTail = false, bool wetSpecFilter = false);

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

/**
 * DDGI（docs/ddgi_plan.md §4，M1-B）的图装饰：5 附件 + 3 条 compute pass + 2 条帧末提交 blit，
 * 外加给 light / transparent **追加**两条 sampleRead（辐照度图集 + 距离图集）。
 *
 * ## 为什么这是一条缝（拆的判据 = 职责边界，不是文件余量）
 *
 * `render_graph:decorate_rtgi` 住的是**屏幕空间**实时链：每条 pass 都锚 depth/gbuffer_normal，
 * 位置契约是「geometry 之后、light 之前」，历史是逐像素的重投影。本分区住的是**世界空间**链：
 * 三条 pass 一条都不读 G-buffer（探针摆在哪由 `rtgi.grid` 决定，与屏幕无关），附件尺寸与窗口
 * 分辨率**无关**（固定 extent），历史是逐 texel 的 hysteresis。两者的失效形态也不同轴：
 * 实时链错 = 重投影/遮挡判据错（拖影、鬼影）；DDGI 错 = 探针定位或图集铺法错（GI 整体平移、
 * 相邻探针互相污染）。共用一个装饰器会让两套位置契约挤进一个函数体，而它们唯一的共同点
 * 只是「都插在 light 之前」。先例 = `:decorate` / `:decorate_rtgi` / `:decorate_helpers` 那次拆分。
 *
 * ## 位置 = light 之前（与实时链同一相位，但理由不同）
 *
 * 实时链必须在 geometry 之后是因为 trace 要读 G-buffer；DDGI **不依赖屏幕空间**，它只需要
 * 在 light 之前写完图集。放在 light 之前 = 布局链「blend 写(eGeneral) → light 读(SRO)」成立，
 * 这是它唯一的位置契约。
 *
 * ## 跳过条件（两条，逐字同 `decorateRtgiTracePass`，理由也逐字同）
 *  1. 图里没有 deferred 光照 pass（锚点未命中）；
 *  2. `kGBufferAttachments` 契约表不齐（deferred-only 边界）。
 *
 * @param desc   图声明（原地修改）
 * @param volume 体积描述（`makeDdgiVolumeDesc` 的产物，五张图的 extent 全部由它派生——
 *               装饰器**不自己算第二份尺寸**，AGENTS 哲学第 1 条）
 * @return true = 已装饰；false = 两条判据之一未过（图不变）
 */
export bool decorateDdgiPasses(RgGraphDesc& desc, const DdgiVolumeDesc& volume);

/**
 * Phase 14 批 14.4 速度场装饰（契约见本函数实现段头）：加 `velocity` 附件 + 一个
 * 全屏 `state="velocity"` pass（读 depth，写速度场），插在**第一个消费者之前**：
 *  · 图里没有 `rtgi_nrd_pack` 时 = 「写 swapchain 且采色」的 pass（两条路线都是 tonemap）；
 *  · 图里有 `rtgi_nrd_pack` 时 = pack **之前**（NRD 的 IN_MV 必须读本帧速度场，见实现段头
 *    那条「插入点」注释）。
 *
 * 与 `decorateTaaPass` 的次序契约：本装饰**先于** TAA 调（TAA 保持「必须最后」的既有
 * 纪律）。无 NRD 尾时落点顺序 = `[velocity, taa, tonemap]`——两者都只 sampleRead depth，
 * 彼此无依赖，而 TAA 的锚点搜索是**现搜**的（不缓存下标），故 velocity 先插不会让 TAA
 * 认错消费者。
 *
 * **跳过条件（两条，任一命中即不插、返回 false，图不变）**：
 *  1. 🔴 **装饰太晚**（债-129 S3 新增）= 图里已有 `taa` / `ao_apply` pass ⟹ 上面那条次序契约
 *     被 main_impl 的调用序挪错。判据与 `decorateSsrPass` 跳过条件 1 **同一份实现**
 *     （`graphDecoratedTooLate`，单一来源）。没有它时挪错的症状是「velocity 夹在 taa /
 *     ao_apply 与 tonemap 之间、吃不到时域滤波」= 图自洽、compile 过、无 hazard、无 warning、
 *     **画面静默错**；有了它症状变成「拒启动」。正确调用序下**永不触发** ⟹ 出厂形态逐位不变。
 *     ⚠ **两半可达性不同**：`velocityField` 自 `rtgi.nrd_shape` 起有两个来源（`aa="fsr"` 或
 *     `rtgi.enabled && rtgi.nrd_shape`）⟹ velocity 与 taa **可以**同时出现在图里
 *     （`aa="taa"` + `rtgi.nrd_shape`）；ao_apply 那一半（`aa="fsr"` 同时开两者）也仍可达。
 *  2. 找不到「写 swapchain 且 sampleRead 色附件」的 pass（自定义 blit 上屏图用 blit 上屏，
 *     `transferRead ≠ sampleRead`）——与 taa / ssr / ao_apply 同一锚点判据。
 *
 * @param desc 图声明（原地修改）
 * @return true = 已装饰；false = 按上面两条跳过（图不变）。
 *         🔴 债-129 S3-A：原第二条「借不到可 store 的 depth ⟹ 返回 false」**已删** —— 借不到时
 *         引用规范名 `kDepthName` 照插，交 `compileRenderGraph` 硬拒（`references unknown
 *         attachment 'depth'` / `reads 'depth' before any write in the frame`）。理由同
 *         `decorateAoApplyPass` 那条换契约说明，不重述。
 */
export bool decorateVelocityPass(RgGraphDesc& desc);

/**
 * 债-178 **接触阴影**图装饰（契约见实现段头 `render_graph_decorate.cppm`）：
 * 加一张 `contact_shadow` 附件（r8_unorm）+ 一条全屏 `state="contact_shadow"` pass
 * （读 `gbuffer_position` + `gbuffer_normal`，`wantsDepthInput` 为真时再读 depth，写可见度），
 * 插在 deferred **光照 pass 之前**，并给那条 light pass 的 inputs **末尾**追加一条
 * `contact_shadow` 的 sampleRead。
 *
 * 与 `decorateRtgiTracePass` 同一条**锚点**（light 之前，不是成片消费者链之前）：
 * 本 pass 的产物只被 light 消费，而 light 的输入必须在 light 之前写好。
 *
 * **跳过条件（两条，任一命中即不改图、返回 false）**：
 *  1. 图里没有 `kind=drawLight` 且 `state="light"` 的 pass（锚点未命中 = 这张图没有 deferred
 *     光照，本装饰无处可插，也没有消费者）；
 *  2. `kGBufferAttachments` 契约表不齐（deferred-only 边界，判据与 `decorateSsrPass` /
 *     `decorateRtgiTracePass` 逐字同一条）。
 *
 * 另有一条**幂等**早退（返回 **true**，不是跳过）：图里已有名为 `contact_shadow` 的 pass
 * ⟹ 已装饰。它必须返回 true：返回 false 会让调用方把「已经接好」读成「图不支持」而拒启动
 * （逐字同 `applyRtaoChannel` 那条）。
 *
 * 🔴 与链上四个装饰器（taa / velocity / ao_apply / ssr）**无次序契约**：那四个锚的是 tonemap
 * 且**现搜**下标，本装饰锚的是 light，两个插入点之间隔着 geometry / ao 两条 pass，
 * 先插后插都不改变那四个的搜索结果。
 *
 * @param desc 图声明（原地修改）
 * @param wantsDepthInput 本档要不要 depth 那条 sampleRead：**屏幕空间档（`"ss"`）= true**，
 *        光追档（`"rt"`）= false。判据 = SPV 到底采不采深度：ss 档少了这条声明 = 采一张从未被
 *        转到 SHADER_READ_ONLY 的图（VVL 报布局不符）；rt 档多这条 = 白搭一趟 barrier，
 *        且把「这条 pass 不读深度」这个形态事实从图上抹掉。🔴 调用方必须让它与
 *        `addContactShadowEntry` 选的是**同一个档**（两处不同源 = 静默的布局不符）。
 * @return true = 已装饰；false = 按上面两条跳过（图不变）
 */
export bool decorateContactShadowPass(RgGraphDesc& desc, bool wantsDepthInput);

/**
 * 前向点光硬阴影图装饰（契约见实现段头 `render_graph_decorate.cppm`）：加一张 `point_shadow`
 * 附件（rgba8_unorm，四通道 = 前向灯槽）+ 一条全屏 `state="point_shadow"` pass（读
 * `gbuffer_position` + `gbuffer_normal`，写逐灯可见度），插在 deferred 光照 pass 之前，并给
 * 那条 light pass 的 inputs **末尾**追加一条 `point_shadow` 的 sampleRead（binding 19）。
 *
 * 形状与锚点逐字同 `decorateContactShadowPass`（同 velocity 的"一附件 + 一全屏 pass，纯增量"
 * 三件套，锚 light 而非成片消费者），只是**不写/读 depth**（本 pass 只 Load G-buffer + 追 TLAS），
 * 故没有 `wantsDepthInput` 参数。两条装饰互不冲突：各自现搜 `state=="light"` 下标、各自插在它
 * 之前，先插后插都不改变对方的搜索结果。
 *
 * 跳过条件（两条，任一命中即不改图、返回 false）：① 图里没有 `kind=drawLight && state=="light"`；
 * ② `kGBufferAttachments` 契约表不齐。幂等早退（返回 **true**）：图里已有名为 `point_shadow`
 * 的 pass。门关 = 本函数根本不被调用 = 图里没有这条 pass/附件（结构性逐位不变）。
 * @return true = 已装饰（含幂等）；false = 按上面两条跳过
 */
export bool decoratePointShadowPass(RgGraphDesc& desc);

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
 * 一张 RTGI **storage-image 附件**的两个堆槽 + 当前 generation（一次 ensure 的完整结果）。
 *
 * ## 为什么是一个句柄而不是「返回采样槽、调用方自己再查 storage」
 *
 * 链上每张 compute 输出都有两个 view（写用 `eGeneral` 的 STORAGE_IMAGE、读用 SRO 的
 * SAMPLED_IMAGE），它们由同一条 `RtAttachmentSpec` 一起分配、跨 resize 一起复用。旧形态是
 * `ensure*Slot()` 返回采样槽、节点体再调 `rtCache.storageSlot(name)` 取第二枚——**两次独立
 * 查询**意味着两个独立的失败分支（"没有采样描述符" / "没有 STORAGE_IMAGE 槽"），而它们其实
 * 是同一条规格的两种后果。句柄把「一次 ensure、两个槽、一个 generation」收成一次返回：
 * 调用方拿到的要么是完整的可写+可读目标，要么是一条点名失败（Demeter：不再穿过缓存自己拼）。
 *
 * `generation` = ensure 那一刻的图代号（`RenderTargetCache` 在 extent/format 漂移时就地换图并
 * +1）。跨帧消费者（temporal）拿它判"历史图有没有被重建"；链内纯逐帧节点不读它。
 */
export struct RtgiStorageTarget {
	uint32_t sampled = 0;     ///< SAMPLED_IMAGE heap 槽（SRO 读）
	uint32_t storage = 0;     ///< STORAGE_IMAGE heap 槽（eGeneral 写）
	uint64_t generation = 0;  ///< ensure 时刻的图代号（跨帧历史判据；纯逐帧节点不读）
};

/**
 * 一张 RTGI **跨帧历史附件**（`rtgi_hist` / `rtgi_hist2`）的采样槽 + generation。
 *
 * 历史图**没有 storage view**：写者是帧末 blit（transfer），不是 compute。所以它不是
 * `RtgiStorageTarget` 的退化实例，而是另一条契约（少一个槽、多一个"当前代号"的用途）。
 * 与 `RtgiStorageTarget` 同一条 Demeter 理由：调用方不再 `ensure` → `heapSlot` → `find`
 * 三次穿缓存。
 */
export struct RtgiHistoryTarget {
	uint32_t sampled = 0;     ///< SAMPLED_IMAGE heap 槽（SRO 读）
	uint64_t generation = 0;  ///< ensure 时刻的图代号（跨帧历史判据）
};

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

// ── DDGI（M1-B）的 RT 装配 ────────────────────────────────────────────────────────────────
//
// 三条与 `rtgi_*` 那族的**唯一**结构差别：extent 是**独立**的（由 `DdgiVolumeDesc` 派生），
// 不跟随渲染网格 ⟹ 这些函数**不**收 renderExtent，收的是各图自己的 extent。
// 规格本身复用 `rtgiStorageSpec`（aspect eColor + storageImage + 一个全图 SAMPLED_IMAGE 项），
// 因为「compute 写的图」这条规格与图的尺寸来源无关——两处各写一份规格才是漂移的入口。

/**
 * DDGI 三张可写图（ray_data / irradiance / distance）的采样 + storage 槽。
 * `enabled = false` 时退 1×1 占位（binding 53/54 恒声明 ⟹ 恒要合法描述符；
 * 逐字同 `ensureRtgiDiffuseFullSlot` 的关档分支，那条纪律的实测出处在它文件头）。
 * @param fallbackName 门关档的 1×1 占位图名（门开档不读这个参数）
 */
export std::expected<RtgiStorageTarget, Error> ensureDdgiStorageSlot(
	RenderTargetCache& rtCache, std::string_view name, std::string_view fallbackName,
	vk::Extent2D extent, std::string_view format, bool enabled);

/**
 * DDGI 的两条历史附件（`ddgi_irradiance_hist` / `ddgi_distance_hist`）：采样槽 + generation。
 * 规格 = 默认 sampled 档（无 storage，写者是帧末 commit blit），逐字同 `ensureRtgiHistoryTarget`；
 * 独立成一条只因为 extent 的来源不同（体积派生，不是渲染网格派生）。
 */
export std::expected<RtgiHistoryTarget, Error> ensureDdgiHistorySlot(
	RenderTargetCache& rtCache, std::string_view name, vk::Extent2D extent,
	std::string_view format);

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
