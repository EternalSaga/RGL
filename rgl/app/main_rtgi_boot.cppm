module;
#include <entt/entt.hpp>   // entt::registry（场景视图 + ctx）
#include <glm/glm.hpp>     // glm::dvec3（RT 原点）
#include <fmt/format.h>    // 装配期 fail-fast 消息

// 入口模块 main 的 **RTGI 启动期驱动分区**（module main:rtgi_boot;）。
//
// ## 这条缝按什么切（为什么不是"main:impl 满了就找一块搬"）
// 「RTGI 门开时按固定时序驱动四个 RTGI 模块」是一整条**生命周期阶段**：读 registry/资产表/配置
// 的事实 → 调 `RtAssembly` / `RtgiProbe` / `RtGt*` / `RtgiBake` → 失败即抛（启动期 fail-fast）。
// 它不参与"进程怎么活起来"的主启动流（窗口/设备/交换链/图/后端装配），也不参与 `main:rtgi` 的
// **数据整形**（实例颜色/几何/MASK 表：只吃 registry/AssetTable 吐烘焙输入）。三者失效形态不同：
// 这里坏 = 时序接错 / 门开却没跑 / 多减一次原点；`main:rtgi` 坏 = 表与实例不同序；`main:impl`
// 坏 = 启动顺序。所以搬到这里而不是往 `main:rtgi` 里加（那会让一个"数据准备"模块偷偷背驱动流）。
//
// ## 债-164 的核心事实（本分区每个函数都吃它）
// `RtAssembly::rtOrigin()` = 构建 TLAS 那一刻的相机位置（绝对层 double）。TLAS 实例矩阵与**所有**
// 光追消费者的射线/AABB 都必须减同一个原点——本分区是"取一次、分发给四个消费者"的唯一落点。
// 任何新增光追消费者若绕过这里自己取相机，就会与 TLAS 差一个平移而画面照样"看着像对的"。
module main:rtgi_boot;

import main;  // 分区 impl 单元显式 import 主接口（clang 不给隐式）
import :rtgi;  // collectRtgiInstanceColors / Materials / Geometries / Masks（数据整形分区）
import :rtgi_emissive;  // runRtgiEmissiveBake（自发光探针场启动期驱动）
import :skinned_boot;  // 骨骼动画 C1：动态 BLAS 启动装配 + 准入合同（独立生命周期阶段，见该分区文件头）
import rlstd;
import scene_context;  // MeshRef / MaterialRef / Transform / Camera / NextObjectSlot / RtgiTlasSnapshot
import asset_table;    // MeshAsset::vertexBuffer / MaterialAsset::baseColor
import rt_assembly;    // RtAssembly / BlasInput / TlasInstanceDesc
import rtgi_probe;     // RtgiProbe / RtgiProbeInput
import rtgi_surface_probe;  // RtgiSurfaceProbe / RtgiSurfaceProbeInput（表面探针阶段 1 播种）
import rtgi_surface_bake;   // RtgiSurfaceBake / RtgiSurfaceBakeInput（表面探针阶段 2 SH9 烘焙）
import rtgi_surface_consume;  // 表面探针阶段 3：buildSurfaceConsumeLookup / countSurfaceConsumeHoles
                              // / 生成物类型（installRtgiSurfaceBuffers 的入参元素类型）
import rt_gt;          // RtGt / RtGtInput / RtGtSkyInput / RtGtBounceInput / RtGtPixel / GtDirectService
import rt_gt_sky_math; // packGtDirections / packGtBounceColors（逐像素 direct 的表打包）/
                       // packGtSkyProbes（表面档把内存探针表装成 GPU 探针记录）
import rt_gt_sky_types_generated;  // RtGtSkySample / RtGtDirection（表元素契约）
import rtgi_bake;      // RtgiBake / RtgiBakeInput / RtgiGridParams / gridGoldenRay / kGridRayMultiplier
import rtgi_specular_bake;  // C2c：镜面探针 atlas 烘焙（复用同一 RtgiBakeInput 快照）
import camera;  // 机位 / farPlane（探针与网格烘焙同源）
import coordinate_rebase;  // toRelative：全仓唯一那条「绝对 → 相对」减法
import coordinate_space;   // Origin<SpaceRt>（债-219 刀B：RT 原点身份显式写进 ctx 两处）
import render_list;        // fillLightData（Light → GpuLight 的唯一换算点，逐帧前向同一份）
import frame_draw_list;    // FrameDrawList（fillLightData 的出参载体；只取灯数组那几格）
import rtgi_tlas_instances;  // collectTlasInstances（启动与逐帧 refit 共用的那份遍历）
import vk_device;            // DeviceContext（读 rtgiEnabled 的**生效**值，不是配置请求值）
import vk_renderer;          // Renderer（setTlasRefitService 的挂载目标）
import runtime_config;
import scene_config;
import vkerror;  // Error::describe（装配失败的 fail-fast 消息）
import VmaRaii;  // VmaBuffer::getDeviceAddress（BLAS 的顶点/索引地址）
import rllogger;
import timing_util;  // steadyNowNs / toMs（阶段 3 汇总行的耗时口径，先例 rtgi_surface_bake:impl）

namespace RGL {

/**
 * RTGI 批 1 刀 5b：门开时给资产表里每个网格资产建一枚 BLAS（契约见 main.cppm 声明处）。
 *
 * 逐资产的地址口径（🔴 本函数唯一容易错的地方）：`MeshAsset::vertexBuffer` 是所在 **16MB 拼接块**的
 * 共享 buffer，`vertexOffset` 才是本 primitive 在块内的字节偏移 ⟹ 顶点基址必须两者相加。按整块算
 * 不会编译失败、也不会让 VVL 出声，只是同一块里所有 primitive 的 AS **全部指向第一个**——症状要到
 * 批 2 有消费者才看得见，那时已经没人怀疑得到这里。
 *
 * 索引：`indexBuffer` 有值 = 带索引（当前模型路恒 `nullopt`，索引路径为通用能力保留），
 * `nullopt` = 去索引展开（glTF 加载期同形）；
 * 索引元素个数直接取 `MeshAsset::indexCount`（上传方按数据源给），**不在这里按三角形数反推**。
 * 三角形数/步长/顶点数一律取 `MeshAsset` 的现成字段（RTGI 批 1 前序刀刚补的旁路信息），不在这里推。
 */
void buildSceneBlas(RtAssembly& rtAssembly, const AssetTable& assets) {
	for (uint32_t id = 0; id < assets.meshSize(); ++id) {
		const auto& mesh = assets.get(id);
		// 🔴 "带不带索引"这件事只认 `indexBuffer`，而索引**个数**读 `indexCount` 字段——两者必须
		// 同起同落，不一致就是资产表自己写坏了（在这里当场炸，而不是让 AS 建出一枚指向空索引的）
		if (mesh.indexBuffer.has_value() != (mesh.indexCount > 0u))
			throw std::runtime_error(fmt::format(
				"rtgi: 网格资产 {} 的索引自相矛盾（buffer={} 元素数={}）", id,
				mesh.indexBuffer.has_value(), mesh.indexCount));
		const bool indexed = mesh.indexBuffer.has_value();
		// 🔴 指定初始化（债-118：位置式聚合初始化让"同类型换序、字段改名、漏项"三件事全部静默不红）
		const BlasInput input{
			.vertexAddress = mesh.vertexBuffer->getDeviceAddress() + mesh.vertexOffset,
			.vertexCount = mesh.vertexCount,
			.vertexStride = mesh.vertexStride,
			.indexAddress = indexed ? mesh.indexBuffer->getDeviceAddress() : 0,
			.indexCount = mesh.indexCount,  // 取字段，不按 triangleCount * 3 反推（理由见 MeshAsset::indexCount）
			.assetId = id,  // TLAS 实例靠它反查这枚 BLAS 的设备地址（批 2 刀 3）
			// label 只进错误消息，两种几何各一枚字面量（够归因到"哪条路"）；必须是静态存活的
			// 字面量——BlasInput::label 是 string_view，在这里拼 std::string 会当场悬空。
			.label = indexed ? "mesh/builtin" : "mesh/model",
		};
		if (auto built = rtAssembly.buildBlas(input); !built)
			throw std::runtime_error(fmt::format("rtgi: 网格资产 {} 建 BLAS 失败：{}", id,
				built.error().describe()));
	}
	// 提交与等待集中在最后一次往返（1591 次构建 ≠ 1591 次 submit）
	if (auto submitted = rtAssembly.submitBuilds(); !submitted)
		throw std::runtime_error(fmt::format("rtgi: BLAS 批量提交失败：{}",
			submitted.error().describe()));
}

/**
 * RTGI 批 2 刀 3：门开时把场景实体接成一枚 TLAS（契约见 main.cppm 声明处）。
 *
 * 实例数组的两条排布事实（都在 `RtAssembly` 那侧，本函数只搬场景事实）：
 *  · 下标 = `MeshRef.objectSlot`（决定 A）——`placeTlasInstances` 里做，三条拒绝也在那儿；
 *  · 世界矩阵 = `Transform::absolute`（**绝对空间**；`buildTlas` 内部经 `toRelative` 减 RT
 *    原点，本函数不自己减——否则第二个调用点会发明第二种相对化次序）。
 *
 * ## 🔴 债-164：RT 原点 = **构建时刻的相机位置**
 * 光追的射线都从相机出发 ⟹ 把实例矩阵与射线锚在相机位置上，两侧都保持小量级（光栅侧的
 * `RenderOrigin` 是另一个消费者，snap 到级联纹素粒度，两者差一个纯平移；对账时显式补上）。
 * 这个原点随 `buildTlas` 记进 `RtAssembly`，由 `rtOrigin()` 交给所有光追消费者。
 *
 * ⚠ 视图与光栅那条**刻意不同**：这里扫 `view<MeshRef, Transform>`（射线打得到 ≠ 画得出来，
 * 无管线条目 / 0 三角形的实体照样进 TLAS），而 `renderListSystem` 扫的是
 * `view<Transform, MeshRef, MaterialRef, CullSphere>` 再加两条守卫。两者的差集不是静默的：
 * 首帧对账的 `光栅未写=` 计数把它读出来（读数进 INFO 行）。
 */
void buildSceneTlas(RtAssembly& rtAssembly, entt::registry& rg, bool enablePreviousRing) {
	// RT 原点在**本函数入口**取一次：之后建的实例矩阵与记进 RtAssembly 的原点必须同源。
	// 相机位置是绝对层 double（`Camera::position`），不是渲染原点（那是 snap 过的另一个消费者）。
	const glm::dvec3 rtOrigin = rg.ctx().get<Camera>().position;
	// 🔴 遍历本体在 `rtgi_tlas_instances`（启动与逐帧 refit 共用同一份，理由见那个模块的头注释）。
	// `nullptr` = 不复合 spin：启动时刻 spin 恒单位阵，而 `dmat4(单位阵) × absolute` 在 IEEE 下
	// **不保证**逐位返回自身（−0.0 会被洗成 +0.0）⟹ 显式走"逐字取 tf.absolute"那一档。
	auto instances = collectTlasInstances(rg, nullptr);
	// C1/C2a：启动期也把动态 BLAS 地址覆盖进去（与逐帧 `Renderer::recordTlasUpdate` 同一处接缝、
	// 同一判据：只认装配表给的非零地址；0 = 走资产表）。门关时 `dynamicBlasAddress` 恒 0，
	// 本循环逐位不变。🔴 C2a 起每 slot 每帧槽一枚 BLAS，启动 TLAS 用**帧槽 0** 那枚
	// （与逐帧用 `frameSlot` 取地址同一条缝，只是这里帧号还没有）。
	for (auto& desc : instances) {
		const uint64_t dyn = rtAssembly.dynamicBlasAddress(desc.objectSlot, 0u);
		if (dyn == 0u)
			continue;
		desc.blasAddress = dyn;
		if (auto* logger = RLLogger::getInstance())
			logger->info("rtgi: TLAS 槽 {}（资产 {}）动态 BLAS 地址覆盖 = {:#x}（非 0 = 本槽走逐帧 refit）",
				desc.objectSlot, desc.assetId, dyn);
	}
	if (auto built = rtAssembly.buildTlas(instances, rtOrigin, enablePreviousRing); !built)
		throw std::runtime_error(fmt::format("rtgi: TLAS 构建失败：{}", built.error().describe()));
	// 决定 B 的快照：读的是 `RtAssembly` 里**真正建进 TLAS 的那一份**（不是上面拼的 desc——
	// 那样对账比的就是"我打算写的"vs"光栅用的"，而 TLAS 里到底有什么仍然没人看过）。
	// 同时记下那份矩阵所在的**空间原点**：对账要拿它与光栅的 RenderOrigin 求差，才能把两份
	// 搬进同一空间（只传零原点 = 假设两个原点相同，而它们差一个 snap 偏移）。
	rg.ctx().emplace<RtgiTlasSnapshot>(RtgiTlasSnapshot{
		.worldBySlot = rtAssembly.tlasWorldMatrices(),
		.origin = Origin<SpaceRt>{rtAssembly.rtOrigin()},
	});
	// 🔴 **债-187**：TLAS 一建成，就把那枚 RT 原点**无条件**交给每帧的 scene data 生产者。
	// `fillRtgiParams` 每帧算 `rtgiGridShift = 渲染原点 − tuning.rtOrigin`，而 `rtgiGridShift` 是
	// **无条件写、按门读**的：消费者 = RTAO / 点光阴影 / 接触阴影 rt 档 / RTGI trace。本行以前**只**在 `runRtgiSurfaceConsume`（门
	// `rtgi.surface_probes_consume`，出厂关）里写 ⟹ 出厂态下它是零值哨兵 ⟹ `rtgiGridShift` 静默
	// 退化成**渲染原点本身** ⟹ 所有吃它的射线原点偏一整枚 `rtOrigin`（实测：用户机位 2 偏
	// 0.0804 单位 ≈ 2.4 m、旧机位偏 0.1523 单位 ≈ 4.5 m）。症状读数与因果 A/B →
	// `docs/contact_shadow_plan.md` §7.2b、台账 债-187。
	// 🔴 **零值只在"根本没有 TLAS"时合法**（门关态 `fillRtgiParams` 拿不到别的原点，写 0 让
	// 门关路径的 scene data 字节可预测）。所以本行必须排在 `buildTlas` 成功之后、且与上面
	// `RtgiTlasSnapshot` 吃**同一枚** `rtAssembly.rtOrigin()`——两处各取一次 = 两个真相源。
	rg.ctx().get<RtgiGridTuning>().rtOrigin = Origin<SpaceRt>{rtAssembly.rtOrigin()};
}

/**
 * RTGI **逐帧 refit TLAS** 的生效接线（门 `rtgi.dynamic_tlas`；契约见 main.cppm 声明处）。
 *
 * 五步，顺序不可换：门关早退（零调用零日志）→ 蕴含核对（不满足 = 抛并点名）→ TLAS 在场核对 →
 * setter + ctx 落生效事实 → INFO 打生效档。口径逐字照 `wireMeshletCull`（同族"装配后挂"）。
 */
void wireRtgiDynamicTlas(entt::registry& rg, RGL::Renderer& renderer,
	const RuntimeConfig& runtime, RtAssembly& rtAssembly) {
	if (!runtime.rtgiDynamicTlas)
		return;  // 门关 = 零调用零日志（Renderer 成员恒 nullptr ⟹ 帧首一条命令都不多、一块显存都不建）
	// 🔴 蕴含关系**硬失败**，不静默回落（理由 → `RuntimeConfig::rtgiDynamicTlas` 声明处）。
	// RTGI 是设备硬前置（旧 rtgi.enabled 门已删），所以剩下唯一可能不满足的是 rtgi.realtime。
	if (!runtime.rtgiRealtime)
		throw std::runtime_error(
			"rtgi: rtgi.dynamic_tlas=true 蕴含 rtgi.realtime —— 后者关 = 没有任何逐帧射线消费者，"
			"refit 纯属白做。要么打开 rtgi.realtime，要么把 dynamic_tlas 关掉：静默回落会让"
			"「动态到底生效没有」无从判断");
	auto* snapshot = rg.ctx().find<RtgiTlasSnapshot>();
	if (snapshot == nullptr)
		throw std::runtime_error(
			"rtgi: rtgi.dynamic_tlas=true 而 registry ctx 里没有 RtgiTlasSnapshot —— "
			"buildSceneTlas 没跑（实体注册期没 MeshRef？），TLAS 根本没建，谈不上 refit");
	// 🔴 **全仓唯一判据点**：下面三行都从这一个决定写。执行器侧（`tlasRefit`）与采集侧
	// （ctx.refitActive）是同一个决定的两个投影，别处再写第三份就是"门开着而没人扫"或"扫了而
	// 没人消费"这两种静默形态的入口。
	// `liveWorld` 指向装配表本体的矩阵表：refit 之后 TLAS 里是当帧那一份，对账不许再读装配期拷贝
	// （生命周期契约两条 → `RtgiTlasSnapshot::liveWorld` 声明处）。
	renderer.setTlasRefitService(&rtAssembly);
	// C1：动态 BLAS 服务与 TLAS refit 同源同值；只有真的建出动态 BLAS 才挂非空指针，
	// 这样 OffGraphSync 的 skinnedBlas 门在"dynamic_tlas 开但场景无蒙皮实例"时保持关
	// （帧末对账不会假报应发 barrier）。门关 / 无蒙皮 = 恒 nullptr ⟹ 帧首零命令。
	renderer.setSkinnedBlasService(
		rtAssembly.dynamicBlasCount() != 0u ? &rtAssembly : nullptr);
	snapshot->refitActive = true;
	snapshot->liveWorld = &rtAssembly.tlasWorldMatrices();
	if (auto* logger = RLLogger::getInstance())
		logger->info("rtgi: 逐帧 refit TLAS 生效档 = on —— 帧首段（逐簇剔除之后、pass 循环之前）对"
					 "**同一句柄**重发实例数组 + AS 构建（mode=eBuild）；实例 {} 枚 / 帧槽 {} 块"
					 "（实例数组 + scratch，惰性分配）/ RT 原点固定为 ({:.3f}, {:.3f}, {:.3f})"
					 "（本刀不随相机走）",
			rtAssembly.tlasWorldMatrices().size(), RGL::kTlasFrameSlots, rtAssembly.rtOrigin().x,
			rtAssembly.rtOrigin().y, rtAssembly.rtOrigin().z);
}

/**
 * RTGI 批 2 刀 4：门开时跑一次启动期 ray query 命中探针（契约见 main.cppm 声明处）。
 *
 * 🔴 债-164：射线住 **RT 原点空间**——eye/target 都先经 `coordinate_rebase::toRelative`
 * （double 域）减 `rtAssembly.rtOrigin()`，与 TLAS 实例矩阵同一个原点（不再有一条"绝对空间
 * 射线"的特殊路）。`rtOrigin` 同时进输入：闭式判据的地面是**绝对层** y=0，探针要用它把相对
 * eyeY 换回绝对层才有期望值（`RtgiProbeInput::rtOrigin` 的注释）。
 *
 * 探针网格用接口固定常数（kProbeWidth×kProbeHeight），不吃渲染分辨率（探针是调试面，动它不动锚）。
 */
void runRtgiProbe(RtgiProbe& probe, const RtAssembly& rtAssembly, entt::registry& rg) {
	const auto& camera = rg.ctx().get<Camera>();
	const glm::dvec3 rtOrigin = rtAssembly.rtOrigin();
	// 点形态的 toRelative 返回 float（与射线 buffer 的精度同档）：减法在 double 域做完才收窄，
	// 这里只是把结果装回 dvec3 过输入结构——不许在 float 里手写 `eye - origin`。
	const glm::dvec3 eye = glm::dvec3(toRelative(camera.position, rtOrigin));
	const glm::dvec3 target = glm::dvec3(toRelative(camera.target, rtOrigin));
	// 🔴 指定初始化（债-118，同 buildSceneBlas 那条理由：位置式聚合初始化让"同类型换序"静默不红）
	const RtgiProbeInput input{
		.tlasAddress = rtAssembly.tlasDeviceAddress(),
		.tlasSize = rtAssembly.tlasSize(),
		.eye = eye,       // RT 原点空间（已减 rtOrigin）
		.target = target,  // RT 原点空间（已减 rtOrigin）
		.fovRadians = camera.fov,
		.tMax = camera.farPlane,
		.instanceCount = static_cast<uint32_t>(rtAssembly.tlasWorldMatrices().size()),
		.rtOrigin = rtOrigin,  // 只喂闭式判据（地面 y=0 在绝对层）
	};
	if (auto ran = probe.run(input); !ran)
		throw std::runtime_error(fmt::format("rtgi: 探针运行失败：{}", ran.error().describe()));
}

/**
 * 探针网格参数：`RuntimeConfig::rtgiGrid*` → `RtgiGridParams` 的**唯一装配点**（烘焙与 GT 天空项
 * 共用）。两处各抄一遍字段映射 = 给"同一份配置"造两个可能漂的解释；网格参数是闭式侧对账的
 * 入参照，漂了之后两侧会一起错到"看起来一致"。
 *
 * 🔴 债-164：两个 corner 都经 `coordinate_rebase::toRelative` 减 `origin`（RT 原点）再返回。
 * 光追侧所有 AABB 都是 **RT 原点空间**的；调用方传的 `origin` 必须是**建 TLAS 时那一个**
 * （`RtAssembly::rtOrigin()`）——传别的值 = 网格与几何差一个平移，而 set 出来的探针位置仍在
 * "合法范围"里，闭式对账会整体偏移。
 */
RtgiGridParams gridParamsFrom(const RtgiGridTuning& tuning, const RuntimeConfig& runtime,
	const glm::dvec3& origin) {
	const glm::dvec3 aabbMin = tuning.aabbMin;
	const glm::dvec3 aabbMax = tuning.aabbMax;
	return RtgiGridParams{
		.aabbMin = glm::dvec3(toRelative(aabbMin, origin)),
		.aabbMax = glm::dvec3(toRelative(aabbMax, origin)),
		.resX = tuning.res.x, .resY = tuning.res.y, .resZ = tuning.res.z,
		.raysPerProbe = runtime.rtgiGridRaysPerProbe,
	};
}

/**
 * RTGI GT（刀 6-A + 6-B）：门开时跑一次启动期 RT pipeline。
 *  · 6-A：相机主射线，与探针 ray_query 逐位对拍（验证派发原语）；
 *  · 6-B：探针天空项（确定性分层逆 CDF + 几何遮挡），产物与烘焙 cell 同布局。
 *
 * 🔴 **相机四件逐字抄 `runRtgiProbe`**（eye / target / fov / farPlane 同源，网格默认值同源，
 * 且都在 **RT 原点空间**——两边各自 `toRelative` 一次、同一份 rtOrigin）：GT 的全部判据价值来自
 * "同一批射线、两条派发路径（ray_query vs RT pipeline）打的命中逐位一致"，而这句成立的前提是
 * 两侧**调同一份纯函数、吃同一份相机事实**。这里若有任何一处取法不同，对拍当场失效，而失效
 * 方式是"两边都算完了、数字不一样"——没人会怀疑到入参照。
 * TLAS 句柄与实例数从 `RtAssembly` 现取，不进 `RtGtInput`（抄一份就可能与本体静默不一致）。
 *
 * 🔴 天空项的 R 取**烘焙高档同值**（`raysPerProbe × kGridRayMultiplier`）：两侧的"每探针射线数"
 * 因此可比，而 GT 用的是重要性采样、烘焙用的是均匀 golden 序列——同一个预算下的两条独立求积。
 *
 * @param skyHdr 天空项读取的 HDR 路径 = **生效**环境来源（调用方统一解析，见 runRtgiStartupPasses）；
 *               与网格烘焙、表面烘焙同一份，三处各读一次配置就是三个可能漂的来源
 */
void runRtGt(std::optional<RtGt>& gt, std::optional<RtGtSky>& sky,
	std::optional<RtGtBounce>& bounce, std::optional<RtGtPixel>& pixel,
	RGL::DeviceContext& device, RGL::Resources& resources, const RtAssembly& rtAssembly,
	entt::registry& rg, const AssetTable& assets, const RuntimeConfig& runtime,
	const SceneConfig& scene, std::string_view skyHdr) {
	// 门关：直接返回，两个 optional 都保持空 ⟹ 本条路上零构造零分配零命令（三枚出厂截图锚逐位
	// 不变的构造性保证，不是"执行了但没效果"）。
	if (!device.rtPipelineEnabled())
		return;
	const auto& camera = rg.ctx().get<Camera>();
	// 🔴 债-164：射线住 **RT 原点空间**，与 TLAS 实例矩阵同一个原点。减法只走 toRelative
	// （double 域减完才收窄）；GT 与探针必须吃**同一份**相对化结果，否则对拍比的是两个空间。
	const glm::dvec3 rtOrigin = rtAssembly.rtOrigin();
	const glm::dvec3 eye = glm::dvec3(toRelative(camera.position, rtOrigin));
	const glm::dvec3 target = glm::dvec3(toRelative(camera.target, rtOrigin));
	// ── 刀 6-A：相机主射线（惰性构造；已构造过就复用同一枚）──
	if (!gt)
		gt.emplace(device, resources);
	// 🔴 指定初始化（债-118，同 runRtgiProbe 那条理由：位置式聚合初始化让"同类型换序"静默不红）
	const RtGtInput input{
		.eye = eye,        // RT 原点空间（已减 rtOrigin；与探针同一份取法）
		.target = target,  // RT 原点空间（已减 rtOrigin）
		.fovRadians = camera.fov,
		.tMax = camera.farPlane,
		.rtOrigin = rtOrigin,  // 只喂落盘边界（加回绝对空间）
	};
	if (auto ran = gt->run(input, rtAssembly); !ran)
		throw std::runtime_error(fmt::format("rtgt: GT 运行失败：{}", ran.error().describe()));
	// ── 刀 6-B：探针天空项（同一道门、同一个 TLAS；env 缺失 = 显式开门却积不出天空，直接拒）──
	if (!scene.environment.enabled || skyHdr.empty())
		throw std::runtime_error("rtgt sky: 环境未启用或 environment.hdr 为空——"
			"天空项只吃等距柱状 .hdr（本门是显式打开的，不许静默降级成「没算」）");
	if (!sky)
		sky.emplace(device, resources);
	const RtGtSkyInput skyInput{
		.params = gridParamsFrom(rg.ctx().get<RtgiGridTuning>(), runtime, rtOrigin),
		.hdrPath = std::string{skyHdr},
		// 天空项 R = 烘焙高档同值（1024）。实测把它加到 4096 并不能压低 L1 噪声底
		// （辐照度域 15.51% → 15.11%，见 docs §6f）——残差不是方差，是当前"像素中心 + 固定
		// 分层相位"的求积偏差。改 R 不是修法，别在这里加钱；面项也必须与烘焙同档（同批方向）。
		.samplesPerProbe = runtime.rtgiGridRaysPerProbe * kGridRayMultiplier,
		.tMax = camera.farPlane,
		.rtOrigin = rtOrigin,  // 只喂落盘边界（rt_gt_sky_probes.bin = 绝对空间）
	};
	if (auto ran = sky->run(skyInput, rtAssembly); !ran)
		throw std::runtime_error(fmt::format("rtgt sky: 天空项运行失败：{}", ran.error().describe()));
	// ── 刀 6-C：命中面项（同一个门/TLAS；颜色表与烘焙同一份）→ 与天空相加落 rt_gt_cells.bin ──
	if (!bounce)
		bounce.emplace(device, resources);
	const std::vector<glm::vec3> instanceColors = collectRtgiInstanceColors(rtAssembly, rg, assets);
	const RtGtBounceInput bounceInput{
		.params = gridParamsFrom(rg.ctx().get<RtgiGridTuning>(), runtime, rtOrigin),
		.instanceColors = instanceColors,  // 拷贝一份：下面逐像素 direct 的颜色表与它同源
		.samplesPerProbe = runtime.rtgiGridRaysPerProbe * kGridRayMultiplier,
		.tMax = camera.farPlane,
	};
	if (auto ran = bounce->run(bounceInput, rtAssembly, sky->cells()); !ran)
		throw std::runtime_error(fmt::format("rtgt bounce: 命中面项运行失败：{}",
			ran.error().describe()));
	// ── 逐像素 direct（RPC /gt-direct 的 GPU 端）：表与上面两项同源，只上传一次 ──
	if (!pixel)
		pixel.emplace(device, resources);
	const uint32_t sampleCount = runtime.rtgiGridRaysPerProbe * kGridRayMultiplier;
	std::vector<glm::vec3> goldenDirs(sampleCount);
	for (uint32_t i = 0; i < sampleCount; ++i)
		goldenDirs[i] = gridGoldenRay(i);
	const auto dirRecs = packGtDirections(goldenDirs);
	const auto colorRecs = packGtBounceColors(instanceColors);
	if (auto prepared = pixel->prepare(sky->sampleTable(), dirRecs, colorRecs, rtAssembly);
		!prepared)
		throw std::runtime_error(fmt::format("rtgt pixel: 逐像素 direct 装配失败：{}",
			prepared.error().describe()));
	// 服务只持非拥有指针：rtGtPixel 住 main 作用域、覆盖渲染循环（见 GtDirectService 注释）。
	rg.ctx().insert_or_assign<GtDirectService>(
		GtDirectService{.pixel = &*pixel, .rtOrigin = rtOrigin, .available = true});
	// ── 同探针 direct（bistro 的纯 SH9 截断判据输入，`rt_gt_probe_direct.bin`）──
	// 表全部复用上面几项**真正用过**的数据：探针坐标 = 天空项上传过的那份记录（"同一批
	// gridProbePositions" 的兑现 = 消费同一份记录，不是拿参数再算一遍）；天空/方向/颜色与逐像素
	// direct 同源。10 条法向不在输入里——实现分区 import `rtgi_l1_normals` 自己填。
	// 🔴 局部 optional：本 pass 无 RPC、无渲染循环消费者，GPU 工作在 run 内 submit+wait 完成、
	// 文件已落盘 ⟹ 生命周期 = 本调用本身（不必像 rtGtPixel 那样活到退出）。
	std::optional<RtGtProbe> probe;
	probe.emplace(device, resources);
	const RtGtProbeInput probeInput{
		.probes = sky->probeRecords(),
		.skySamples = sky->sampleTable(),
		.dirs = dirRecs,
		.colors = colorRecs,
		.tMax = camera.farPlane,
	};
	if (auto ran = probe->run(probeInput, rtAssembly); !ran)
		throw std::runtime_error(fmt::format("rtgt probe: 同探针 direct 运行失败：{}",
			ran.error().describe()));
}

/**
 * RTGI 批 2 刀 5：门开时跑一次启动期 SH9 探针网格烘焙（契约见 main.cppm 声明处；
 * brief → `git:docs/rtgi批2_场景TLAS.md` §1.11）。
 *
 * 颜色表按 **objectSlot 稠密排布**（决定 A 的兑现点，同 TLAS 实例数组）：扫
 * `view<MeshRef, MaterialRef>`，每枚实体把 `AssetTable::getMaterial(...).baseColor` 的
 * **线性域 rgb** 写进 `colors[objectSlot]`。两条自洽守卫（坏形态都在装配层这一跳发生，
 * shader 与闭式侧都看不见）：① 同一 slot 被两枚实体领 = 排布坏了（`NextObjectSlot` 单调
 * 领取的契约被破坏）；② 有 slot 没填到颜色 = TLAS 实例数组与 registry 视图不同序。
 * 🔴 baseColor 不许在这里做任何色彩空间换算——线性域是 glTF 契约（loader 原样透传），
 * 闭式侧从数据档读的也是线性域，两侧同域才谈得上对拍（决定 C）。
 */

void runRtgiGridBake(RtgiBake& bake, RGL::DeviceContext& vkDevice, RGL::Resources& vkResources,
	std::optional<RtgiSpecularBake>& specularBake, const RtAssembly& rtAssembly, entt::registry& rg,
	AssetTable& assets, const UploadedAssets& uploaded, const RuntimeConfig& runtime,
	const std::string& skyHdr, float tMax) {
	const uint32_t instanceCount = static_cast<uint32_t>(rtAssembly.tlasWorldMatrices().size());
	std::vector<RtgiProbeGridColor> colors = collectRtgiInstanceMaterials(rtAssembly, rg, assets);
	// 🔴 债-169 的**显式声明**：静态派生材质表 r/g/b 只存 baseColorFactor（bistro 132 枚
	// 材质 factor 多为隐式纯白）；命中面真实 albedo = factor × baseColorTexture 由命中 shader
	// 在命中处采样后重派生（`rtgi_hit_material.slang`）。这里仍打印纯白 factor 实例数，
	// 让"factor-only 静态参考值"与画面对账；normal/顶点色/空间 wet 仍未接。
	if (auto* logger = RLLogger::getInstance()) {
		const auto white = std::ranges::count_if(colors, [](const RtgiProbeGridColor& c) {
			return c.r >= 0.999f && c.g >= 0.999f && c.b >= 0.999f;
		});
		logger->info("rtgi: 命中面材质表 = 统一 MaterialLobes 静态派生（命中处采 baseColorTexture/ORM 后"
					 "重派生；含资产 wet_film；仍不含 normal/顶点色/空间 wet），baseColorFactor 纯白 {} / {} 个实例",
			white, colors.size());
	}
	// M1：命中处的几何访问表（与颜色表同序；长度校验在 RtgiBake::run）
	std::vector<RtgiInstanceGeometry> geoms
		= collectRtgiInstanceGeometries(rtAssembly, rg, assets, &uploaded);
	std::vector<RtgiInstanceMask> masks = collectRtgiInstanceMasks(rtAssembly, rg, assets);
	// M1b 自检输入（alpha 平面搬出资产表；自检 = 拿第二份数据复采每条被接受的命中）
	std::vector<RtgiMaskAlphaMap> alphaMaps = collectRtgiMaskAlphaMaps(assets, masks);
	// 命中面着色的光照快照：与逐帧前向**同一份**收集逻辑（`fillLightData` 是 Light → GpuLight
	// 的唯一换算点），在启动期取一次。为什么不能绑 scene data：它的逐帧内容由 renderListSystem
	// 在渲染循环里写，此刻还没发生过（绑 = 读全 0 = 静默把 GI 关掉）。取 `sceneData.light`
	// 而不是自己归一化主光 = 与运行期消费头区的那个值逐字段同源。
	// pointLightsViaDi = false：烘焙要**全部**灯（不按 DI 图事实分家，那是屏幕直出的路由）。
	FrameDrawList lightingScratch;
	fillLightData(rg, rg.ctx().get<Camera>().position, rtAssembly.rtOrigin(), lightingScratch,
		false);
	const float envIntensity = rg.ctx().get<SceneEnv>().intensity;  // 天空 SH 未含强度
	// ambient 的施加条件逐字同 `pbr.shadeAmbient`：环境在场（mipRange>0）时整项不用，
	// 只有无环境回落分支才加（传 0 = 精确旁路）。
	const float envMipRange = rg.ctx().get<SceneEnv>().mipRange;
	// 🔴 指定初始化（债-118，同 runRtgiProbe 那条理由）
	const RtgiBakeInput input{
		.tlasAddress = rtAssembly.tlasDeviceAddress(),
		.tlasSize = rtAssembly.tlasSize(),
		// C2b：上一帧几何的两枚 TLAS 地址（ring 在 buildTlas 时建；dynamic_tlas=false = 0，
		// 烘焙会兜底指当前 TLAS）。这两枚地址启动期固定，DI temporal 只换 push 选中槽。
		.prevTlasAddress0 = rtAssembly.previousTlasDeviceAddress(0u),
		.prevTlasAddress1 = rtAssembly.previousTlasDeviceAddress(1u),
		.instanceCount = instanceCount,
		.instanceColors = std::move(colors),
		.instanceGeometries = std::move(geoms),
		// W-C4：TLAS 世界矩阵（RT 原点空间）入缓存键——位置/朝向/尺度变了必须重烘。
		.instanceTransforms = rtAssembly.tlasWorldMatrices(),
		.instanceMasks = std::move(masks),
		.maskAlphaMaps = std::move(alphaMaps),
		.debugEmitRgbCycle = runtime.rtgiGridDebugEmitRgbCycle,  // 验证通道，默认 false = 交付路径
		.params = gridParamsFrom(rg.ctx().get<RtgiGridTuning>(), runtime,
			rtAssembly.rtOrigin()),  // 债-164：AABB 住 RT 原点空间
		// 多弹射 Neumann 修正轮数（默认 0 = 现行单弹射烘焙逐位不变；上界由烘焙输入校验硬失败）。
		.fieldIterations = runtime.rtgiGridFieldIterations,
		// C2c-4：镜面烘焙参数快照进缓存键 specular 组（默认值唯一源 = RuntimeConfig 成员初始化）。
		.specularEnabled = runtime.rtgiSpecularEnabled,
		.specularFaceSize = runtime.rtgiSpecularFaceSize,
		.specularMipCount = runtime.rtgiSpecularMipCount,
		.specularRaysPerTexel = runtime.rtgiSpecularRaysPerTexel,
		.specularPrefilterSamples = runtime.rtgiSpecularPrefilterSamples,
		.rtOrigin = rtAssembly.rtOrigin(),  // 只喂落盘边界（加回绝对空间给 imgqa）
		.tMax = tMax,
		// W-C4：动态 BLAS > 0 = 蒙皮/逐帧几何，缓存强制旁路（RtgiBakeInput 声明处）。
		.dynamicBlasCount = rtAssembly.dynamicBlasCount(),
		.skyHdrPath = skyHdr,  // 债-172：miss 回落的天空表从这张 env 建（空 = 输入非法）
		// 天空亮格划分（2026-12-08 legacy 臂退役后 = ReSTIR 唯一生产段的无条件判据）：
		// 开 = 烘焙顺手算判据并上传 B-only 天空表。
		// 🔴 判据住在烘焙是因为**天空表本体只在这里成形**（`buildSkyTableData`）；另建一处去读回
		// 那张表 = 第二个真相源，而「被划出去的 A 格」与「NEE 补回的那一格」必须逐字节同源。
		// ReSTIR 分支自己就把 A 格接走了（`restir_init` 绑 B-only + `restir_resolve` 那根确定性
		// 阴影射线），不再有任何 `sky_nee` 旋钮：那一格留在随机候选里是**能量偏低 5.10%** 的
		// 成因，不是可选的去噪档。门条件 = 动态 GI 在不在（`rtgi.realtime`）：
		// 它关时 ReSTIR pass 不在图里，划分没有消费者（也保住非实时档的启动日志与读数逐字不变）。
		// ⚠ 这里只有一个判定点：两个消费者读的仍是下面那**一个** `RtgiTraceSlots::skyNee`。
		//   两个起点才是双计/漏计，一个起点放宽条件不是。
		.skyNee = runtime.rtgiRealtime,
		// 命中面着色的光照快照（见上）。位置相对 RT 原点 ⟹ 与命中点同一空间。
		.lights = std::move(lightingScratch.sceneData.lightArray),
		.sunDirection = lightingScratch.sceneData.light.direction,
		.sunColor = lightingScratch.sceneData.light.color,
		.ambient = envMipRange > 0.0f ? glm::vec3(0.0f) : lightingScratch.sceneData.light.ambient,
		.envIntensity = envIntensity,
		// A3c 收尾：命中面湿面调制快照（与 deferred_geometry / restir_init 同一份 WetTuning；
		// sceneRadius = 启动期未聚合前的 SceneBounds 由 aggregateSceneBounds 现算，理由见
		// rtgiWetBakeParamsOf）。
		.wetBake = rtgiWetBakeParamsOf(runtime, rg),
	};
	// C2c-4：统一 v4 缓存交接（漫反射段落盘/命中由 RtgiBake 负责；镜面门开时写盘延后到
	// 镜面冷烘之后，一条缓存同时含 header + probe 表 + 两枚 atlas 全 mip 字节）。
	RtgiBakeCacheHandoff handoff;
	if (auto ran = bake.run(input, &handoff); !ran) throw std::runtime_error(
		fmt::format("rtgi: 网格烘焙运行失败：{}", ran.error().describe()));
	// C2c-2/3/4：镜面探针 atlas 阶段（同一 RtgiBakeInput 快照；门关零设备调用并出声，
	// 缓存命中走 installCached，冷烘由 runRtgiSpecularStage 合并写回 v4 条目并汇总）。
	if (auto ran = runRtgiSpecularStageFromConfig(vkDevice, vkResources, specularBake, input,
			runtime, bake.consumable(), handoff); !ran)
		throw std::runtime_error(fmt::format("rtgi: 镜面探针烘焙失败：{}", ran.error().describe()));
}

/**
 * 天空亮格（ReSTIR 生产段的启动期划分产物）与场景 **authored 方向光** 的方向对账：夹角过大就 WARN。
 *
 * ## 为什么只出声、不静默覆盖美术
 *
 * 亮格是**从天空表算出来的**，方向光是**美术写在 `scene.lua` 的 `light.direction` 里的**。两者本该
 * 指同一个太阳；对不上有两种完全不同的解释（亮格挑错了 / 美术的太阳与 env 贴图不匹配），而
 * **两种都不该由本刀替谁做主**：拿亮格改直接光 = 改交付画面的直接光（越界），拿直接光改亮格 =
 * 让天空表的判据去迁就一个配置字段（本刀的无偏性前提就没了）。所以这里只把偏差打出来，
 * 让人去看 env 贴图与灯是否本来就不配套。
 *
 * ⚠ 判据是**信息性**的，不是闸门：划分的正确性不依赖两者一致（亮格划分对任意
 * 都无偏，见 `rtgi_bake.cppm::RtgiSkyNeeCell`），偏差大只说明「这个场景的美术灯与 env 不匹配」
 * 或「重尾不在美术认为的那个方向上」。
 *
 * @param scene 场景配置（`light.direction` = authored 照射方向，**指向**光源的反方向，消费时归一化）
 */
void warnIfSkyNeeSunMismatch(const RtgiBake& bake, const SceneConfig& scene) {
	const auto slots = bake.traceSlots();
	if (!slots || !slots->skyNee.enabled)
		return;  // 门关 / 无集中亮源：没有亮格可对账（且本函数不该造出任何日志行）
	const glm::vec3& nee = slots->skyNee.cell.direction;
	// authored `light.direction` 是**照射方向**（光走的方向），亮格方向是**指向光源**的方向 ⟹
	// 对账要先把前者取反。搞反了会把「一致」报成 180° 偏差（本函数唯一的自伤形态，故把符号写死在
	// 这一行并留判据：tests/test_rtgi_sky_nee.cppm 的「authored 灯方向换算」用例）。
	const glm::vec3 authored = -glm::normalize(scene.light.direction);
	const float cosAngle = glm::clamp(glm::dot(glm::normalize(nee), authored), -1.0f, 1.0f);
	const float degrees = glm::degrees(std::acos(cosAngle));
	if (auto* logger = RLLogger::getInstance()) {
		// 阈值 25°：天空格本身约 5° 边长（1280 面），而 env 贴图里的太阳与美术灯的「同一个方向」
		// 本来就有若干度的自由（美术按画面调，不按 env 像素调）。低于它不吭声，免得把噪声当告警。
		if (degrees > 25.0f)
			logger->warn("rtgi: 天空亮格 NEE 的方向与 scene.lua 的 light.direction **差 {:.1f}°**"
				"（亮格 ({:.3f}, {:.3f}, {:.3f}) vs authored 指向光源 ({:.3f}, {:.3f}, {:.3f})）——"
				"要么 env 贴图里的亮源不在美术灯指的方向上，要么重尾根本不在美术认为的那个位置。"
				"**两边都不动**（改任何一边都超出本刀授权）：本刀的无偏性不依赖两者一致，"
				"这条 WARN 只说明「这个场景的美术灯与 env 不匹配」",
				degrees, nee.x, nee.y, nee.z, authored.x, authored.y, authored.z);
		else
			logger->info("rtgi: 天空亮格 NEE 方向与 authored light.direction 差 {:.1f}°（一致）", degrees);
	}
}

/**
 * RTGI 表面探针（阶段 1）：门开时跑一次启动期播种 pass（契约见 main.cppm 声明处）。
 *
 * 判门在本函数内（`runRtGt` 先例的两条理由：入口自证 + main() 认知复杂度），门关 = 两个
 * 条件任一不满足都**直接返回、optional 保持空**——连 `RtgiSurfaceProbe` 都不构造 ⟹ 零分配
 * 零 shader object 零 dispatch（出厂锚逐位不变的构造性保证）。
 *
 * 🔴 债-164 / 债-219 刀A：播种盒先取**绝对层**并集 AABB（`view<MeshRef, Transform, CullSphere>`：
 * `absoluteCullSphereOf` 的球心在 double 域经 `Transform::absolute` 变换、半径 = float
 * CullSphere 半径 × absolute 尺度——不再经 float `world`；运行期候选球走
 * `toRelativeModel(spin, tf.absolute, origin)`，尺度是同一条 `worldScaleOf` 式子，启动期
 * spin 恒单位阵），再逐 corner 经 `toRelative` 减 `rtAssembly.rtOrigin()` 换成 **RT 原点空间**
 * ——与 TLAS 实例矩阵、与射线同一个空间（`gridParamsFrom` 同一条路：乘法与并集都在 double 域，
 * 减法只在 double 域发生一次，最后由 `toRelative` 一次性收窄）。
 * 实例几何表与烘焙 M1 **同一份**（`collectRtgiInstanceGeometries`——地址口径的教训在那边）。
 */
void runRtgiSurfaceProbe(std::optional<RtgiSurfaceProbe>& probe, RGL::DeviceContext& device,
	RGL::Resources& resources, const RtAssembly& rtAssembly, entt::registry& rg,
	const AssetTable& assets, const RuntimeConfig& runtime) {
	if (!device.rtgiEnabled() || !runtime.rtgiSurfaceProbes)
		return;
	// ── 播种盒（绝对层 AABB = 逐实体包围球并集的外接盒；球 ⊇ 几何 ⟹ 只会偏保守）──
	glm::dvec3 lo{std::numeric_limits<double>::max(), std::numeric_limits<double>::max(),
		std::numeric_limits<double>::max()};
	glm::dvec3 hi = -lo;
	uint32_t entityCount = 0;
	rg.view<MeshRef, Transform, CullSphere>().each(
		[&](const MeshRef&, const Transform& tf, const CullSphere& cs) {
			// 球心/尺度在 double 域从 absolute 取（债-219 刀A：不再经 float world）；
			// lo/hi 并集也留在 double 域，进 RT 原点空间时才由 toRelative 一次性收窄。
			const AbsoluteSphere sphere = absoluteCullSphereOf(tf, cs);
			lo = glm::min(lo, sphere.center - glm::dvec3(sphere.radius));
			hi = glm::max(hi, sphere.center + glm::dvec3(sphere.radius));
			++entityCount;
		});
	if (entityCount == 0u)
		throw std::runtime_error("rtgi: surface probe 门开但场景没有任何带包围球的实体——"
			"播种盒无从谈起（显式开的门不许静默降级成「没播」）");
	const glm::dvec3 rtOrigin = rtAssembly.rtOrigin();
	// 🔴 指定初始化（债-118，同 runRtgiProbe 那条理由）
	const RtgiSurfaceProbeInput input{
		.tlasAddress = rtAssembly.tlasDeviceAddress(),
		.tlasSize = rtAssembly.tlasSize(),
		.instanceCount = static_cast<uint32_t>(rtAssembly.tlasWorldMatrices().size()),
		.aabbMin = glm::dvec3(toRelative(lo, rtOrigin)),  // RT 原点空间（减法只在 double 域一次）
		.aabbMax = glm::dvec3(toRelative(hi, rtOrigin)),
		.tMax = rg.ctx().get<Camera>().farPlane,  // 与刀 4 探针同源
		.rtOrigin = rtOrigin,  // 只喂落盘边界（加回绝对空间）
		.instanceGeometries = collectRtgiInstanceGeometries(rtAssembly, rg, assets, nullptr),
	};
	if (!probe) probe.emplace(device, resources);
	if (auto ran = probe->run(input); !ran)
		throw std::runtime_error(fmt::format("rtgi: 表面探针播种失败：{}", ran.error().describe()));
}

/**
 * RTGI 表面探针（阶段 2）：门开时给阶段 1 的内存探针表烘一次 SH9（契约见 main.cppm 声明处）。
 *
 * 判门在本函数内（同 `runRtgiSurfaceProbe`：门关 = 两个条件任一不满足都**直接返回、optional
 * 保持空**——连 `RtgiSurfaceBake` 都不构造 ⟹ 零分配零 shader object 零 dispatch，出厂锚逐位不变
 * 的构造性保证）。
 *
 * 🔴 输入 = 阶段 1 的**内存**探针表（`probe->probes()`，RT 原点空间），**不从 .bin 读回**——文件
 * 是判据载体、内存表才是真相源（AGENTS 哲学第 1 条：访问路径必须消费那个来源）。射线原点因此
 * 逐位照抄，本装配不做任何原点加减法（`RtgiSurfaceBakeInput` 根本没有 rtOrigin 字段）。
 * 三张逐实例表与体烘焙**同一份**（collect* 三件套）；🔴 不调 `collectRtgiMaskAlphaMaps`——它搬空
 * 资产表 alpha 平面且体烘焙已先跑，本 pass 复用同一 shader 同一表、alpha 自检已由体烘焙覆盖。
 * 射线预算 = 体烘焙**高档同值**（rtgiGridRaysPerProbe × kGridRayMultiplier = 1024）：DC 分位对照
 * 读的是"同一批方向、两种探针位置"，档位不同对照就废。
 */
void runRtgiSurfaceBake(std::optional<RtgiSurfaceBake>& bake, std::optional<RtgiSurfaceProbe>& probe,
	RGL::DeviceContext& device, RGL::Resources& resources, const RtAssembly& rtAssembly,
	entt::registry& rg, const AssetTable& assets, const RuntimeConfig& runtime,
	std::string_view skyHdr) {
	if (!device.rtgiEnabled() || !runtime.rtgiSurfaceProbes)
		return;
	// 门开但阶段 1 没跑（optional 空）= 接线坏了；探针表为空 = 播种一个表面没采到。两者都抛——
	// 显式开的门不许静默降级成"没烘"（runRtgiSurfaceProbe 的 entityCount==0 同一条红线）。
	if (!probe)
		throw std::runtime_error("rtgi: surface bake 门开但阶段 1 播种器为空——装配接线坏了"
			"（runRtgiSurfaceBake 必须排在 runRtgiSurfaceProbe 之后）");
	const std::span<const SurfaceProbe> seeds = probe->probes();
	if (seeds.empty())
		throw std::runtime_error("rtgi: surface bake 门开但内存探针表为空——播种一个表面没采到"
			"（覆盖度读数见 'rtgi: surface probe' 汇总行）");
	// 🔴 指定初始化（债-118，同 runRtgiProbe 那条理由）；**没有 rtOrigin**——cells 文件不含坐标。
	const RtgiSurfaceBakeInput input{
		.tlasAddress = rtAssembly.tlasDeviceAddress(),
		.tlasSize = rtAssembly.tlasSize(),
		.instanceCount = static_cast<uint32_t>(rtAssembly.tlasWorldMatrices().size()),
		.instanceColors = collectRtgiInstanceMaterials(rtAssembly, rg, assets),
		.instanceGeometries = collectRtgiInstanceGeometries(rtAssembly, rg, assets, nullptr),
		.instanceMasks = collectRtgiInstanceMasks(rtAssembly, rg, assets),
		.probes = std::vector<SurfaceProbe>(seeds.begin(), seeds.end()),  // 内存表拷贝（RT 原点空间）
		.raysPerProbe = runtime.rtgiGridRaysPerProbe * kGridRayMultiplier,  // 体烘焙高档同值
		.tMax = rg.ctx().get<Camera>().farPlane,  // 与刀 4 探针同源
		.skyHdrPath = std::string{skyHdr},  // 债-172：天空回落表与体烘焙同张 env（生效来源）
		.envIntensity = rg.ctx().get<SceneEnv>().intensity,  // 天空表建表时乘一次 envIntensity
		.rtOrigin = rtAssembly.rtOrigin(),  // A3c：只喂 wet 锚定偏移（不碰射线原点）
		.wetBake = rtgiWetBakeParamsOf(runtime, rg),  // A3c：命中面湿面调制与体烘焙同一份
	};
	if (!bake)
		bake.emplace(device, resources);
	if (auto ran = bake->run(input); !ran)
		throw std::runtime_error(fmt::format("rtgi: 表面探针烘焙失败：{}", ran.error().describe()));
}

/**
 * RTGI 表面探针（阶段 3）：门开时把「阶段 1 内存探针表 + 阶段 2 内存 SH9 cells」建成
 * **消费端查找结构**（哈希格 + 记录表 + 格参数）装进 binding 48..51，并点亮 scene data
 * `surfaceParams`（契约见 main.cppm 声明处）。
 *
 * ## 这条缝按什么切
 * 「查找结构怎么建」住 rtgi_surface_consume（纯函数，判据 = tests 的建表/镜像对账）；
 * 「buffer 与描述符怎么装」住 vk_resources:rtgi_surface（失效形态 = 分配/VUID/两段式时序）；
 * 本函数只做**装配编排**：判门 → fail-fast 对账 → 调建表 → 调装表 → 点亮 ctx → 汇总行。
 * 三者失效形态不同（算术错 / 装配错 / 接线错），塞进任何一家都是给别人的判据面掺水。
 *
 * 🔴 **响亮失败三连**（consume 门的语义 = 显式授权，任一前提不满足都抛，不静默回落体探针——
 * 回落 = 图看起来正常但 GI 来源不明，本仓反复踩的假绿形态）：
 *  ① `rtgi.surface_probes` 关（点名那枚门）；② 上游 optional 为空 /
 *     内存表为空（装配接线坏 / 播种一个表面没采到）；③ 体网格不可消费（回退目标不在场：
 *     表面 cells 含天空项，体网格关而表面开 = IBL 漫反射与 GI 双计天空）。
 * 建表本身失败（格数超上限等）也抛——显式开的门不许静默降级成"没消费"。
 *
 * 🔴 时序 = `runRtgiSurfaceBake` **之后**（读它的内存 cells——唯一时序依赖，同阶段 2 读
 * 阶段 1）且在 `runRtgiGridBake` 之后（对账 `RtgiGridTuning::consume`）。输入全走内存表，
 * 从 .bin 读回 = 第二个真相源（两侧文件头红线）。
 *
 * 🔴 **本函数不碰 `RtgiGridTuning::rtOrigin`**（债-187）：那枚原点由 `buildSceneTlas` 无条件
 * 提供。它一度住在这里（`tuning.rtOrigin = rtAssembly.rtOrigin()`），于是「接触阴影
 * rt 档的射线原点是否正确」被挂到了 `rtgi.surface_probes_consume` 这道**与它们无关**的门上——
 * 出厂关态下 `rtOrigin` 留零值哨兵 ⟹ `rtgiGridShift` 退化成渲染原点 ⟹ 射线原点偏一整枚 rtOrigin。
 * 参数 `rtAssembly` 因此一并删除（留着就是一条"这里还该读它"的假线索）。
 */
void runRtgiSurfaceConsume(RGL::Resources& resources,
	entt::registry& rg, const RuntimeConfig& runtime,
	const std::optional<RtgiSurfaceProbe>& probe, const std::optional<RtgiSurfaceBake>& bake) {
	if (!runtime.rtgiSurfaceProbesConsume)
		return;
	// 🔴 ①：consume 蕴含 surface_probes（播种 + 烘焙）。报错文本点名那枚门（任务红线：不静默回落）。
	if (!runtime.rtgiSurfaceProbes)
		throw std::runtime_error(
			"rtgi: rtgi.surface_probes_consume = true 但 rtgi.surface_probes = false"
			"——消费门蕴含播种/烘焙门：表面探针表只能由 "
			"rtgi.surface_probes 的启动期播种 + SH9 烘焙产出，静默回落体探针 = GI 来源不明"
			"的假绿。两枚门必须同开（或关掉 rtgi.surface_probes_consume）");
	// 🔴 ②：双门开但上游为空 = 接线坏（runRtgiSurfaceBake 的 optional 空同一条红线）。
	if (!probe)
		throw std::runtime_error("rtgi: surface consume 门开但阶段 1 播种器为空——装配接线坏了"
			"（runRtgiSurfaceConsume 必须排在 runRtgiSurfaceProbe 之后）");
	if (!bake)
		throw std::runtime_error("rtgi: surface consume 门开但阶段 2 烘焙器为空——装配接线坏了"
			"（runRtgiSurfaceConsume 必须排在 runRtgiSurfaceBake 之后）");
	const std::span<const SurfaceProbe> seeds = probe->probes();
	const std::span<const float> cells = bake->cells();
	if (seeds.empty() || cells.empty())
		throw std::runtime_error(fmt::format(
			"rtgi: surface consume 门开但内存表为空（探针 {} / cells {} float）——播种或烘焙"
			"没产出（读数见 'rtgi: surface probe' / 'rtgi: surface bake' 汇总行）",
			seeds.size(), cells.size()));
	// 🔴 ③：回退目标必须在场（体网格可消费）。
	if (!rg.ctx().get<RtgiGridTuning>().consume)
		throw std::runtime_error("rtgi: surface consume 门开但体探针网格不可消费"
			"（烘焙成功且 RGBA32F 可线性过滤才谈得上回退目标）——"
			"表面 cells 含天空项，体网格关而表面开 = 天空被 IBL 与 GI 双计");
	const uint64_t startNs = steadyNowNs();
	auto lookup = buildSurfaceConsumeLookup(seeds, cells);
	if (!lookup)
		throw std::runtime_error(fmt::format("rtgi: 表面探针查找表建表失败：{}", lookup.error()));
	if (auto installed = resources.installRtgiSurfaceBuffers(lookup->records, lookup->cells,
	        lookup->meta);
	    !installed)
		throw std::runtime_error(fmt::format("rtgi: 表面探针查找表装表失败：{}",
			installed.error().describe()));
	// 点亮每帧消费位（surfaceConsume）。🔴 **不再在这里写 `tuning.rtOrigin`**（债-187）：那枚原点
	// 由 `buildSceneTlas` 无条件提供，写在这里等于让「接触阴影 rt 档的射线原点正确性」
	// 挂在这道门（`surface_probes_consume`，出厂关）上——那正是 债-187 的根因形态。
	auto& tuning = rg.ctx().get<RtgiGridTuning>();
	tuning.surfaceConsume = true;
	// 汇总行 + 两条坏形态出声（覆盖自检 = 结构下界；运行期上界 = 退出收口的回退计数）。
	auto* logger = RLLogger::getInstance();
	const uint32_t holes = countSurfaceConsumeHoles(*lookup);
	if (logger)
		logger->info("rtgi: surface consume {} 探针 / 格 {}×{}×{}（格宽 {} m，每格容量 {}）/ "
			"溢出丢弃 {} 探针 / 无候选自检 {} 探针 / records {} B / cells {} B / 耗时 {:.2f} ms",
			lookup->records.size(), lookup->meta.dimsX, lookup->meta.dimsY, lookup->meta.dimsZ,
			lookup->meta.cellSize, lookup->meta.cellStride, lookup->overflow, holes,
			lookup->records.size() * sizeof(RtgiSurfaceProbeRecord),
			lookup->cells.size() * sizeof(RtgiSurfaceCellEntry),
			toMs(steadyNowNs() - startNs));
	if (lookup->overflow > 0u && logger)
		logger->warn("rtgi: surface consume 哈希格溢出 {} 探针（每格容量 {} 用尽——这些探针 GPU 侧"
			"不可达，覆盖变稀；回退计数会反映洞的大小）", lookup->overflow,
			lookup->meta.cellStride);
	if (holes > 0u && logger)
		logger->warn("rtgi: surface consume **结构自检 {} 枚探针无候选**（应为 0——探针查得到自己；"
			"非 0 = 查找结构有洞，哈希格被清空是本读数的阳性锚点形态）", holes);
}

/**
 * GT 同探针 direct 的**表面探针档**（契约见 main.cppm 声明处；两档 = 同一把尺子的两次测量）。
 *
 * ## 这条缝按什么切
 * 「探针坐标从哪来」是 `RtGtProbe` 唯一的可变输入，其余四张表与落盘格式都是尺子的一部分。
 * 本函数不新建 pass、不新建 shader——它只是把阶段 1 的内存探针表喂进同一条 `RtGtProbe` 路，
 * 换 `GtProbeSource::Surface` 的落盘名。失效形态因此与 `runRtGt` 不同：这里坏 = 接线（喂错
 * 空间/喂错表/门判错），`RtGtProbe` 内部坏 = 对序/上传/payload 布局。
 *
 * ## 🔴 探针坐标 = 内存表（RT 原点空间），零原点算术
 * `RtgiSurfaceProbe::probes()` 已在 RT 原点空间（绝对化只发生在阶段 1 的落盘边界）；从
 * `rtgi_surface_probes.bin` 读回再减原点 = 第二个真相源 + float 往返（加完再减不保证逐位回到
 * 原值），而烘焙 cells 的射线原点是内存表的**逐位**拷贝——两侧必须吃同一份坐标，"同位置"才成立
 * （AGENTS 哲学第 1 条；`surfaceBakeRays` 的"零算术"红线同一条）。dvec3 只是把 float 精确加宽
 * 喂给 `packGtSkyProbes`（收窄在函数内做一次，与体探针档同一条边界）。
 *
 * ## 三张表为什么可以"重算"而探针坐标不行
 * 天空表直接消费 `RtGtSky::sampleTable()`（同一份记录）。方向表/颜色表是 `gridGoldenRay` /
 * `collectRtgiInstanceColors` 这两个纯函数在相同输入下的第二次调用——registry 在 `runRtGt` 与
 * 本函数之间不被表面 pass 改动（两者只读视图），逐位相等是**构造性**的；这与"collect* 三件套
 * 多处调用"是同一条既有纪律（runRtgiGridBake / runRtgiSurfaceBake 先例）。探针坐标则没有可
 * 重算的纯函数（播种是 GPU 命中事实），所以它的唯一来路只能是那份内存表。
 */
void runRtGtProbeSurface(std::optional<RtGtSky>& sky, std::optional<RtgiSurfaceProbe>& probe,
	RGL::DeviceContext& device, RGL::Resources& resources, const RtAssembly& rtAssembly,
	entt::registry& rg, const AssetTable& assets, const RuntimeConfig& runtime) {
	// 任一门关 = 整条不进（连 RtGtProbe 都不构造 ⟹ 零分配零 pipeline 零命令、日志零行）。
	if (!device.rtPipelineEnabled() || !runtime.rtgiSurfaceProbes)
		return;
	// 双门开但上游为空 = 接线坏了（runRtGt / runRtgiSurfaceProbe 必须先跑且跑成）——显式开的门
	// 不许静默降级成"没追"（runRtgiSurfaceBake 的 optional 空同一条红线）。
	if (!sky)
		throw std::runtime_error("rtgt probe: 表面档门开但天空项为空——装配接线坏了"
			"（runRtGtProbeSurface 必须排在 runRtGt 之后）");
	if (!probe)
		throw std::runtime_error("rtgt probe: 表面档门开但阶段 1 播种器为空——装配接线坏了"
			"（runRtGtProbeSurface 必须排在 runRtgiSurfaceProbe 之后）");
	const std::span<const SurfaceProbe> seeds = probe->probes();
	if (seeds.empty())
		throw std::runtime_error("rtgt probe: 表面档门开但内存探针表为空——播种一个表面没采到"
			"（覆盖度读数见 'rtgi: surface probe' 汇总行）");
	// 探针坐标：float 精确加宽 → packGtSkyProbes 内收窄一次（边界唯一，与体探针档同式）。
	std::vector<glm::dvec3> positions;
	positions.reserve(seeds.size());
	for (const auto& p : seeds)
		positions.push_back(glm::dvec3{static_cast<double>(p.pos.x), static_cast<double>(p.pos.y),
			static_cast<double>(p.pos.z)});
	const auto probeRecs = packGtSkyProbes(positions);
	// 方向表/颜色表 = 与 runRtGt 逐字同式（见函数头"三张表"一节）；天空表直接消费同一份记录。
	const uint32_t sampleCount = runtime.rtgiGridRaysPerProbe * kGridRayMultiplier;
	std::vector<glm::vec3> goldenDirs(sampleCount);
	for (uint32_t i = 0; i < sampleCount; ++i)
		goldenDirs[i] = gridGoldenRay(i);
	const auto dirRecs = packGtDirections(goldenDirs);
	const std::vector<glm::vec3> instanceColors = collectRtgiInstanceColors(rtAssembly, rg, assets);
	const auto colorRecs = packGtBounceColors(instanceColors);
	// 🔴 局部 optional：与体探针档同理（无 RPC、无渲染循环消费者，GPU 工作在 run 内 submit+wait
	// 完成、文件已落盘 ⟹ 生命周期 = 本调用本身）。RtGtProbe 一次构造一次 run，两档各一枚。
	std::optional<RtGtProbe> gtProbe;
	gtProbe.emplace(device, resources);
	// 🔴 指定初始化（债-118，同 runRtgiProbe 那条理由）
	const RtGtProbeInput input{
		.probes = probeRecs,
		.skySamples = sky->sampleTable(),
		.dirs = dirRecs,
		.colors = colorRecs,
		.tMax = rg.ctx().get<Camera>().farPlane,
		.source = GtProbeSource::Surface,
	};
	if (auto ran = gtProbe->run(input, rtAssembly); !ran)
		throw std::runtime_error(fmt::format("rtgt probe: 表面档同探针 direct 运行失败：{}",
			ran.error().describe()));
}

/**
 * 启动期**光追离线 pass 的依赖序**（一次调用；自 `main()` 搬出，**纯搬移零行为变化**）。
 *
 * ## 这条缝按什么切（不是"main() 满了找一块搬"）
 * 这八步是一个完整的**生命周期阶段**：`TLAS 装配 → 只消费 TLAS 的离线 pass`。输入是 registry /
 * 资产表 / 配置里已经成立的事实，输出是四份落盘产物 + 两枚 ctx 门位，失败即抛（启动期 fail-fast）。
 * 它的失效形态是「顺序错 / 门判错 / 上游为空还往下喂」，与 `main()` 剩下的「进程怎么活起来」
 * （窗口 / 设备 / 交换链 / 图 / 后端装配）不同轴，也与 `main:rtgi` 的「数据整形」（只吃
 * registry 吐烘焙输入）不同轴 —— 三者失效形态互不重叠，正是本分区文件头当初立的那条缝。
 *
 * ## 直接触发条件（护栏读数，不是审美）
 * `main()` 实测 **120/120** 代码行 = `DEFAULT_FUNC_THRESHOLD` 正好贴线（实时单帧消费这一刀为
 * binding 52 领槽加的两行把它顶满的）。按项目硬规矩「贴着上限就按职责拆，不压行数、不找有余量
 * 的文件塞」，本函数就是那条缝：搬走 10 行代码行 ⟹ `main()` 回到有余量。
 *
 * ## 🔴 时序契约（搬移前后逐字不变；这里把原先散在 main() 里的五条集中重述）
 *  1. `buildSceneTlas` 在**实体注册之后**（`MeshRef` 到 `registerSceneEntities` 才成形，晚于
 *     `uploadModelAssets`；实例数组要读它的 objectSlot/asset）且在 `buildSceneBlas` 之后
 *     （`RtAssembly` 得先有逐资产的 BLAS 设备地址）；与 `assembleBackEnd` **无依赖**。
 *  2. 探针 / 网格烘焙 / GT / 表面播种都只消费 TLAS 设备地址 ⟹ 全部在第 1 步之后，**彼此互不
 *     依赖**；探针排在 GT 之前只为日志并排读（两份 hits 落盘与两行汇总同序进日志）。
 *  3. 表面阶段 2 烘焙在阶段 1 播种**之后**（读它的内存表——唯一硬时序依赖；从 `.bin` 读回是
 *     第二个真相源，明令禁止）。
 *  4. 表面阶段 3 消费在阶段 2 烘焙（读它的内存 cells）**与**网格烘焙（对账体网格可消费）之后。
 *  5. GT 表面档在 `runRtGt`（吃它的天空表记录）**与**阶段 1（吃它的内存探针表）之后——
 *     两条都是硬依赖（门开而上游为空 = 抛）。
 *
 * ## 门判据不住这里（除两条原样搬来的 `rtgiEnabled`）
 * `rtgi.reference` / `rtgi.surface_probes` / `rtgi.surface_probes_consume` 的判门各自住在
 * 对应的 `run*` 函数内（门关 = 零构造零分配零日志），先例逐条在那些函数的注释里。本函数因此
 * **不带**外层 if，也就没有"门在两层各判一次、判据分家"的机会。
 */
void runRtgiStartupPasses(RGL::DeviceContext& vkDevice, RGL::Resources& vkResources,
		RtAssembly& rtAssembly, entt::registry& registry, AssetTable& assetTable,
		const UploadedAssets& uploaded, const StartupConfigs& configs, RtgiProbe& rtgiProbe,
		RtgiBake& rtgiBake, std::optional<RtgiSpecularBake>& rtgiSpecularBake,
	std::optional<RtGt>& rtGt, std::optional<RtGtSky>& rtGtSky,
		std::optional<RtGtBounce>& rtGtBounce, std::optional<RtGtPixel>& rtGtPixel,
		std::optional<RtgiSurfaceProbe>& rtgiSurfaceProbe,
		std::optional<RtgiSurfaceBake>& rtgiSurfaceBake) {
	// 🔴 天空表 HDR 来源 = **生效**环境来源，不是 scene.lua 的静态值：子系统首版数据已在
	// 本函数之前应用（main:scene_world 的启动序），若子系统换过 HDR，env cubemap 已是新的；
	// 三处天空表消费者（网格烘焙 / GT 天空 / 表面烘焙）再各读一次 scene.lua 就会让 GI 与
	// 可见环境各指一份 HDR（静默分叉）。空 = 子系统未声明/未换过 ⟹ 回落场景配置。
	const std::string styleHdr = subsystemEffectiveEnvSource(registry);
	const std::string& skyHdr = styleHdr.empty() ? configs.scene.environment.hdr : styleHdr;
	// 骨骼动画 C1：动态 BLAS 必须在实体注册之后、TLAS 之前建好（内含准入合同与启动日志）。
	// 门关 = 首行早退零调用（animation.enabled=false 或 rtgi 门关，出厂锚逐位不变）。
	buildSkinnedDynamicBlas(rtAssembly, registry, assetTable, configs.runtime, vkDevice);
	// RTGI 批 2 刀 3：门开才把批 1 那堆 BLAS 接成一枚可追的 TLAS（门关一行不执行）。
	// 🔴 时序契约见上面第 1 条。
	if (vkDevice.rtgiEnabled())
		buildSceneTlas(rtAssembly, registry, configs.runtime.rtgiDynamicTlas);
	// RTGI 批 2 刀 4：门开才跑启动期 ray query 命中探针（门关一行不执行 = 零分配零 shader
	// object）。这是引擎第一次真的追射线——"RT 在引擎里跑通"这句话到这一行才有读数
	// （此前只到"数据在 GPU 里躺着"）。
	if (vkDevice.rtgiEnabled())
		runRtgiProbe(rtgiProbe, rtAssembly, registry);
	// RTGI 批 2 刀 5：门开才跑启动期 SH9 探针网格烘焙（门关一行不执行 = 零分配零 shader
	// object 零命令——三枚出厂截图锚逐位不变的构造性保证）。tMax 与探针同源
	// （Camera::farPlane，绝对层相机）。
	if (vkDevice.rtgiEnabled()) {
		runRtgiGridBake(rtgiBake, vkDevice, vkResources, rtgiSpecularBake, rtAssembly, registry,
			assetTable, uploaded, configs.runtime, skyHdr,
			registry.ctx().get<Camera>().farPlane);
		// 烘焙成功且格式可线性过滤 ⟹ 渲染器消费 GI（否则 grid.x 留 0，light.frag 早退）。
		registry.ctx().get<RtgiGridTuning>().consume = rtgiBake.consumable();
		// 天空亮格与场景 authored 方向光的对账（只出声，不改任何一侧）。
		warnIfSkyNeeSunMismatch(rtgiBake, configs.scene);
		if (configs.runtime.rtgiEmissiveBake)
			runRtgiEmissiveBake(vkDevice, vkResources, rtgiBake, rtAssembly, registry, assetTable,
				uploaded, configs.runtime,
				gridParamsFrom(registry.ctx().get<RtgiGridTuning>(), configs.runtime,
					rtAssembly.rtOrigin()));
	}
	// RTGI GT 刀 6-A：RT pipeline 门（`rtgi.reference`）开才跑（门关整条不进 = 零分配零 pipeline
	// 零命令，判门在 runRtGt 内，本行因此**不带 if**——这条线本来就该由这条路的入口自己守）。
	runRtGt(rtGt, rtGtSky, rtGtBounce, rtGtPixel, vkDevice, vkResources, rtAssembly, registry,
		assetTable, configs.runtime, configs.scene, skyHdr);
	// RTGI 表面探针（阶段 1）：门（`rtgi.surface_probes`，默认关）开才跑启动期播种 pass
	// （门关整条不进 = 零构造零分配零 dispatch，判门在 runRtgiSurfaceProbe 内，runRtGt 先例）。
	runRtgiSurfaceProbe(rtgiSurfaceProbe, vkDevice, vkResources, rtAssembly, registry,
		assetTable, configs.runtime);
	// RTGI 表面探针（阶段 2）：同一道门开才给阶段 1 的内存探针表烘 SH9，落
	// rtgi_surface_probe_cells.bin（判门在 runRtgiSurfaceBake 内）。时序契约见上面第 3 条。
	runRtgiSurfaceBake(rtgiSurfaceBake, rtgiSurfaceProbe, vkDevice, vkResources, rtAssembly,
		registry, assetTable, configs.runtime, skyHdr);
	// RTGI 表面探针（阶段 3，消费端）：门 `rtgi.surface_probes_consume` 开才建查找结构并点亮
	// scene data surfaceParams（consume 无 surface_probes = 启动期硬失败点名两枚门，不静默
	// 回落）。时序契约见上面第 4 条。
	runRtgiSurfaceConsume(vkResources, registry, configs.runtime,
		rtgiSurfaceProbe, rtgiSurfaceBake);
	// GT 同探针 direct 的**表面档**（阶段 3 判据输入，落 rt_gt_probe_direct_surface.bin，
	// **不覆盖**体探针那份）：双门都开才跑，判门在函数内。时序契约见上面第 5 条。
	runRtGtProbeSurface(rtGtSky, rtgiSurfaceProbe, vkDevice, vkResources, rtAssembly,
		registry, assetTable, configs.runtime);
}

}  // namespace RGL
