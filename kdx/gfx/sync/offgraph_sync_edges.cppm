module;
// 边表数据面单独成分区：`:impl` 加完 C1 三条边后 496/500 代码行贴线，按项目硬规矩"贴着
// 上限按职责拆"把它搬出来。这里的职责 = **边表的唯一真相源**（纯数据 + 访问器），
// 与 `:impl` 的"usage 词表物化 / 命令发射 / 帧末对账"是两种失效形态：表错了是"申报本身错"，
// 发射错了是"申报对但没发"，对账读的是同一张表，混在一个文件里最容易被顺手改对一边。
module offgraph_sync:edges;

import offgraph_sync;  // clang 不给分区 impl unit 隐式 import 主接口——必须显式
import kdxstd;

namespace Knodax {

namespace {

/**
 * 边表（唯一真相源的数据面；`syncEdgeDesc` 只是它的访问器）。
 *
 * 顺序必须与 `RgSyncEdgeId` 逐行对齐。表长 = 枚举 `count` 是编译期绑定，但**少写一行不会
 * 编译失败**（剩余元素值初始化成空 name）⟹ 真正的护栏是单测「边表逐条钉死」：它按每个
 * 边 id 断言 name 与四条掩码，漏行会红在"name 是空的"上（`REQUIRE` 还钉住了行数）。
 *
 * 为什么住文件作用域而不是函数内 `static`：表有 24 行 × 6 字段，塞进访问函数会让它因为
 * **数据**而不是逻辑撞上函数长度红线；把表拆成两个函数更糟——「顺序与枚举逐行对齐」这条
 * 契约就会跨两个函数体，比一个长函数更难核对。
 */
constexpr std::array<RgSyncEdgeDesc, static_cast<size_t>(RgSyncEdgeId::count)> kEdgeTable = {
	RgSyncEdgeDesc{
		.name = "evssm_moments_chain",
		.scope = RgSyncScope::executionOrder,
		.src = RgSyncUsage::computeWrite,
		.dst = RgSyncUsage::computeReadWrite,
		.gate = RgSyncGate::evssm,
		// 默认 1；真实次数 = mipLevels−1，由 `EvssmShadow` 构造期 `expectCount` 覆写
		// （构造期而不是录制期：录制期申报 = 自己出题自己答，判据会自证）。
		.expectedPerFrame = 1,
	},
	// —— IzbShadow（B1b 第二刀）。13 条全是 buffer 档：句柄由发射点给（词表不持资源）。
	// ②③④⑤⑦⑧ 的编号沿用 `recordFrame` 里的注释序号，红了能直接对着那段代码读。
	RgSyncEdgeDesc{
		.name = "izb_head_prior_to_clear",
		.scope = RgSyncScope::buffer,
		.src = RgSyncUsage::priorAccessWideCs,
		.dst = RgSyncUsage::allCommandsWrite,
		.gate = RgSyncGate::izb,
	},
	RgSyncEdgeDesc{
		.name = "izb_head_clear_to_create",
		.scope = RgSyncScope::buffer,
		.src = RgSyncUsage::allCommandsWrite,
		.dst = RgSyncUsage::computeWrite,
		.gate = RgSyncGate::izb,
	},
	RgSyncEdgeDesc{
		.name = "izb_head_create_to_prime",
		.scope = RgSyncScope::buffer,
		.src = RgSyncUsage::computeWrite,
		.dst = RgSyncUsage::computeRead,
		.gate = RgSyncGate::izb,
	},
	// 与上一条 masks **逐位相同**，但资源不同（nodes）。刻意不并成一条 expected=2 的边：
	// 并了以后"漏了 nodes 那条"只会报"少发一次"，而分开两条直接点名是哪个资源。
	RgSyncEdgeDesc{
		.name = "izb_nodes_create_to_prime",
		.scope = RgSyncScope::buffer,
		.src = RgSyncUsage::computeWrite,
		.dst = RgSyncUsage::computeRead,
		.gate = RgSyncGate::izb,
	},
	RgSyncEdgeDesc{
		.name = "izb_mask_prior_to_clear",
		.scope = RgSyncScope::buffer,
		.src = RgSyncUsage::priorAccessWideGfx,
		.dst = RgSyncUsage::allCommandsWrite,
		.gate = RgSyncGate::izb,
	},
	RgSyncEdgeDesc{
		.name = "izb_mask_clear_to_pass",
		.scope = RgSyncScope::buffer,
		.src = RgSyncUsage::allCommandsWrite,
		.dst = RgSyncUsage::graphicsReadWrite,
		.gate = RgSyncGate::izb,
	},
	RgSyncEdgeDesc{
		.name = "izb_dump_head",
		.scope = RgSyncScope::buffer,
		.src = RgSyncUsage::computeWrite,
		.dst = RgSyncUsage::transferRead,
		.gate = RgSyncGate::izbDump,
	},
	RgSyncEdgeDesc{
		.name = "izb_dump_nodes",
		.scope = RgSyncScope::buffer,
		.src = RgSyncUsage::computeWrite,
		.dst = RgSyncUsage::transferRead,
		.gate = RgSyncGate::izbDump,
	},
	RgSyncEdgeDesc{
		.name = "izb_dump_mask",
		.scope = RgSyncScope::buffer,
		.src = RgSyncUsage::graphicsWrite,
		.dst = RgSyncUsage::transferRead,
		.gate = RgSyncGate::izbDump,
	},
	RgSyncEdgeDesc{
		.name = "izb_dump_staging_to_host",
		.scope = RgSyncScope::buffer,
		.src = RgSyncUsage::transferWrite,
		.dst = RgSyncUsage::hostRead,
		.gate = RgSyncGate::izbDump,
	},
	RgSyncEdgeDesc{
		.name = "izb_head_to_mask_pass",
		.scope = RgSyncScope::buffer,
		.src = RgSyncUsage::computeWrite,
		.dst = RgSyncUsage::graphicsRead,
		.gate = RgSyncGate::izbMaskSegment,
	},
	RgSyncEdgeDesc{
		.name = "izb_nodes_to_mask_pass",
		.scope = RgSyncScope::buffer,
		.src = RgSyncUsage::computeWrite,
		.dst = RgSyncUsage::graphicsRead,
		.gate = RgSyncGate::izbMaskSegment,
	},
	RgSyncEdgeDesc{
		.name = "izb_mask_to_light",
		.scope = RgSyncScope::buffer,
		.src = RgSyncUsage::graphicsWrite,
		.dst = RgSyncUsage::graphicsRead,
		.gate = RgSyncGate::izbMaskSegment,
	},
	// —— GpuCull（B1b 第三刀）。6 条 buffer 档 + 2 条无句柄执行序档（heap 与 host 读回
	// 都不是"某个 buffer 的序"）。发射点 = `GpuCull::recordCullPass` / `recordFanoutDispatch`。
	// ① heap：host 写 heap 条目 → 本 CB 之后所有图形阶段对 heap 的读。宽档 `heapReadWide`
	//    的成因见 usage 表；scope 必须是 executionOrder——heap 不是 buffer，交不出句柄。
	RgSyncEdgeDesc{
		.name = "cull_heap_host_to_reads",
		.scope = RgSyncScope::executionOrder,
		.src = RgSyncUsage::hostWrite,
		.dst = RgSyncUsage::heapReadWide,
		.gate = RgSyncGate::cull,
	},
	// ② scene data 拷贝**前**的跨帧 + 跨 CB 依赖（宽档 `priorAccessSceneData` 的成因见
	//    usage 表；现场推理逐字留在 gpu_cull_impl.cppm 的发射点注释里）。
	RgSyncEdgeDesc{
		.name = "cull_scene_prior_to_copy",
		.scope = RgSyncScope::buffer,
		.src = RgSyncUsage::priorAccessSceneData,
		.dst = RgSyncUsage::transferWrite,
		.gate = RgSyncGate::cull,
	},
	// ③ 拷贝落定 → 图形阶段读（compute 经对象矩阵表读，dst 给 AG/ShaderRead）
	RgSyncEdgeDesc{
		.name = "cull_scene_copy_to_reads",
		.scope = RgSyncScope::buffer,
		.src = RgSyncUsage::transferWrite,
		.dst = RgSyncUsage::graphicsRead,
		.gate = RgSyncGate::cull,
	},
	// ④ 序列 CPU 基值拷入 → cull dispatch 读 meshCmd.x（P3：保留 CPU 隐藏预置 0）并写回
	//    meshCmd.x（WAR/WAW/RAW 都要挡住，dst = 既读又写）
	RgSyncEdgeDesc{
		.name = "cull_seq_upload_to_create",
		.scope = RgSyncScope::buffer,
		.src = RgSyncUsage::transferWrite,
		.dst = RgSyncUsage::computeReadWrite,
		.gate = RgSyncGate::cull,
	},
	RgSyncEdgeDesc{
		.name = "cull_seq_write_to_readback",
		.scope = RgSyncScope::buffer,
		.src = RgSyncUsage::computeWrite,
		.dst = RgSyncUsage::transferRead,
		.gate = RgSyncGate::cull,
	},
	// 与上一条 masks **逐位相同**，但资源不同（count）。刻意不并成一条 expected=2 的边：
	// 并了以后"漏了 count 那条"只会报"少发一次"，而分开两条直接点名是哪个资源
	// （先例 = izb_head_create_to_prime / izb_nodes_create_to_prime）。
	RgSyncEdgeDesc{
		.name = "cull_count_write_to_readback",
		.scope = RgSyncScope::buffer,
		.src = RgSyncUsage::computeWrite,
		.dst = RgSyncUsage::transferRead,
		.gate = RgSyncGate::cull,
	},
	// ⑥ 读回拷贝落定 → host 读 mapped 内存。无句柄：host 侧读的是 map 出来的主机内存，
	//    给 buffer 句柄反而把"host 可见性"这件事表达窄了（原代码也是 MemoryBarrier2）。
	RgSyncEdgeDesc{
		.name = "cull_readback_to_host",
		.scope = RgSyncScope::executionOrder,
		.src = RgSyncUsage::transferWrite,
		.dst = RgSyncUsage::hostRead,
		.gate = RgSyncGate::cull,
	},
	// ⑤.5 静态 DGC 流：基础序列 compute 写 → fanout dispatch 既读又写（写全 (i,j) 行）。
	// 🔴 挂**自己的子门** `cullFanout`（= cull 且流已建）：`recordFanoutDispatch` 只在
	//    `nEntryStreams > 0` 时被调，挂在父门上会让"没建流的 cull 档"帧末假阳性。
	RgSyncEdgeDesc{
		.name = "cull_seq_fanout_chain",
		.scope = RgSyncScope::buffer,
		.src = RgSyncUsage::computeWrite,
		.dst = RgSyncUsage::computeReadWrite,
		.gate = RgSyncGate::cullFanout,
	},
	// ===== 以下 4 条 = MeshletCullService（批次 B2-4②）=====
	// (a) 原代码把 heap 序与 scene data 序**并进一条 global**（§7.1 勘察里点名的第三处异形）。
	// 迁移取「合并档」而不是 entries 分层：src/dst 各用一个具名宽原子（两个生产者 / 两个消费者
	// 各占一位 access），于是仍然是一条 `VkMemoryBarrier2`、掩码逐位同原代码。
	// 🔴 为什么这条只能是**无句柄执行序**：dst 里的 `ResourceHeapReadEXT` 作用在描述符堆对象上，
	// 它不是 buffer，给不了句柄（同 `cull_heap_host_to_reads` 的口径）。
	// ⚠ 命令流代价：原「一条命令装三条 barrier」变成三条命令，见 recordMeshletCullDispatch。
	RgSyncEdgeDesc{
		.name = "meshlet_heap_scene_to_compute",
		.scope = RgSyncScope::executionOrder,
		.src = RgSyncUsage::hostAndCopyWrite,
		.dst = RgSyncUsage::computeReadWithHeap,
		.gate = RgSyncGate::meshlet,
	},
	// (b) scene data 拷入 → compute 读对象矩阵表。`emit` 的 buffer 重载走 VK_WHOLE_SIZE，
	// 原代码写的是 `kSceneDataBytes`；等价性出处 = scene_data.cppm 里 buffer 创建处
	// `info.size = kSceneDataBytes`（逐字节等价；真变大时 WHOLE 只会更宽 = 过度同步，不是漏同步）。
	// 🔴 条件发射（scene buffer 缺位）不挂子门，理由逐字写在 `RgSyncGate::meshlet` 的注释里。
	RgSyncEdgeDesc{
		.name = "meshlet_scene_copy_to_compute",
		.scope = RgSyncScope::buffer,
		.src = RgSyncUsage::transferWrite,
		.dst = RgSyncUsage::computeRead,
		.gate = RgSyncGate::meshlet,
	},
	// (c) 标志表**写前**依赖（跨帧 WAR/WAW）。资源与下一条相同、方向不同，故是两条边：
	// 并成一条 expected=2 会让"漏发写前那条"只报"少发一次"而说不出是哪个方向
	// （同款取舍见 izb_head/nodes 与 cull_seq/count 那两对）。
	RgSyncEdgeDesc{
		.name = "meshlet_visible_prior_to_write",
		.scope = RgSyncScope::buffer,
		.src = RgSyncUsage::priorAccessGfxCsReadWrite,
		.dst = RgSyncUsage::computeWrite,
		.gate = RgSyncGate::meshlet,
	},
	// compute 写标志 → mesh shader 读（消费方 = meshlet.mesh.slang binding 21 的早退）。
	// dst 用 `graphicsRead`（AG）而不是 fragment 阶段：MeshShaderStage 含在 AllGraphics 里，
	// 而本层没有"mesh 阶段"这个原子——少给一档 = mesh 读到上一帧的标志（边界簇闪烁）。
	RgSyncEdgeDesc{
		.name = "meshlet_visible_write_to_mesh",
		.scope = RgSyncScope::buffer,
		.src = RgSyncUsage::computeWrite,
		.dst = RgSyncUsage::graphicsRead,
		.gate = RgSyncGate::meshlet,
	},
	// ===== 以下 2 条 = TLAS 逐帧 refit（门 `rtgi.dynamic_tlas`）=====
	// ⚠ build→ray query 那条已切给图（P3b 第一半）：执行器按 `RgPassPlan::memoryBarriers`
	// 在首个 asRead 读者 pass 前发，本表不再有它（也没有第二份发射点 = 双发）。
	// ① host 直写的实例数组 → AS 构建读它。🔴 **为什么是无句柄执行序而不是 buffer 档**：buffer 档
	// 的 `emit` 走 `VK_WHOLE_SIZE`，而这里要挡的**汇**不只有那块 buffer——构建同时读实例数组、
	// scratch、并写 dst AS，三种资源一条 barrier 挡不住三个句柄；给一条全局序（src 只有 Host/HostWrite
	// 一位）反而**不比真实访问宽**（同 `cull_heap_host_to_reads` 的口径：拿不出唯一句柄就走执行序）。
	RgSyncEdgeDesc{
		.name = "tlas_instances_host_to_build",
		.scope = RgSyncScope::executionOrder,
		.src = RgSyncUsage::hostWrite,
		.dst = RgSyncUsage::asBuildInputRead,
		.gate = RgSyncGate::tlasRefit,
	},
	// ② 跨帧的 scratch / dst AS 复用（上一帧那次构建 → 本帧这次）。src 给 READ|WRITE 而不是只给
	// WRITE：scratch 是构建器**既读又写**的资源，本帧的构建对上一帧的构建同时是 WAR 与 WAW
	// （口径同 `priorAccessGfxCsReadWrite`：只给读会漏 WAW、只给写会漏 WAR）。
	// ⚠ 这条与"帧槽 ring"是**两条独立机制**，不是冗余：ring 管的是 host 写 vs 同槽上一帧的读
	// （barrier 管不到 host），这条管的是**跨槽**两次构建共用队列执行序。
	RgSyncEdgeDesc{
		.name = "tlas_scratch_prior_to_build",
		.scope = RgSyncScope::executionOrder,
		.src = RgSyncUsage::asBuildReadWrite,
		.dst = RgSyncUsage::asBuildReadWrite,
		.gate = RgSyncGate::tlasRefit,
	},
	// ===== 以下 2 条 = C2a previous TLAS copy ring（同门 `tlasRefit`）=====
	// ③ 本帧 build 写主 TLAS → copy 读它。缺它 = clone 可能拿到上一帧的内容，而 copy
	//    是 API 命令、VVL 不一定报，症状是"上一帧几何查不到"却毫无提示。
	RgSyncEdgeDesc{
		.name = "tlas_build_to_copy",
		.scope = RgSyncScope::executionOrder,
		.src = RgSyncUsage::asBuildWrite,
		.dst = RgSyncUsage::asCopyRead,
		.gate = RgSyncGate::tlasRefit,
	},
	// ④ copy 写 previous 槽 → 后续 ray query 读它。C2a 没有消费者，但账必须先对：
	//    否则 C2b 接上 g_prevTlas 时读到的是一条不存在的依赖，画面照常、只是 DI 纠正静默用旧几何。
	RgSyncEdgeDesc{
		.name = "tlas_copy_to_compute",
		.scope = RgSyncScope::executionOrder,
		.src = RgSyncUsage::asCopyWrite,
		.dst = RgSyncUsage::computeReadAs,
		.gate = RgSyncGate::tlasRefit,
	},
	// ===== 以下 3 条 = 骨骼动画 C1 动态 BLAS refit =====
	// ① CPU 蒙皮 positions 写进 host-visible ring → AS_BUILD 读它。掩码与 TLAS 实例数组那条
	//    逐位相同（同一条 VUID 管的 vertexData / instances.data，见 usage 表 asBuildInputRead）。
	RgSyncEdgeDesc{
		.name = "skinned_pos_host_to_build",
		.scope = RgSyncScope::executionOrder,
		.src = RgSyncUsage::hostWrite,
		.dst = RgSyncUsage::asBuildInputRead,
		.gate = RgSyncGate::skinnedBlas,
	},
	// ② 跨帧 scratch / dst AS 复用（与 tlas_scratch_prior_to_build 同型：构建器对 scratch
	//    既读又写，少 WRITE 漏 WAW、少 READ 漏 WAR）。它同时给"本帧 BLAS 构建 → 随后 TLAS
	//    构建"排了序（dst stage = AS_BUILD），所以不需要再为那条依赖单开一条边。
	RgSyncEdgeDesc{
		.name = "skinned_blas_scratch_prior",
		.scope = RgSyncScope::executionOrder,
		.src = RgSyncUsage::asBuildReadWrite,
		.dst = RgSyncUsage::asBuildReadWrite,
		.gate = RgSyncGate::skinnedBlas,
	},
	// ③ 本帧 UPDATE 写完 BLAS → ray query（compute）读它。与启动期 emitBuildBarrier 同形。
	RgSyncEdgeDesc{
		.name = "skinned_blas_build_to_compute",
		.scope = RgSyncScope::executionOrder,
		.src = RgSyncUsage::asBuildWrite,
		.dst = RgSyncUsage::computeReadAs,
		.gate = RgSyncGate::skinnedBlas,
	},
	// ===== 点光 EVSSM 矩链（I2 Phase 3b；门 `pointEvssm` = 图里有矩链 pass 且本帧有灯入选）=====
	// 级间依赖：第 L 级 downsample 写 mipDst[L]，第 L+1 级把同一个槽当 mipSrc 读（也写 mipDst[L+1]）。
	// dst 给 computeReadWrite（既读又写）而不是只给读：本级对 mipSrc 读、对 mipDst 写，
	// 窄一档就漏掉写侧的 WAW（口径与 evssm_moments_chain 逐字相同）。
	// 应发次数 = mipLevels−1，由 PointEvssmShadow 构造期 expectCount 覆写（不是录制期申报）。
	RgSyncEdgeDesc{
		.name = "point_evssm_moments_chain",
		.scope = RgSyncScope::executionOrder,
		.src = RgSyncUsage::computeWrite,
		.dst = RgSyncUsage::computeReadWrite,
		.gate = RgSyncGate::pointEvssm,
	},
	// ===== 以下 4 条 = VFX 粒子（门 `vfx`）。序号沿用 `VfxSimBody::record` 的注释序。=====
	// ① 上传三张表（transfer write）→ spawn/simulate 经描述符读它们。无句柄执行序而不是
	//    buffer 档：一条 barrier 同时覆盖三张表（三条 copy 之后），拆三份只是多两条命令。
	RgSyncEdgeDesc{
		.name = "vfx_upload_to_sim",
		.scope = RgSyncScope::executionOrder,
		.src = RgSyncUsage::transferWrite,
		.dst = RgSyncUsage::computeRead,
		.gate = RgSyncGate::vfx,
		.expectedPerFrame = 1,
	},
	// ② 粒子池跨帧写前依赖（单份跨 frames-in-flight 共享）：上一帧 draw 读 + simulate 写
	//    → 本帧 spawn 写。src 同时含读与写（WAR/WAW 都要挡，口径同 meshletVisiblePriorToWrite）。
	RgSyncEdgeDesc{
		.name = "vfx_particles_prior_to_sim",
		.scope = RgSyncScope::buffer,
		.src = RgSyncUsage::priorAccessGfxCsReadWrite,
		.dst = RgSyncUsage::computeWrite,
		.gate = RgSyncGate::vfx,
		.expectedPerFrame = 1,
	},
	// ③ spawn 写 → simulate 既读又写同一个粒子池（同帧两 dispatch，dst 必须 RW）。
	RgSyncEdgeDesc{
		.name = "vfx_spawn_to_simulate",
		.scope = RgSyncScope::buffer,
		.src = RgSyncUsage::computeWrite,
		.dst = RgSyncUsage::computeReadWrite,
		.gate = RgSyncGate::vfx,
		.expectedPerFrame = 1,
	},
	// ④ simulate 写 → vfx_draw 的 task/mesh 读（图形阶段，AG/ShaderRead；mesh stage 含在
	//    AllGraphics 里，本层没有"mesh 阶段"原子——同 meshlet_visible_write_to_mesh 的口径）。
	RgSyncEdgeDesc{
		.name = "vfx_particles_to_draw",
		.scope = RgSyncScope::buffer,
		.src = RgSyncUsage::computeWrite,
		.dst = RgSyncUsage::graphicsRead,
		.gate = RgSyncGate::vfx,
		.expectedPerFrame = 1,
	},
	// ===== 共享 Hi-Z 深度金字塔（批 1D；门 `hiZ`）=====
	// 级间依赖（掩码逐位同 evssm_moments_chain）：第 L 级 downsample 写 mipDst[L]，第 L+1
	// 级把同一个槽当 mipSrc 读（也写 mipDst[L+1]）。dst 给 computeReadWrite（既读又写）
	// 而不是只给读：本级对 mipSrc 读、对 mipDst 写，窄一档就漏掉写侧的 WAW。
	// 第一级之前那条同时挡 init 写 mip0 → 第一级读。应发次数 = kHiZMipLevels−1，由
	// HiZBuilder 构造期 expectCount 覆写（构造期申报，不是录制期）。
	RgSyncEdgeDesc{
		.name = "hi_z_chain",
		.scope = RgSyncScope::executionOrder,
		.src = RgSyncUsage::computeWrite,
		.dst = RgSyncUsage::computeReadWrite,
		.gate = RgSyncGate::hiZ,
		.expectedPerFrame = 1,
	},
	// ===== 光栅直接光 Tiled 光源剔除（阶段 1 批 1B-1；门 `diTile`）=====
	// `di_tile_cull` compute 写 `di_tile_lights`（storage buffer）→ `light` / `transparent`
	// 的 fragment 读（graphicsRead = AllGraphics/ShaderRead）。buffer 档只剩这一条边，发射点
	// 在批 1B-2 的 `DiTileCullBody`（dispatch 之后、消费 pass 之前）。
	RgSyncEdgeDesc{
		.name = "di_tile_cull_to_readers",
		.scope = RgSyncScope::buffer,
		.src = RgSyncUsage::computeWrite,
		.dst = RgSyncUsage::graphicsRead,
		.gate = RgSyncGate::diTile,
		.expectedPerFrame = 1,
	},
};  // kEdgeTable

}  // namespace

/** 按边 id 查静态描述（契约与"为什么这张表是唯一真相源"→ `offgraph_sync.cppm` 的同名声明）。 */
const RgSyncEdgeDesc& syncEdgeDesc(RgSyncEdgeId id) {
	return kEdgeTable[syncEdgeIndex(id)];
}

}  // namespace Knodax
