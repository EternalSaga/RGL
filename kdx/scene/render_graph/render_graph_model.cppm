export module render_graph:model;

import kdxstd;
import kdxvk;
import pass_vocabulary;  // 下面 kRtgiAtrousStages 的 static_assert（state 名必须已登记词表）
import :contracts;       // kRestir* / kRtgi* 那族附件名常量（本分区的接线表只吃名字）

// 渲染图的**类型模型分区**（:model）——2026-12-08 自 render_graph.cppm 拆出（长程计划 §4 P1-b /
// §7 T2）。**纯搬移**：类型定义、字段序、默认值、inline 函数体、static_assert 与全部注释逐字
// 不动，零行为改动；无损证明 = 非注释非空行多重集差 0（跑法见下「搬移无损」）。
//
// ## 缝 = 职责边界：图的**声明形状**（名词）vs 主接口的**编译与生命周期入口**（动词）
//
// 本分区只装三组东西：① 附件 / pass / compute / 整图 / 编译产物 / 计划这几组类型与其 enum；
// ② 只由这些类型和 :contracts 里的名字常量算出来的 constexpr 纯函数（extent 缩放、dispatch
// 组数、按门选接线表、按档取附件名）；③ 这三组类型的**字段访问器** `visitXxxFields`
//（P1-c 单源化的落点：桥 / 编辑器摘要 / 两份测试 helper 共用的那份字段清单，理由见下面的段头）。它们的失效形态只有一种：**字段/名字本身错了**（编译期
// 或被接线表锚点抓到）。主接口留下的是动词——`compileRenderGraph`、图事实查询声明、buffer
// 按名注册表、装饰器声明、`renderGraphSelfCheck`、rtslot `ensure*`——失效形态是「布局链推错 /
// barrier 计划错 / 校验放过坏输入 / 堆槽号漂」，与「形状写错」不同轴（分轴的写法同 :contracts
// 的头注释）。这条缝早就写在两个文件的措辞里：`RgGraphDesc` 那族叫**声明/意图**，编译器那族叫
// **校验 + 推导 + 计划生成**；本刀只是把那条已经存在的措辞分家从函数级抬到文件级。
//
// ## 为什么是**接口分区 + 主接口 export import**（与 :usage/:compute 的差别）
//
// 这些类型**本来就是 render_graph 的公开 API**（装配层 / 节点体 / 执行器 / 编辑器 / 测试全经
// `import render_graph` 拿它们）⟹ 主接口 `export import :model;` 把名字重新导出，消费方零改动。
// 先例 = `:contracts`（同款「公开面名字住分区、主接口转出口」），再往前 = rtgi_bake:mask。
//
// 🔴 本分区**不许 `import render_graph;`**：主接口 `export import :model;` ⟹ 分区反过来 import
// 主接口就是环（:contracts 头注释里那条断环方式）。本分区能吃下这条约束不是运气：模型类型
// 零调用主接口的东西（不吃 compileRenderGraph、不吃 buffer 注册表、不吃装饰器声明），唯一的
// 跨分区依赖是 :contracts 的名字常量与 pass_vocabulary 的词表谓词。
//
// ⚠ 主接口**刻意留下**三组吃这些类型的东西，不要顺手搬进来：① 编辑/配方词表
// （`RgStoreOpPatch` / `RgPassDeclaration` / `RgHighlightPlan`）——它们是「改图」的动词
// 宾语，归宿按长程计划 P1-b/T3 的 `:edit` 裁决，
// 现在搬进 `:model` 只是换个文件放；② 全部**函数声明**（格式词表、buffer 注册表、图事实谓词、
// 装饰器、`ensure*`）——搬声明进接口分区 = 公开面换个地方长；③ `shadowAtlasColumns` /
// `shadowTileSize` / `shadowTile` 这三枚 shadow 分块 inline 函数（长程计划 §4 P1-b 把它们列为
// `:model` 候选，本刀按派工清单**没搬**，读数与理由见交付报告）。
//
// ## 搬移无损怎么证的
//
// `python3 /tmp/opencode/model_split/split.py` 打印「只在搬移前 / 只在搬移后」两个多重集差；
// 搬走的块由行号切片直接落盘（不经人手重打），主接口只做「删块 + 加一行 `export import`」。

namespace Knodax {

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
	//   ③ **barrier 默认仍由模块发**（plan-only 红线，同文 §5.2）：模块走 `offgraph_sync`
	//      的边名发 barrier。例外（P3b-BUF 第一刀）= 锚点只有图知道的边（如 copy→首个图内
	//      读者）：图产 `RgBufferBarrierPlan`，执行器按句柄注册表物化发射。
	// 🔴 批次 B2-4③′（D5 动态图第一刀）起图是**脏驱动派生件**，本档随两条新契约走：
	//   ④ 注册表**同名替换 = 尺寸漂移的正常路径**（不是冲突）：资源模块在 extent 漂移处
	//      重注册新字节，图在下个安全点重编译吃到它；注册字节必须 **>0**（拒绝面，
	//      `render_graph_impl.cppm`），0 字节 = 资源还没建就来声明附件，编译期即拒。
	//   ⑤ 附件**只准追加在 `RgGraphDesc::attachments` 末尾**（执行器侧 FrameCapturer /
	//      PickingService 构造期缓存既有 slot）；重编译后旧名 slot 不变由
	//      `Renderer::recompileGraphIfNeeded` 机器核对。
	buffer,
	// 图属**加速结构**（长程计划 §P3a1；第一个名字 = `scene_tlas`）。与 buffer 档同族但更薄：
	//   ① **非 image**：不进布局链 / beginRendering，没有 extent / format / aspect / clear
	//      （`aspectOf` 空 mask、`usageInfo` 的 layout 恒 nullopt ⟹ barrier 计划写不出来）；
	//   ② **资源由 `RtAssembly` 申请并持有**（BLAS/TLAS 的唯一 owner，2026-12-08 owner 裁决）：
	//      图只做**声明 / 校验 / 边**，按名向 AS 注册表要"这个名字归谁"；
	//   ③ 静态 AS = **resident**：它的生产发生在图外（offgraph 工作项的 asBuildWrite），
	//      所以图内 asRead 不参与"读前置"（P3a2c1 起由通用字段 `RgAttachmentDesc::resident`
	//      表达，见 validatePassRef 的读前置豁免）；lifetime 字段是 P4 的事，本档不引入；
	//   ④ barrier 主体仍由模块经 `OffGraphSync` 发（plan-only 红线，同 buffer 的 ③）；
	//      例外 = build→ray query 那条已切给图/执行器（P3b 第一半：图产 `RgMemoryBarrierPlan`
	//      并在首个 asRead 读者 pass 前发——锚点只有图知道）。build→copy / copy→compute
	//      仍归模块：它们夹在 build / copy 命令之间，图插不进去。
	accelerationStructure,
};

/**
 * 附件 kind 的可读名（**只服务报错归因**）。
 *
 * 为什么住在接口而不是 impl 分区：kind 是导出类型，「它叫什么」是它自己的属性；住在
 * 接口才能让任何按 kind 报错的位置共用同一份拼写。此前四个 `validateAttachment*` 各写
 * 一条三元式兜底（`kind == swapchain ? "swapchain" : "depth"`），加新 kind 后未知档
 * 会被叫成 `"depth"` / `"depthOffscreen"` = **归因错**，而附件注册发生在 main 启动流
 * 构造期，现场只剩这一行日志，归因错 = 查不到。
 *
 * 与 Lua 配置词表（`render_graph_config_impl` 的 `{"swapchain","depth","offscreen"}`）
 * **不是一件事**：那张表回答「Lua 里能写哪几档」（未登记的串响亮报错），本函数回答
 * 「这一档叫什么」，两者各自演化，不要合并。
 *
 * 🔴 穷尽 switch、**不许写 `default:`**：`-Wswitch` 只对「switch 缺 case」出声，写了
 * default 就永远不缺 —— 给本枚举加一个新值时这里必须编译不过（`-Wall` + `-Werror`），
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
		case RgAttachmentKind::accelerationStructure: return "accelerationStructure";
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
 * 🔴 **storageImage 三档与 storage 两档是相反的一条轴**（渲染图 compute pass 档第一刀 +
 * 阶段 3 小步 B parity）：它们作用在 **image** 附件上、**有**布局（`eGeneral`），是 compute /
 * graphics 节点体读写图属 RT 的唯一合法方式；且只准 `kind == compute` 或 `kind == graphics`
 * 的 pass 声明（`validatePassRef` 的第三条规则）。**不许拿它们替代
 * storage 两档**，也不许改造 storage 两档去支持 image——那会把上面那条"plan-only 做成类型"的
 * 结构性护栏拆掉（buffer 会重新出现在 image barrier 计划里）。
 *
 * `storageImageReadWrite`（阶段 3 小步 B，给 ping-pong 的 parity pass 补最小语义）= 单个 image
 * 附件在**一次** pass 引用里同时被节点体读+写（图侧只声明 union 覆盖两种相位；**节点体自己
 * 按相位决定 srv/uav 绑定**）。它只放 outputs（inputs 白名单不放开它——一次引用已经把读+写
 * 表达完，放 inputs 会出现第二个同附件引用 = 重复 role 被拒）。图侧不引入 parity 字段、不生成
 * per-parity 计划、不改 hash 字段清单。
 */
export enum class RgUsage : uint8_t {
	colorWrite,    // 渲染颜色附件（dynamic rendering color attachment）
	depthWrite,    // 渲染深度附件（每 pass 至多一个）
	sampleRead,    // shader 采样读（图形 **与 compute** 两阶段；stage 见 usageInfo）
	transferRead,  // blit/copy 源读
	transferWrite, // blit/copy 目标写
	storageRead,   // compute/graphics shader 读 storage buffer（**仅 buffer 档**，无布局）
	storageWrite,  // compute/graphics shader 写 storage buffer（**仅 buffer 档**，无布局）
	// 图像 storage 三档（compute pass 档第一刀 + 阶段 3 小步 B parity）：**仅非 buffer 附件 +
	// 仅 compute / graphics pass**，布局 = eGeneral（storage 读写 image 的唯一合法布局），
	// barrier 由图正常发（image 侧图一直在发 barrier，plan-only 红线只管 buffer/图外侧 →
	// docs/compute_调研.md §6 D1）。
	storageImageRead,       // compute/graphics 节点体读 storage image（eGeneral）
	storageImageWrite,      // compute/graphics 节点体写 storage image（eGeneral）
	// 单次引用同时被节点体读+写（ping-pong parity 的最小语义）：stage = AllGraphics|ComputeShader、
	// access = ShaderRead|ShaderWrite，barrier 按「读+写」两侧覆盖。只放 outputs；节点体自己按
	// 相位绑 srv/uav，图侧不引入 parity。
	storageImageReadWrite,
	// AS 两档（长程计划 §P3a1）：只作用在 `RgAttachmentKind::accelerationStructure` 上。
	// 与 storage 两档同一条 plan-only 形态（layout = nullopt ⟹ 图不产 barrier、不进
	// beginRendering），区别在**谁允许用**：
	//  · asRead 只准出现在 **compute pass 的 inputs**（ray query 跑在 compute shader 里；
	//    本路线只开 ray query、不开 rayTracingPipeline ⟹ 没有图形阶段可给，也没有 RT 管线阶段）。
	//    stage/access 与 `OffGraphSync::RgSyncUsage::computeReadAs` 同源（CS / AS_READ）。
	//  · asBuildWrite / asCopyWrite 只准出现在**图外工作项声明**
	//    （`RgOffGraphWorkDecl::writes`）；它们出现在任何 `RgPassDesc` 的 input/output =
	//    编译期拒绝（本路线没有图内 AS build / copy pass）。
	//    asBuildWrite 的 stage/access = AS_BUILD / AS_WRITE（同 `RgSyncUsage::asBuildWrite`）；
	//    asCopyWrite = AllCommands / AS_WRITE（同 `RgSyncUsage::asCopyWrite`：AS copy 的阶段位
	//    要 rayTracingMaintenance1，本机没有，AllCommands 是跨机器唯一正确的那个）。
	asRead,        // ray query/shader 读 AS（仅 compute pass 输入；无布局）
	asBuildWrite,  // AS 构建/refit 写（仅 offgraph 工作项声明；无布局）
	asCopyWrite,   // AS copy 目的写（仅 offgraph 工作项声明；previous TLAS ring 槽；无布局）
};

/** 加载操作（仅写角色有意义）：clear = 清值重建，load = 保留上帧内容。 */
export enum class RgLoadOp : uint8_t { clear, load };

/** 存储操作：store = 保留内容，dontCare = 可丢弃（后续再使用的写会被 compile 拒绝）。 */
export enum class RgStoreOp : uint8_t { store, dontCare };

/**
 * usage / loadOp / storeOp 的可读名（与 `kindName(RgAttachmentKind)` / `kindName(RgPassKind)`
 * 同族：拼写 = **枚举名**）。审计 D1/D2 前这三张表各有两份手抄
 * （`dynamic_render_graph_impl` 的报错标签 + `render_graph_editor_service:diff` 的摘要字段），
 * case 列表与返回值逐字相同、只有不可达兜底串不同（`"unknown"` vs `"?"`）；两份迟早漂成两个
 * 真相源 ⟹ 抬到主接口共用一份，兜底串统一成 `"?"`（不可达，仅消 `-Wreturn-type`）。
 *
 * ⚠ 与 Lua 配置词表（`render_graph_config_impl` 的 `{"clear", RgLoadOp::clear}` 那几张表）
 * **不是一件事**：那张表回答「配置里能写哪几档」，本函数回答「这一档叫什么」；合并会让配置
 * 别名渗进观测面（理由逐条同附件 kindName 的头注释）。
 *
 * 🔴 穷尽 switch、**不许写 `default:`**（同 kindName：加一档不写映射 = `-Werror` 编译不过，
 * 逼着改的人逐处回答每个按档分派的位置）。
 * @param usage 引用角色
 * @return 与枚举值一一对应的可读名（不可达档 = `"?"`）
 */
export inline constexpr std::string_view rgUsageName(RgUsage usage) {
	switch (usage) {
		case RgUsage::colorWrite: return "colorWrite";
		case RgUsage::depthWrite: return "depthWrite";
		case RgUsage::sampleRead: return "sampleRead";
		case RgUsage::transferRead: return "transferRead";
		case RgUsage::transferWrite: return "transferWrite";
		case RgUsage::storageRead: return "storageRead";
		case RgUsage::storageWrite: return "storageWrite";
		case RgUsage::storageImageRead: return "storageImageRead";
		case RgUsage::storageImageWrite: return "storageImageWrite";
		case RgUsage::storageImageReadWrite: return "storageImageReadWrite";
		case RgUsage::asRead: return "asRead";
		case RgUsage::asBuildWrite: return "asBuildWrite";
		case RgUsage::asCopyWrite: return "asCopyWrite";
	}
	return "?";  // 不可达（穷尽），消 -Wreturn-type
}

/**
 * usage 推导三元组：目标布局 + 管线 stage + access mask。
 *
 * 🔴 `layout` 是 **optional**，而 nullopt 有明确语义 = 「这个 usage 作用在**没有布局**的资源上」,
 * 也就是 buffer/AS 档（`storageRead` / `storageWrite` / `asRead` / `asBuildWrite` /
 * `asCopyWrite`）。这是把 plan-only 红线做成类型：拿到 nullopt 的 barrier 计划必须早退，
 * 「非 image 资源出现在 image barrier 计划里」在代码路径上写不出来。
 */
export struct UsageInfo {
	std::optional<vk::ImageLayout> layout;  ///< 目标布局；nullopt = 无布局资源（buffer/AS 档）
	vk::PipelineStageFlags2 stage;          ///< 管线阶段掩码
	vk::AccessFlags2 access;                ///< 访问掩码
};

/**
 * 写角色判定（colorWrite/depthWrite/transferWrite/storageWrite/storageImageWrite/storageImageReadWrite/AS 写）。
 * @param u 附件角色
 * @return true = 写角色
 */
export bool isWriteUsage(RgUsage u);
/**
 * 读角色判定（sampleRead/transferRead/storageRead/storageImageRead/storageImageReadWrite/asRead）。
 * @param u 附件角色
 * @return true = 读角色
 */
export bool isReadUsage(RgUsage u);

/** @brief `rgUsageName` 同族的加载档拼写。 @param loadOp 加载操作 @return 可读名 */
export inline constexpr std::string_view rgLoadOpName(RgLoadOp loadOp) {
	switch (loadOp) {
		case RgLoadOp::clear: return "clear";
		case RgLoadOp::load: return "load";
	}
	return "?";  // 不可达（穷尽），消 -Wreturn-type
}

/** @brief `rgUsageName` 同族的存储档拼写。 @param storeOp 存储操作 @return 可读名 */
export inline constexpr std::string_view rgStoreOpName(RgStoreOp storeOp) {
	switch (storeOp) {
		case RgStoreOp::store: return "store";
		case RgStoreOp::dontCare: return "dontCare";
	}
	return "?";  // 不可达（穷尽），消 -Wreturn-type
}

/** 清除值：kind=depth 用 depth，其余用 color（执行器按 attachment kind 择一）。 */
export struct RgClearValue {
	std::array<float, 4> color{0.1f, 0.1f, 0.1f, 1.0f};
	float depth = 1.0f;
};

/**
 * 图属 RT 的一个**描述符规格**（多描述符能力单元；EVSSM 矩图类图内化的图侧表达）。
 *
 * 一个附件可以有多个描述符（例：矩图 = 每 mip 一个 STORAGE_IMAGE + 一个全 mip
 * SAMPLED_IMAGE），它们共用同一张图、各自持自己的 view 子资源范围 / 描述符类型 /
 * image layout。**heap 槽号刻意不在这里**：那是运行期分配事实（外部台账预发，或 RT 缓存
 * 首建时领号），图只声明「要哪些描述符、各自看哪段子资源」。
 *
 * aspect / arrayLayer 也不在这里：aspect 由附件 kind 推导（`aspectOf`），图属 RT 恒单层。
 */
export struct RgAttachmentDescriptorDesc {
	uint32_t mipLevel = 0;  // 起始 mip（view 子资源范围的 baseMipLevel）
	uint32_t mipCount = 1;  // mip 段长度（≥1；mipLevel + mipCount 不得超过附件的 mipLevels）
	vk::DescriptorType type = vk::DescriptorType::eSampledImage;  // 只准 sampled / storage（校验）
	vk::ImageLayout layout = vk::ImageLayout::eShaderReadOnlyOptimal;  // 描述符声明的 image layout
};

/**
 * 图属 RT 跟随的**基准 extent**（阶段 1：`upscale_out` 必须跟随上屏 extent）。
 * 默认 render = 既有行为逐位不变；swapchain 仅 kind=offscreen 合法（compile 校验）。
 * 解析口径仍唯一落点 = `resolvedRtExtent` 的三个实参：调用方按本字段选 base。
 */
export enum class RgAttachmentExtentBase : uint8_t {
	render = 0,    ///< 跟随渲染网格（= swapchain.getRenderExtent()）
	swapchain,     ///< 跟随上屏 extent（= swapchain.getExtent()）
};

/**
 * 附件声明（RgGraphDesc.attachments 元素）：name 全局唯一（编译产物中的 slot 下标）；
 * kind 决定资源来源；format 仅 offscreen/depthOffscreen 可取词表具名格式（各查各表），
 * 其余档（swapchain/depth/buffer/accelerationStructure）必须 "inherit"（编译校验）。
 *
 * `mipLevels` / `usage` / `descriptors` 三格是**图属 RT 规格**（仅 offscreen/depthOffscreen
 * 合法）：默认值 = 既有行为逐位不变（单 mip、按 aspect 的 RT 缓存默认 usage、一个全 mip
 * 采样描述符）。校验与运行期转换的落点见 `validateAttachmentRtSpec`（:impl）与
 * `rtSpecFor`（graph_rt_spec）。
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
	// **跟随的基准 extent**（阶段 1：上采样输出 `upscale_out` 需要跟随上屏 extent，
	// 而其余图属 RT 跟随渲染 extent）：仅 kind=offscreen 合法（compile 校验）。
	// 口径仍唯一落点 = `resolvedRtExtent`，调用方按本字段选 base（renderExtent 或
	// swapchainExtent）。render_scale=1 时两者相等 ⟹ 既有附件逐位不变。
	RgAttachmentExtentBase extentBase = RgAttachmentExtentBase::render;
	// **跨帧历史附件**（TAA 类；仅 kind=offscreen 合法，compile 校验）：语义 =
	// "本帧第一手读它时，读的是**上一帧留下的内容**"。三处后果（都在 compile 落实）：
	//   ① 豁免"读前置"校验（普通附件本帧未写先读 = 报错，历史附件必须允许）；
	//   ② 帧内必须至少有一个 pass 写它（否则永远读未初始化图，只能编译期抓）；
	//   ③ 帧首读它的 barrier src 从 TopOfPipe/eNone 提到 **AllCommands/MemoryWrite**
	//      ——跨 submission 的 RAW 依赖（kFramesInFlight=2 下帧 N 与 N-1 可重叠，
	//      TopOfPipe 不建立任何依赖；论证见 git:docs/archive/taa_plan.md §2 gap ①）。
	bool history = false;
	// **compute 的 storage image 输出**（compute pass 档第二刀；仅 kind=offscreen 合法）：
	// true ⟹ 执行器装配这张 RT 时额外加 STORAGE usage + 一个 `eGeneral` 的 STORAGE_IMAGE
	// 描述符槽（`RenderTargetCache::storageSlot` 取）。compute pass 的 `storageImageWrite`
	// 输出必须由它承载——默认 sampled 档的 image usage 不含 STORAGE，storage view 直接非法。
	// 🔴 必须与**启动期** `ensure`（模块烘 shader object 时）用同一份规格：两边都从这里
	// 透传到 `RtAttachmentSpec::storageImage`，否则描述符项数漂移 = 每帧 ensure 报错。
	bool storageImage = false;
	// S4.5：运行期资源预规划的**占位附件**。true = 本附件在启动期就进图（预规划常驻），
	// 但当前可能没有任何 pass 引用它——compileRenderGraph 的「从未被任何 pass 引用」警告
	// 对 reserved 跳过；ensureOffscreenAttachments 仍照常分配，因为变体条目已经绑了它的槽。
	// 语义只影响「要不要报 warning」与 provenance 的 reserved 标记，不改变 barrier / 布局。
	bool reserved = false;
	// **图外生产、图内只读**的附件（P3a2c1；仅 buffer / accelerationStructure 合法，compile 校验）。
	// 语义只有一条承重后果：**豁免「读前置」**——资源由图外/启动期生产（RtAssembly 的 TLAS
	// build/refit、Resources 的每帧 buffer copy），图内没有也不该有写者能推进 everWritten；
	// 不豁免则图内第一条读边永远被拒，声明面整条接不进来。
	// 🔴 不是 `reserved` 的占位语义（那只影响 warning 与 provenance），也**不是** `history` 的
	// 跨帧语义（那只对 offscreen 合法、且帧首 barrier 要提档）——两者都表达不出「写者在图外」。
	// barrier 仍由归属模块经 `OffGraphSync` 发（plan-only 红线，同 kind 的既有契约）。
	bool resident = false;
	// ── 图属 RT 规格（仅 offscreen / depthOffscreen 合法；默认值 = 既有行为逐位不变）──
	// **多 mip**：图的 mip 数（默认 1）。描述符各自按 `RgAttachmentDescriptorDesc` 的
	// mipLevel/mipCount 指子资源；整图 view / 布局链仍按附件 aspect 走。
	uint32_t mipLevels = 1;
	// **自定义 image usage**：空 = RT 缓存按 aspect 的默认档（颜色 = COLOR_ATTACHMENT |
	// TRANSFER_SRC | TRANSFER_DST | SAMPLED；深度 = DEPTH_STENCIL_ATTACHMENT | SAMPLED）。
	// 非空 = 完整申报，RT 缓存逐字使用（只有 `storageImage` 归一化会再或上 STORAGE）：
	// 校验只查「描述符 / depthOffscreen 必需的位在不在」（validateAttachmentRtSpec），
	// 转换器不再悄悄补位——声明面是唯一来源。
	vk::ImageUsageFlags usage{};
	// **描述符清单**：空 = 一个全 mip 的 SAMPLED_IMAGE（老行为）；非空 = 逐项声明
	//（RT 缓存照此建 view / 写描述符；heap 槽由运行期分配，不在图里）。至多一个 sampled 项。
	std::vector<RgAttachmentDescriptorDesc> descriptors;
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
 * pass 内一条附件引用（RgPassDesc.outputs/inputs 元素）：attachment 名引用
 * RgAttachmentDesc；usage 定角色（写进 outputs / 读进 inputs）；loadOp 仅写角色
 * 有意义（读角色忽略）；clear 在 loadOp=clear 时生效。
 * 同一 attachment 在同一 pass 内至多出现一次（compile 拒绝读写 feedback）；
 * 需要单次引用同时读+写的节点体声明 `storageImageReadWrite`（一个 outputs 条目，取代两次引用）。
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
 * - compute（渲染图 compute pass 档第一刀 → docs/rtgi_plan.md §3.2）：**不
 *   beginRendering、不消费 FrameDrawList**——节点位置（在 pass 循环内、任何 render pass
 *   之外，barrier 之后）由图定，节点体由模块注册的 ComputeEntry::record 录（compute_registry
 *   模块）。图对它的产物 = 图像布局转换（storageImage* → eGeneral）+ 校验（谁产谁消、
 *   usage×kind×pass.kind 三方匹配）+ dispatch 尺寸来源（`RgComputeDesc::sizeFrom`）。
 *   state 词表 = pass_vocabulary 的 kComputePassStates（**独立于 StateKit 那张表**，
 *   compute 没有图形动态状态）。
 * - graphics（下一批渲染图收口第 2 刀；首个客户 = IZB mask 重放）：**图内自定义图形
 *   pass**——位置/附件/依赖边归图，pass 体内的一切（beginRendering、动态状态、draw、
 *   endRendering、模块自己的同步）归模块注册的 GraphicsPassBody（graphics_registry 模块）。
 *   与 compute 的区别只在"节点体干什么"：compute 节点体是一段 dispatch，graphics 节点体
 *   是一段完整渲染录制。与 drawMesh/drawLight 的区别在**所有权**：后两者的绘制内容由图
 *   字段（drawSource/state 条目）决定，本档由节点体决定。state 词表 = pass_vocabulary 的
 *   graphicsPass 档（这些 state 同时是 StateKit 状态名与 GraphicsRegistry 条目名）。
 */
export enum class RgPassKind : uint8_t {
	drawMesh,  // 执行 FrameDrawList 段（drawSource → 段边界映射由执行器完成）
	blit,      // transferRead input → transferWrite output 整幅拷贝
	// 固定全屏单 group draw（Phase 8 ①起 state 名泛化，不再限 "light"）
	drawLight,
	// 图内 compute 节点：位置归图、节点体归模块 ComputeEntry（第一刀只做机制，不接生产 pass）
	compute,
	// 图内自定义图形节点：位置/附件/边归图，录制体归模块 GraphicsPassBody（graphics_registry）
	graphics,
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
		case RgPassKind::graphics: return "graphics";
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
 *                🔴 与 `planRtgiTrace` / `registerRestirProduction` 吃的是同一个 bool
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
    std::string_view passName;   ///< blit pass 名（不进 compute 词表，先例 = taa_commit）
    std::string_view source;     ///< 本帧写的图（transferRead）
    std::string_view destination;///< 下一帧读的历史（transferWrite）
};
/// spatial 门关时的七条历史提交（前四条源 = temporal 输出；后三条 = 当前帧接收面）。
export inline constexpr std::array<RgHistoryCommit, 8> kRestirCommits{{
    {"restir_commit0", kRestirTemporal0Name, kRestirHist0Name},
    {"restir_commit1", kRestirTemporal1Name, kRestirHist1Name},
    {"restir_commit2", kRestirTemporal2Name, kRestirHist2Name},
    {"restir_commit_meta", kRestirTemporalMetaName, kRestirHistMetaName},
    {"restir_commit_surface0", kRestirSurface0Name, kRestirSurfaceHist0Name},
    {"restir_commit_surface1", kRestirSurface1Name, kRestirSurfaceHist1Name},
    {"restir_commit_surface2", kRestirSurface2Name, kRestirSurfaceHist2Name},
    {"restir_commit_surface3", kRestirSurface3Name, kRestirSurfaceHist3Name},
}};

/// spatial 门开时的七条历史提交：前四条源 = **spatial 输出**（标准 ST-ReSTIR）。
///
/// 规格 §6.1：spatial 开时提交源必须是 spatial 四张（「提交 temporal 会让 spatial 的贡献
/// 永远进不了下一帧」），而下一帧 temporal 读的就是这份历史 ⟹ 下一帧 temporal 读的是上一帧
/// **最终的**（spatial 之后的）reservoir。这里不新增 blit，只把既有四条 `restir_commit*`
/// 的源从 temporal 换成 spatial；接收面三条不变。
export inline constexpr std::array<RgHistoryCommit, 8> kRestirCommitsSpatial{{
    {"restir_commit0", kRestirSpatial0Name, kRestirHist0Name},
    {"restir_commit1", kRestirSpatial1Name, kRestirHist1Name},
    {"restir_commit2", kRestirSpatial2Name, kRestirHist2Name},
    {"restir_commit_meta", kRestirSpatialMetaName, kRestirHistMetaName},
    {"restir_commit_surface0", kRestirSurface0Name, kRestirSurfaceHist0Name},
    {"restir_commit_surface1", kRestirSurface1Name, kRestirSurfaceHist1Name},
    {"restir_commit_surface2", kRestirSurface2Name, kRestirSurfaceHist2Name},
    {"restir_commit_surface3", kRestirSurface3Name, kRestirSurfaceHist3Name},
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
export inline auto restirCommits(bool spatial) -> const std::array<RgHistoryCommit, 8>&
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
export inline constexpr std::array<RgHistoryCommit, 7> kRtgiDiCommits{{
    {"rtgi_di_commit_res0", kRtgiDiShadeRes0Name, kRtgiDiHistRes0Name},
    {"rtgi_di_commit_res1", kRtgiDiShadeRes1Name, kRtgiDiHistRes1Name},
    {"rtgi_di_commit_surf0", kRtgiDiSurf0Name, kRtgiDiSurfHist0Name},
    {"rtgi_di_commit_surf1", kRtgiDiSurf1Name, kRtgiDiSurfHist1Name},
    {"rtgi_di_commit_surf2", kRtgiDiSurf2Name, kRtgiDiSurfHist2Name},
    {"rtgi_di_commit_surf3", kRtgiDiSurf3Name, kRtgiDiSurfHist3Name},
    // 直出 radiance 的时域累积历史：final 的输出是已累积结果，提交给下一帧 final 读。
    {"rtgi_di_commit_out", kRtgiDiOutName, kRtgiDiOutHistName},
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
 * **一条 signal 路**用到的六张图的名字（债-204 之后只剩 diffuse 一路）。
 *
 * ## 为什么这是一条缝（判据 = "一个决定、六个消费点"）
 *
 * 「这一路读哪张写哪张」被两侧各吃三次：装饰器挂边（pack 的输出边、temporal 的三入三出、
 * à-trous 的 m1/m2/len）、节点体领槽（同名各领一次）。名字写两处 = 六处 × 两侧可以互相判得
 * 不一样，而这类"图边指 A 而描述符指 B"在本仓是**实测过的静默错**（画面向、compile 过、
 * VVL 静默）。收成一枚 struct 之后，名字只有一次映射，两侧吃的是**同一个返回值**。
 *
 * ⚠ `filtered` = `rtgi_diffuse` 之后还要过 `rtgi_denoise_unpack` 的出口；P2a 的 spec 那一路
 *    曾有自己的 `filtered` 命名（= unpack 的 `g_specular` 输入），随债-204 一起删除。
 */
export struct RtgiDenoiseSignalNames {
	std::string_view radiance;  ///< pack 的本路输出（temporal 的 `g_radiance`）
	std::string_view accum;     ///< temporal 的本路一阶矩（à-trous 的 `g_m1`）
	std::string_view accum2;    ///< temporal 的本路二阶矩（à-trous 的 `g_m2`）
	std::string_view len;       ///< temporal 的本路帧数（à-trous 的 `g_len`）
	std::string_view fast;      ///< temporal 的本路快历史（今天只有下一帧的自己读）
	std::string_view filtered;  ///< 本路 à-trous 末轮的输出
};

/** 上面那条映射的**唯一实现点**（纯映射、constexpr、不发任何调用）。债-204 起只有 diffuse 一路。 */
export constexpr RtgiDenoiseSignalNames rtgiDenoiseSignalNames() {
	return {kRtgiDenoiseRadianceName, kRtgiDenoiseAccumName, kRtgiDenoiseAccum2Name, kRtgiDenoiseLenName,
		kRtgiDenoiseFastName, kRtgiDiffuseName};
}

/**
 * à-trous 的**接线表**（装饰器 / 节点体 / 装配层三处共用，判据同 `kRestirCommits`）。
 * 债-204 起只剩一条表（spec 那一路已摘除），因此没有"按档选表"这个参数。
 */
export constexpr auto rtgiAtrousStages() -> std::span<const RtgiAtrousStage> {
	return std::span<const RtgiAtrousStage>{kRtgiAtrousStages};
}

/**
 * 自研去噪尾的**递归历史**住在哪一轮（表下标）：第 `kRtgiDenoiseRecursionRound` 轮 à-trous 的输出
 * 除了喂下一轮，**还**是帧末 `rtgi_denoise_commit` 的源 = 下一帧 temporal 的颜色历史
 * （`docs/denoiser_mechanism_spec.md` §2，SVGF 的递归历史）。
 *
 * 🔴 **这条事实有四个消费者，只能有一个落点**：① 装饰器挂那条 commit 的源边（读
 * `kRtgiAtrousStages[kRtgiDenoiseRecursionRound].outName`）；② 节点体决定那一轮输出的 `.a` 要不要
 * 带 viewZ（`rtgi_realtime_denoise.cppm`，因为 temporal 的深度判据吃历史 `.a`）；③④ 两侧各自的
 * 测试锚。写成两处字面量 `0` 的话，"改轮次"这件事就会只改一半：现场是**颜色历史的 `.a` 变成
 * 常数 1.0** ⟹ 每帧 disocclusion 全判"历史不可用" ⟹ 递归静默失效，而画面照动、VVL 照静默
 * （本仓那类不响亮错的标准形态）。判据 = `tests/test_restir_gi.cppm` 的
 * 「denoise 自研尾递归历史源树契约」，两条变异（源接回 accum / `.a` 不再透传）各自红一条。
 */
/**
 * 自研去噪尾**实际做空间滤波的 à-trous 轮数**（M3 缩核，2026-11-16）：前 `kRtgiDenoiseAtrousRounds`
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
 * 🔴 必须 `>= 1`：轮数为 0 ⟹ 门开档三轮全退化成拷贝 ⟹ `rtgi_denoise_accum` 未经任何空间滤波就
 *    上屏并**进入颜色历史**（M1 那条递归把模糊的来源换成"没有模糊"），而图上一条断言都不会红。
 *    下面那条 static_assert 就是这个下界的机器判据。
 */
export inline constexpr size_t kRtgiDenoiseAtrousRounds = 2u;
static_assert(kRtgiDenoiseAtrousRounds >= 1u && kRtgiDenoiseAtrousRounds <= kRtgiAtrousStages.size(),
	"kRtgiDenoiseAtrousRounds 必须落在 [1, kRtgiAtrousStages.size()]（0 = 门开档完全不滤波、"
	"超过表长 = 没有任何一轮被缩，两种都是静默错）");

export inline constexpr size_t kRtgiDenoiseRecursionRound = 0u;
/** 上面那一轮在接线表里的**输出附件名**（装饰器挂 commit 源边、节点体定 `.a` 档共用的取值入口；
 *  写成函数而不是常量，是为了让"它 = 接线表里那一轮的 outName"这件事是个可被源树锚点切体的函数体，
 *  而不是跨行的初始化式——跨行初始化式数 token 的判据会把换行/缩进当内容，一漂就假红/假绿）。 */
export inline constexpr std::string_view rtgiDenoiseRecursionOutName() {
	return kRtgiAtrousStages[kRtgiDenoiseRecursionRound].outName;
}
/**
 * à-trous 的 `g_len`（σ_l 亮度项的**逐像素历史长度**输入，2026-11-16 本刀）读哪张图；
 * **返回空 = 本档不吃这张图**（门关：legacy 尾与出厂档）。
 *
 * ## 为什么这枚决定住 render_graph 而不是两侧各写一份
 *
 * 「à-trous 读不读 `rtgi_denoise_len`」是**一个事实、两个消费点**：① 装饰器据此给每条 à-trous pass
 * 挂不挂那条 `sampleRead` 边（漏挂 = 采样时布局未转换，VVL 红）；② 节点体据此领不领那枚
 * SAMPLED_IMAGE 堆槽（不领 = `makeMappedCompute` 少一条 mapping，启动期 throw）。
 * 两侧各写一份 `denoiseShape ? kRtgiDenoiseLenName : ...` 就是两份会漂的真相源，而"只改一边"的现场
 * 要么响亮（throw / VVL）要么静默（图边指 A 而描述符指 B）——与上面 `rtgiDenoiseRecursionOutName`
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
 *    领新槽，`rtgi_denoise_len` 那张图在门关档**根本不存在**（`:plans_rtgi_denoise` 门关时整段不落地），
 *    所以"别名到 g_m1"在类型上与尺寸上都自洽。判点 = `tests/test_restir_gi.cppm` 的
 *    「σ_l 逐像素 1/√A 源树契约」①（把这一行的短路删掉 ⟹ 门关去领一张不存在的图）。
 */
export constexpr auto rtgiAtrousLenName(bool denoiseShape) -> std::string_view {
	if (!denoiseShape)
		return {};
	return kRtgiDenoiseLenName;
}

/**
 * 真命中距离附件 `rtgi_hitdist` 的**存在判据**（P1：补外部参考契约里 hitDist 那一半）。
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
 * 读取的图」；而全仓所有 signal 附件都是 **storage 写 + 采样读**（`kRtgiDenoiseAttachmentRows` 那张
 * 表的格式列就是这条口径的登记表）。写者换成生产段末条 pass（= resolve，它今天已经是
 * `rtgi_fixed`/`rtgi_fixed2` 的写者）零风险，且米制距离在链上**只有它**能算（trace 臂在尾存在时
 * 根本不在图里，见 `:plans_rtgi_passes` 头注释）。
 *
 * ## 为什么存**原始米制**而不是归一化值（跨消费者口径）
 *
 * 归一化用哪一组参数是**消费者侧**的决定：P1.5 起两条消费路（pack 的 `radiance.w` 与 external 臂
 * 的 `rtgi_fixed2.a`）共用 `denoiseNormHitDist` + **同一枚**米刻度 `rtgi.denoise.hitdist_meter_scale`，
 * 但那是**消费者侧**的两个调用点；附件里存的仍是米制原件，换一个消费者换参数不必反解。
 * 附件里存归一化值 = 第二个人要换参数时得反解回米制（`h·f/(1−h)`，fp16 下在 h→1 处失真）。
 */
export constexpr auto rtgiHitDistName(bool denoiseTail) -> std::string_view {
	if (!denoiseTail)
		return {};
	return kRtgiHitDistName;
}

/**
 * 二阶矩附件 `rtgi_fixed_variance` 的**存在判据**（P2a：分通道档下矩不被 specular 顶掉）。
 *
 * 🔴 形状逐字同上面 `rtgiHitDistName`（同一类静默错只有一个来源才堵得住）：入参是**已经折好**
 * 的合取「自研尾的分通道档」= `restir && denoiseShape && denoise_split_tail`。图侧折**一**
 * 次（`planRtgiTrace` 定义处，裸 bool 只在那里同时在手上），折好的值同时给
 * `appendRtgiAttachments` 与 `insertRestirPasses`；节点体侧折一次（`main_gi.cppm`）。
 * 本函数**不**自己读配置：plan 不读配置是 `planRtgiTrace` 契约注释里那条纪律（第二个读配置的
 * 地方 = 两条路径可以各自认为该自己上）。
 *
 * 空串 = 三件事同时不发生：装饰器不申报附件、resolve 不挂那条输出边、节点体把 `g_out3`
 * **别名**到 `rtgi_fixed2` 的 storage 槽并保证一次都不写（SPV 无条件声明 binding 16）。
 *
 * 入参叫 `splitTail` 而不叫 `denoiseSplitTail`：本函数只回答"这张附件在不在"，门名住在调用点；
 * 与 `rtgiAtrousLenName(bool denoiseShape)` / `rtgiHitDistName(bool denoiseTail)` 同形（参数名 = 那条
 * 合取的名字，不是配置键的名字）。
 */

export constexpr auto rtgiFixedVarianceName(bool splitTail) -> std::string_view {
	if (!splitTail)
		return {};
	return kRtgiFixedVarianceName;
}

/**
 * temporal 的 `g_moments` 输入**读哪张图**——一个决定，三处共用。
 *
 * 🔴 两个取值：
 *   - 门关档 = `rtgi_fixed2`：本帧的二阶矩 `O² + var·weightSum²`，与 `m1 = O` 同域；
 *   - 分通道档 = `rtgi_fixed_variance`：**diffuse 交付域**的纯方差（不是二阶矩），因为那一档的
 *     `m1` 换成了 demod 信号，`var = max(0, m2 − m1²)` 只能在消费侧现拼 `m2 = m1² + var`。
 *   三侧各自的现场：
 *   - 图侧：本函数的返回值就是那条输入边的附件名（`rtgiDenoiseTemporalPassDesc`）；
 *   - 节点体：同一个返回值决定领哪枚采样槽；
 *   - shader：`push.splitTail` 决定"按方差拼"还是"直接当 m2"。
 *   三者不同源 = 本仓那条"图边指 A 而描述符指 B"的静默错，而且这次连数值口径都一起错
 *   （把方差当二阶矩减 = σ_l 塌成 eps，画面糊成一片而一条断言都不红）。
 * ⚠ 与上面 `rtgiFixedVarianceName` 的区别只在"空串时给谁"：那张附件**不存在**的档，这条输入边
 *   仍然要在（temporal 恒读一张矩源），所以这里回落到 `rtgi_fixed2`。spec 路的第二张方差图已随
 *   债-204 摘除。
 */
export constexpr std::string_view rtgiDenoiseMomentsName(bool splitTail) {
	const auto varianceName = rtgiFixedVarianceName(splitTail);
	return varianceName.empty() ? kRtgiFixed2Name : varianceName;
}

/**
 * 一条 signal 路**读哪四张跨帧历史**（P2b，2026-11-18）：按路选表，唯一实现点。
 *
 * ## 为什么这是一条缝（判据 = "一个决定、六个消费点"）
 *
 * 与 `rtgiDenoiseSignalNames()` 同一条理由：这四张被图侧（temporal 的四条输入边、四条 commit 的
 * 目的端）与节点体侧（四枚采样槽、四枚 generation）**共用**，两侧各抄一份字面量 = 八处可以互相
 * 判得不一样，而这类错法的现场是"换代判据去比错对象"——不崩、不报错，只是历史静默失效。
 *
 * 🔴 顺序**必须**与 contracts 表逐字对齐（`kRtgiDenoiseHistNames`）：下标承重（节点体
 *    `histEpoch.generations[i]` 与 `kRtgiDenoiseHistSpecs[i]` 按同一个 i 走）。判据 = `rtgi_denoise_impl.cppm`
 *    那条「同序同数」的 static_assert + `:plans_rtgi_denoise` 那条按名逐个比。
 * ⚠ 债-204 起只有这一族（spec 那一路的四张已删除），本函数不带"哪一路"参数。
 */
export constexpr auto rtgiDenoiseHistNames() -> std::span<const std::string_view> {
	return std::span<const std::string_view>{kRtgiDenoiseHistNames};
}

/**
 * compute pass 的 **dispatch 档位**（S4b-3a 显式档位，不由 sizeFrom/groups 反推）。
 *
 * 🔴 为什么必须显式：若靠「sizeFrom 空 + groups 全 0」推断 bodyOwned，则一个**忘了写
 * sizeFrom 的旧 compute pass**会静默变成 bodyOwned，执行器传 groups={0,0,0} 而旧节点体
 * 仍按原逻辑 dispatch 0 组 = 静默不画。显式档位让「缺 sizeFrom」在默认 imageExtent 档
 * 重新成为编译期错误（原「needs compute.size_from」拒绝用例即这枚阳性锚点）。
 */
export enum class RgComputeDispatch : uint8_t {
	imageExtent = 0,  ///< sizeFrom 驱动（旧档；缺 sizeFrom = 拒）
	explicitGroups,   ///< groups 三轴 >0 显式组数
	bodyOwned,        ///< 组数/dispatch 由节点体在录制时决定
};

/**
 * compute pass 的**声明块**（渲染图 compute pass 档第一刀）。
 *
 * 图只登记三件事：工作组尺寸、「dispatch 从哪个附件取尺寸 / 是否显式组数 / 是否交回节点体」。
 * 图**不知道**也不该知道 shader 本体、描述符、push 布局——那些全在模块的 ComputeEntry 里
 * （compute_registry 模块，`docs/rtgi_plan.md` §3.2 第 7 条：图负责节点的位置/
 * 附件/布局转换/校验，回调只负责绑 shader object、填 push、发 dispatch）。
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
	// 档位（默认 imageExtent = 既有全部配置的语义，零行为变化）。档位与下面两字段的匹配
	// 由 precheckComputePass 逐档硬判，不靠字段组合反推（反推会吞掉「缺 sizeFrom」这个错误）。
	RgComputeDispatch dispatch = RgComputeDispatch::imageExtent;
	// sizeFrom：imageExtent 档必填（须命中本 pass 的 storageImageWrite）；其余两档必须为空。
	std::string sizeFrom;
	// groups：imageExtent / bodyOwned 档必须全 0；explicitGroups 档必须全 >0（部分 0 = 混用拒）。
	std::array<uint32_t, 3> groups{0u, 0u, 0u};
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
	// S4.5：条目变体名。空 = 用 `state`；非空 = ShaderRegistry 的条目名（如 tonemap_taa），
	// 而 `state` 仍是基础 RenderState（StateKit / 图外锚点继续按基础名判）。
	std::string entryState;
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

// ── 字段访问器（长程计划 §4 P1-c / §7 T3）：desc 侧「逐字段比较 / 逐字段摘要」的**唯一字段清单** ──────
//
// ## 为什么这是一条缝（判据 = 同一份清单曾有**四份**手抄，而且实测已经漂过）
// 在 2026-12-08 之前，「`RgPassDesc` / `RgPassAttachment` / `RgAttachmentDesc` 里有哪些字段要
// 比较、要进摘要」这件事有四份手写副本：桥 `:plans_rtgi` 的三枚 `sameXxx`、`:impl` 的
// `sameAttachmentShape`、编辑器 `computeActiveGraphHash` / `computeAttachmentTableHash`、以及
// `tests/` 两份 helper。实测的漂移 = 桥与摘要早已含 `entryState` / `compute.dispatch` /
// `compute.groups` 三格，而那份测试 helper 没跟上 ⟹ 它承担的 9 条「逐字段等价」对这三格是
// **绿的假绿**（长程计划 §1.2 第 1 条）。四份副本没有任何机器判据要求「加字段时同步」，
// 所以修法只能是**让清单只有一个定义**，四份消费它。
//
// ## 协议：只有标量，数组与 clear 由访问器逐元素展开
// 访客收到 `(fieldName, aValue, bValue)`：
//  - **比较侧**（桥 / `applyFeaturePlan` 的形状判据 / 测试）一律写 `aValue == bValue`，不必知道
//    这一格是什么类型，也不必再抄一份「数组怎么比、`RgClearValue` 里有几格」；
//  - **摘要侧**逐字段 append，与它原本「数组逐元素 append」的口径同形 ⟹ 图哈希逐位不变；
//  - **测试侧的独立见证**（硬编码的期望字段名清单）能一格一格对账：访问器删一格 = 收集少一个
//    名字 = 红。期望清单只活在测试里（抄回生产 = 又造一份副本，见证失效）。
//
// 🔴 **顺序承重**：摘要的 canonical 串由顺序决定，下面的顺序 = `computeActiveGraphHash` /
//    `computeAttachmentTableHash` 的现状逐字（长程计划 §1.2 第 1/2 条的口径）。改顺序 = 改图
//    哈希 = 单列 commit 并同步哈希锚点，不许夹在别的改动里（同 §4 P3 第 3 条的纪律）。
// 🔴 不引反射框架：这里只有三枚手写模板。加字段时**忘了在这里加一行**只有独立见证抓不到，
//    但只要有人开始比/摘要它，消费方对新枚举类型会撞 `static_assert`（见
//    `render_graph_editor_service_diff.cppm` 的 `appendCanonicalValue`）= 编译器逼着回答口径。

export {

/**
 * 附件声明的字段访问器：`name, kind, format, extent[0], extent[1], extentScale, history,
 * storageImage, reserved, resident, mipLevels, usage, descriptorCount, descriptors.*`
 *（每项四个标量格 mipLevel/mipCount/type/layout，按 index 重复；= 附件表摘要
 * `computeAttachmentTableHash` 的现状顺序）。
 *
 * ⚠ 两个消费口径**刻意不同**，都从这里取同一份清单：
 *  - 已删的桥（T2）`diffPlans` 的 `sameAttachment` **全等**比较（含 `reserved` / `resident`；下面两条是桥当年的口径）：翻转它 =
 *    已有附件字段变了 = 按现有纪律结构化拒绝，不新造 op；
 *  - `applyAppendAttachment` 的 `sameAttachmentShape` **跳过 `reserved`**：预规划占位附件与
 *    特性 plan 的附件本来就该在这一格不同（那正是「同名同形状 = 空操作」这条幂等规则的语义）。
 * @param a     左侧附件声明
 * @param b     右侧附件声明
 * @param visit 访客 `(std::string_view 字段名, const auto& a 值, const auto& b 值)`
 */
template <typename Visitor>
void visitAttachmentFields(const RgAttachmentDesc& a, const RgAttachmentDesc& b, Visitor&& visit) {
	visit("name", a.name, b.name);
	visit("kind", a.kind, b.kind);
	visit("format", a.format, b.format);
	visit("extent[0]", a.extent[0], b.extent[0]);
	visit("extent[1]", a.extent[1], b.extent[1]);
	visit("extentScale", a.extentScale, b.extentScale);
	visit("history", a.history, b.history);
	visit("storageImage", a.storageImage, b.storageImage);
	visit("reserved", a.reserved, b.reserved);
	visit("resident", a.resident, b.resident);
	// 图属 RT 规格（尾追加 = 只增不改既有字段序）。枚举格转成数字标量：摘要侧
	// appendCanonicalValue 只登记了数字/名字函数的类型，转数字是「这一格进摘要拼成什么串」的
	// 显式回答（不引第二套名表）。
	visit("mipLevels", a.mipLevels, b.mipLevels);
	visit("usage", static_cast<uint32_t>(a.usage), static_cast<uint32_t>(b.usage));
	visit("descriptorCount", a.descriptors.size(), b.descriptors.size());
	// 数组由访问器逐项展开（协议：成对访问器只出标量）。两侧长度可不同：缺的一侧按默认值比，
	// 长度差本身由上面 descriptorCount 一格点名。字段名按 index 重复，顺序即下标。
	const size_t descriptorCount = std::max(a.descriptors.size(), b.descriptors.size());
	for (size_t i = 0; i < descriptorCount; ++i) {
		const RgAttachmentDescriptorDesc da
			= i < a.descriptors.size() ? a.descriptors[i] : RgAttachmentDescriptorDesc{};
		const RgAttachmentDescriptorDesc db
			= i < b.descriptors.size() ? b.descriptors[i] : RgAttachmentDescriptorDesc{};
		visit("descriptors.mipLevel", da.mipLevel, db.mipLevel);
		visit("descriptors.mipCount", da.mipCount, db.mipCount);
		visit("descriptors.type", static_cast<uint32_t>(da.type), static_cast<uint32_t>(db.type));
		visit("descriptors.layout", static_cast<uint32_t>(da.layout),
			static_cast<uint32_t>(db.layout));
	}
	// 尾追加（只增不改既有字段序）：跟随基准档（阶段 1 上采样输出跟随上屏 extent）。
	visit("extentBase", static_cast<uint32_t>(a.extentBase), static_cast<uint32_t>(b.extentBase));
}

/**
 * pass 内一条附件引用的字段访问器：`attachment, usage, loadOp, storeOp, clear.color[0..3],
 * clear.depth`（前四格 = 摘要 `appendPassAttachment` 的现状顺序）。
 *
 * 🔴 摘要侧**现状不吃 `clear.*`**（输入边的 load/store/clear 无意义、输出边的 clear 没进 hash：
 * 这条不对称是债-238 待裁决的对象，裁决前摘要口径不许顺手改）。忽略动作必须写
 * 在消费方，不许从清单里删格 —— 桥与测试都要比它。
 * @param a     左侧引用
 * @param b     右侧引用
 * @param visit 访客 `(std::string_view 字段名, const auto& a 值, const auto& b 值)`
 */
template <typename Visitor>
void visitPassAttachmentFields(const RgPassAttachment& a, const RgPassAttachment& b,
	Visitor&& visit) {
	visit("attachment", a.attachment, b.attachment);
	visit("usage", a.usage, b.usage);
	visit("loadOp", a.loadOp, b.loadOp);
	visit("storeOp", a.storeOp, b.storeOp);
	visit("clear.color[0]", a.clear.color[0], b.clear.color[0]);
	visit("clear.color[1]", a.clear.color[1], b.clear.color[1]);
	visit("clear.color[2]", a.clear.color[2], b.clear.color[2]);
	visit("clear.color[3]", a.clear.color[3], b.clear.color[3]);
	visit("clear.depth", a.clear.depth, b.clear.depth);
}

/**
 * pass 声明的**标量字段**访问器：`name, kind, state, entryState, drawSource, viewport[0..3],
 * compute.dispatch, compute.workgroup[0..2], compute.sizeFrom, compute.groups[0..2]`
 * （= 活动图摘要 `computeActiveGraphHash` 的现状顺序；`compute.*` 的四格是执行器三分支与
 * explicitGroups 组数的载体，摘要与桥都必须吃它）。
 *
 * 🔴 **容器字段分两层**：`outputs` / `inputs` 不在这里出现 —— 它们的长度与逐条差在两侧的
 * 消费口径不同（桥按 after 下标对齐并分「换名 = redirect / 改其余 = 拒」三档，摘要打
 * `"outputs"` / `"inputs"` 标签后逐条 append），所以由**消费者自己循环**并在循环里调
 * `visitPassAttachmentFields`。把 vector 塞进成对访问器只会逼消费方在访客里再判一次长度。
 * @param a     左侧 pass
 * @param b     右侧 pass
 * @param visit 访客 `(std::string_view 字段名, const auto& a 值, const auto& b 值)`
 */
template <typename Visitor>
void visitPassFields(const RgPassDesc& a, const RgPassDesc& b, Visitor&& visit) {
	visit("name", a.name, b.name);
	visit("kind", a.kind, b.kind);
	visit("state", a.state, b.state);
	visit("entryState", a.entryState, b.entryState);
	visit("drawSource", a.drawSource, b.drawSource);
	visit("viewport[0]", a.viewport[0], b.viewport[0]);
	visit("viewport[1]", a.viewport[1], b.viewport[1]);
	visit("viewport[2]", a.viewport[2], b.viewport[2]);
	visit("viewport[3]", a.viewport[3], b.viewport[3]);
	visit("compute.dispatch", a.compute.dispatch, b.compute.dispatch);
	visit("compute.workgroup[0]", a.compute.workgroup[0], b.compute.workgroup[0]);
	visit("compute.workgroup[1]", a.compute.workgroup[1], b.compute.workgroup[1]);
	visit("compute.workgroup[2]", a.compute.workgroup[2], b.compute.workgroup[2]);
	visit("compute.sizeFrom", a.compute.sizeFrom, b.compute.sizeFrom);
	visit("compute.groups[0]", a.compute.groups[0], b.compute.groups[0]);
	visit("compute.groups[1]", a.compute.groups[1], b.compute.groups[1]);
	visit("compute.groups[2]", a.compute.groups[2], b.compute.groups[2]);
}

}  // export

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
 * 推导（depth/depthOffscreen → eDepth；buffer/accelerationStructure → 空 mask，非 image；
 * 其余 → eColor）；frameStartDiscard 定帧首写是否走"内容丢弃"规则
 *（swapchain/depth/depthOffscreen = true；offscreen/buffer/accelerationStructure = false）。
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
	// 跟随基准透传（阶段 1；默认 render）：执行器装配 RT 与 /state 能力段按本字段选 base。
	RgAttachmentExtentBase extentBase = RgAttachmentExtentBase::render;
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
	// S4.5：透传 `RgAttachmentDesc::reserved`。消费方 = compile warnings（跳过“从未引用”）
	// 与能力观测/编辑器（说明这张图是预规划占位而不是丢了引用）。
	bool reserved = false;
	// P3a2c1：透传 `RgAttachmentDesc::resident`（图外生产、图内只读）。消费方 =
	// `validatePassRef` 的读前置豁免。它**不建立任何分配路径**：buffer/AS 的资源仍归各自
	// owner（Resources / RtAssembly），执行器不按它 ensure RT、不绑描述符。
	bool resident = false;
	// ── 图属 RT 规格透传（见 RgAttachmentDesc 同名字段；仅 offscreen/depthOffscreen 非默认）──
	// 消费方 = 执行器 RT 装配（`rtSpecFor` 转成 `RtAttachmentSpec`）。默认值 = 老四参路径
	// 逐位不变（单 mip、默认 usage、一个全 mip sampled 描述符）。
	uint32_t mipLevels = 1;
	vk::ImageUsageFlags usage{};
	std::vector<RgAttachmentDescriptorDesc> descriptors;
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
	// **mip 子资源范围长度**（默认 1 = 单 mip 附件逐位不变；多 mip 附件 = 该附件的
	// `mipLevels`）。`materializeBarrier` 把它写进 `subresourceRange.levelCount`：只对 mip 0
	// 发布局转换而消费方采全 mip 链（如 EVSSM 矩图 / Hi-Z）会让其余 mip 的布局留在旧态，
	// VVL 报 layout mismatch（`evssm_moments` 的 READ 边正是这条）。
	uint32_t levelCount = 1;
	// oldLayout 来源：true = eUndefined（帧首丢弃）；false = 执行器追踪布局
	// （帧首 = 上帧末；帧内 = 本帧上一条针对同 attachment 的计划的 newLayout）
	bool oldLayoutDiscard = false;
	vk::ImageLayout newLayout = vk::ImageLayout::eUndefined;
	vk::PipelineStageFlags2 srcStage = {};
	vk::PipelineStageFlags2 dstStage = {};
	vk::AccessFlags2 srcAccess = {};
	vk::AccessFlags2 dstAccess = {};
};

/**
 * 一条**全局内存屏障**的语义计划（`vk::MemoryBarrier2` 的四个掩码 + 归因名）：
 * 非 image、非句柄——它挡的是「某阶段对任意资源的访问」这条执行/可见性序，没有 layout、
 * 没有 buffer/image 句柄要执行器解析。
 *
 * 当前唯一客户 = **AS build → compute ray query**（P3b 第一半：发射权从 `RtAssembly` 切给
 * 图/执行器）。为什么它必须归图：消费者是图内的一条 pass（首个 `scene_tlas/asRead` 读者），
 * 只有图知道那个 pass 是哪一个、排在哪；模块在图外录制，发不出"恰在读者之前"这条命令。
 * 其余 AS 边（build→copy、copy→compute）仍归模块：它们夹在 build / copy **命令之间**，
 * 图插不进去。
 *
 * 掩码来源见装配层的派生点（`render_graph_assembly_impl.cppm`）：直接消费
 * `OffGraphSync::syncUsageMasks`，不在图侧重抄一份。
 */
export struct RgMemoryBarrierPlan {
	vk::PipelineStageFlags2 srcStage = {};
	vk::AccessFlags2 srcAccess = {};
	vk::PipelineStageFlags2 dstStage = {};
	vk::AccessFlags2 dstAccess = {};
	std::string reason;  ///< 归因名（日志 / 帧末对账指路用；不参与发射）
};

/**
 * 一条**图外声明的内存屏障**：在 `beforePass` 这个 pass 之前发射 `plan`。
 *
 * 与已退役的图外图像消费者声明同族但不同轴：那条声明"谁读哪张图、要什么
 * 布局"，由编译器推导图像转换；本条直接把四个掩码交给执行器（没有资源名可解析）。
 * `beforePass` 必须**恰好命中一个** pass（缺 / 多 = 编译期错误，不静默挑一个）。
 */
export struct RgExternalMemoryBarrier {
	std::string beforePass;     ///< 锚点 pass 名（必须恰好命中一个）
	RgMemoryBarrierPlan plan;   ///< 要在该 pass 前发射的屏障
};

/**
 * 一条 **buffer 屏障**的语义计划（`vk::BufferMemoryBarrier2` 的四个掩码 + 资源名 + 归因名）：
 * 执行器按 `buffer` 名字向 buffer 句柄注册表解析出句柄，再物化成 `BufferMemoryBarrier2`。
 *
 * 与 `RgMemoryBarrierPlan` 的区别 = **带资源名**：全局内存屏障挡「任意资源的访问序」，本档只挡
 * 一枚 buffer（典型边 = 拷贝写 → shader 读）。计划**不持句柄**：句柄归资源 owner，buffer 重建
 * 时句柄会变，图在编译期只认识名字；字节数仍由 `registerBufferAttachment` 那张表回答。
 *
 * 当前唯一客户 = ReSTIR DI 灯 buffer 的 copy→shader read（P3b-BUF 第一刀）。pre barrier
 * （上一帧读 → 本帧 copy）仍归模块：图不知道上一帧的读者是谁。
 */
export struct RgBufferBarrierPlan {
	std::string buffer;  ///< buffer 注册名（执行器按名解析句柄，见 registerBufferHandle）
	vk::PipelineStageFlags2 srcStage = {};
	vk::AccessFlags2 srcAccess = {};
	vk::PipelineStageFlags2 dstStage = {};
	vk::AccessFlags2 dstAccess = {};
	std::string reason;  ///< 归因名（日志 / 帧末对账指路用；不参与发射）
};

/**
 * 一条**图外声明的 buffer 屏障**：在 `beforePass` 这个 pass 之前发射 `plan`。
 *
 * 与 `RgExternalMemoryBarrier` 同族（纯计划、编译期只做锚点校验），区别 = plan 带 buffer 名，
 * 句柄由执行器在录制期解析。`beforePass` 必须**恰好命中一个** pass（缺 / 多 = 编译期错误），
 * buffer 名不得为空。
 */
export struct RgExternalBufferBarrier {
	std::string beforePass;       ///< 锚点 pass 名（必须恰好命中一个）
	RgBufferBarrierPlan plan;     ///< 要在该 pass 前发射的屏障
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
 * computeWorkgroup/computeSizeSource/computeGroups = compute pass 的 dispatch 参数
 *（仅 kind=compute 有值，其余档 = 默认值）。
 */
export struct RgPassPlan {
	std::string name;
	RgPassKind kind = RgPassKind::drawMesh;
	std::string state;
	// S4.5：条目变体名（空 = 用 state）。`state` 仍是基础 RenderState，执行器用它取动态状态；
	// drawLight 的全屏条目按本字段查 `fullscreenPipelineIdx`。
	std::string entryState;
	std::string drawSource;
	std::vector<RgBarrierPlan> barriers;  // 本 pass 前发射（单 DependencyInfo 批量）
	// 本 pass 前发射的**全局内存屏障**（非 image / 非句柄；当前唯一客户 = AS build →
	// compute ray query，见 `RgMemoryBarrierPlan`）。执行顺序**固定**：先 `barriers`
	//（图像布局转换），后本字段，再 `bufferBarriers`（见字段尾），再进 pass 工作。
	// 多条合并进一个 `vk::DependencyInfo`（每 pass 至多一条 `vkCmdPipelineBarrier2`）。
	std::vector<RgMemoryBarrierPlan> memoryBarriers;
	std::array<uint32_t, 4> viewport{0u, 0u, 0u, 0u};  // 见 RgPassDesc::viewport（{0,0,0,0} = 跟随渲染区域）
	std::vector<RgAttachmentPlan> colors;  // 顺序 = Lua outputs 中 colorWrite 序 = color index
	std::optional<RgAttachmentPlan> depth;
	std::optional<RgAttachmentSlot> blitSource;
	std::optional<RgAttachmentSlot> blitTarget;
	// compute 档透传（渲染图 compute pass 档第一刀）：workgroup = RgComputeDesc::workgroup
	// 原样；sizeSource = sizeFrom 解析出的 slot（执行器按它现取 extent，图不猜尺寸）。
	// 档位由 RgComputeDesc::dispatch 原样透传，执行器按它三分支（不再按字段反推）：
	//  ① imageExtent：sizeSource 指向 sizeFrom 的图像写、computeGroups 全 0、workgroup 生效；
	//  ② explicitGroups：computeGroups = 编译期组数、sizeSource = kRgNoAttachment，
	//     workgroup 仅为 schema 一致性透传、执行器不消费；
	//  ③ bodyOwned：computeGroups = {0,0,0}、sizeSource = kRgNoAttachment，执行器传占位组数，
	//     组数/dispatch 由节点体决定（body 须 ownsDispatch()==true），图像 barrier 仍由图发。
	//  非 compute pass：四者恒 imageExtent / {0,0,0} / kRgNoAttachment / {0,0,0}
	//  （判据 = 出厂图逐位不变 + 单测）。
	RgComputeDispatch computeDispatch = RgComputeDispatch::imageExtent;
	std::array<uint32_t, 3> computeWorkgroup{0u, 0u, 0u};
	RgAttachmentSlot computeSizeSource = kRgNoAttachment;
	std::array<uint32_t, 3> computeGroups{0u, 0u, 0u};
	// 本 pass 前发射的 **buffer 屏障**（每条目一枚 `vk::BufferMemoryBarrier2`，按
	// plan.buffer 向句柄注册表解析；多条合并进一个 `vk::DependencyInfo`）。固定执行序：
	// `barriers`（图像）→ `memoryBarriers`（全局内存）→ 本字段 → pass 工作。
	// 字段放在结构体末尾 = 只追加，不改既有字段的声明序（聚合初始化零改动）。
	std::vector<RgBufferBarrierPlan> bufferBarriers;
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
 * FSR 三个输入附件的解析结果（L2）——「FSR 接得起来」里**纯图事实**的那一半。
 *
 * 🔴 `complete()` 是装配层 `computeFsrUsable` 与 `registerFsrBody`（阶段 1 前是
 * `Renderer::initFsr`）**唯一共享的判据**：收口前两处各写一份条件集（4 条 vs 3 条，且色
 * 输入那半漏了 `ao_applied` 档），漂移的代价按原注释是「垃圾画面且不指名」。现在共享的
 * 不是函数名而是**判据本体**。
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
 * SSGI 阶段 4（批 4B）时域/空间滤波链的 RT 槽聚合：`ssgi_temp` / `ssgi_guide` /
 * `ssgi_filtered` 走 storage 双槽，`ssgi_hist` / `ssgi_guide_hist` 走 history 单采样槽 +
 * 当前 generation（`historyGenerationAdvanced` 的换代判据基准）。
 */
export struct SsgiTemporalSlots {
	RtgiStorageTarget temp;       ///< ssgi_temp sampled + storage
	RtgiStorageTarget guide;      ///< ssgi_guide sampled + storage
	RtgiStorageTarget filtered;   ///< ssgi_filtered sampled + storage
	RtgiHistoryTarget hist;       ///< ssgi_hist 采样槽 + generation
	RtgiHistoryTarget guideHist;  ///< ssgi_guide_hist 采样槽 + generation
};

}  // namespace Knodax
