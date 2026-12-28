module;
// GMF 只放第三方头（STL 走 import kdxstd，Vulkan 类型一个都不出现在本接口里——先例 rtgi_surface_probe）。
#include <glm/glm.hpp>  // glm::vec3（探针位置/法向与查询算术，纯类型算术，非 Vulkan）
export module rtgi_surface_consume;

import kdxstd;
import rtgi_surface_probe;  // SurfaceProbe（阶段 1 内存探针表的元素类型 = 本模块输入的唯一来源）
import rtgi_bake;           // kGridCellFloats = 27（cells 长度对账与生产侧同一常量，不另抄 27）
// 消费端四张 buffer 的元素契约（RtgiSurfaceProbeRecord / CellEntry / GridMeta / FallbackStat）。
// export import 同 rtgi_surface_probe：消费者不必单独 import 生成物模块。
export import rtgi_surface_probe_types_generated;

/**
 * rtgi_surface_consume —— RTGI **表面探针消费端**（阶段 3）的纯 CPU 查找结构与查询镜像
 * （kdxgfx，零设备调用——层位跟着输入走：`SurfaceProbe` 住 rtgi_surface_probe（kdxgfx），
 * kdxbase 逆向 import 不了它）。
 *
 * ## 它交付什么、不交付什么
 *
 * 交付：① 「探针表 + 均匀哈希格」的**确定性建表**（输入 = 阶段 1 内存探针表 + 阶段 2 内存
 * SH9 cells，输出 = 三张 GPU buffer 的字节 + 溢出计数）；② shader 查找的 **CPU 镜像**
 * （`surfaceConsumeQuery`，与 `rtgi.slang` 的候选收集逐条同序同判据）+ 启动期覆盖自检
 * （`countSurfaceConsumeHoles`）。不交付：GPU 上传与描述符安装（住 `vk_resources:rtgi_surface`，
 * 失效形态不同：这里坏 = 建表算术/序，那边坏 = 分配/描述符/堆槽）；不交付：播种与烘焙
 * （阶段 1/2，本模块**只消费它们的内存表**——从 .bin 读回 = 第二个真相源，AGENTS 哲学第 1 条）。
 *
 * ## 查找结构为什么是这个形态（任务裁决 + 参数理由逐条住常量注释）
 *
 * 均匀格覆盖探针 AABB，格宽 0.05 m，每格**固定容量** 8（`indices[cell·8 + j]` 扁平表，
 * 空槽 0xFFFFFFFF 哨兵），超出容量的探针**丢弃并计数**（汇总行出声）。shader 每像素查
 * 3×3×3 邻域、候选硬上界 24、距离 > 0.08 m 的候选丢弃、权重
 * `w = max(0, dot(n_probe, N))² / (d² + eps)`、`E = Σ w·E_i(N) / Σ w`。
 *
 * ## 🔴 回退（无候选 → 体网格）为什么允许、为什么不静默
 *
 * 覆盖空洞（表面查找找不到候选的像素）比漏光（把整幅图交给付过 10 s 烘焙的坏查找）是更小
 * 的恶：回退项 = 出厂体网格，图"看起来正常"是**预期行为**，所以它必须**出声**而不是让图
 * 说话。两条独立读数：① 启动期 CPU 镜像自检（结构下界：哪些探针连自己的邻域都空）；
 * ② 运行期 fragment 原子计数（binding 51，退出收口打印；上界口径）。哈希格被清空 = 两条
 * 同时爆（自检 = 全部探针、运行计数 ≈ 每个 GI 像素），这正是本模块的阳性锚点。
 *
 * ## 确定性 = 判据的前提（同阶段 1 的三条）
 *
 * 建表按**探针下标序**先到先得填格，无哈希随机、无墙钟/地址输入 ⟹ 同一输入逐位同表；
 * shader 侧扫描序（z 最慢、y、x、格内 j）与候选上界的截断点因此都是可复现契约
 * （CPU 镜像按同一序实现，单测钉序）。
 */
namespace Knodax {

/**
 * 哈希格格宽（米）。按 1 cm 探针间距与「最近 K 在 3×3×3 内找得到」定：
 *  · 3×3×3 邻域的**保证半径 = 一格宽**（查询点在格心时最远覆盖 0.5 格，格角时也有整格）
 *    ⟹ 0.05 m 内必有格可查，而 1 cm 间距的最近探针 ≤ ~0.017 m，被 0.05 以 3 倍余量包住；
 *  · 候选上界 24 枚 ≈ 半径 √(24/π)·0.01 ≈ 0.028 m 的圆盘 ⟹ 0.05 的邻域装得下；
 *  · 格更大 → 每格探针更多 → 固定容量 8 的溢出丢弃更狠；格更小 → 表内存随 (1/格宽)³ 涨
 *    （bistro AABB ≈ 2.3 m：0.05 → 46³ ≈ 9.7 万格 ≈ 3.1 MB 扁平表，可接受）。
 */
export inline constexpr float kSurfaceConsumeCellSize = 0.025f;

/**
 * 每格固定容量（= 扁平表行宽 cellStride，经 meta 流进 shader，shader 不写死）。
 * 🔴 **2026-11-03：格宽 0.05 → 0.025，容量保持 8**。0.05 的格切过 1cm 间距的表面 ≈ 25 枚，
 * 容量 8 实测**丢弃 16873/35902（47%）**探针——那不是取舍，是近一半探针没进查找。
 * 格宽减半 ⟹ 每格 ≈ 2.5 枚 < 容量 8，溢出归零；代价 = 格表 14245 → 778k 格、
 * 内存 ~0.9MB → ~25MB（探针表本身 5.2MB）。3×3×3 邻域扫描的槽数不变（27×8），
 * 所以 shader 开销不变。**换场景/换探针密度必须重新对账这一对常数**。
 */
export inline constexpr uint32_t kSurfaceConsumeMaxPerCell = 8u;

/**
 * 每像素候选硬上界（经 meta 流进 shader）。上界钉的是**SH9 求值次数**（每候选 ≈ 27×3 乘加
 * + 权重 ≈ 100 FLOP ⟹ 24 候选 ≈ 2.4k FLOP/像素，GI 项开销的可算上限）。
 * 扫描到上界后**跳过**其余槽（不 break——分支保持只依赖已定义数据，见文件头确定性）。
 */
export inline constexpr uint32_t kSurfaceConsumeMaxCandidates = 24u;

/**
 * 候选距离上限（米，meta 存平方免开方）。0.08 = 1.6 格宽：3×3×3 邻域的角向可达
 * √3·0.05 ≈ 0.087 ⟹ 距离帽切掉的是「邻域里本来就够不着的角」与「溢出后幸存的远探针」，
 * 留下的权重下界 ≈ dot²/0.0064 ≈ 156·dot²，对比自探针 1e4·dot²——被切的本就是小权重项。
 */
export inline constexpr float kSurfaceConsumeMaxDist = 1.6f * kSurfaceConsumeCellSize;

/**
 * 权重分母软化项 eps = (最小间距 0.01)² = 1e-4。d→0 处自探针权重 = dot²/eps = 1e4·dot²，
 * 1 cm 邻探针 = dot²/(1e-4+1e-4) = 5e3·dot²——**有限且同量级** ⟹ 加权平均不退化成最近邻。
 * eps 取更小（如 1e-6）会让自探针碾压一切（1e6 vs 1e4），查找静默退化成最近邻采样，
 * 平均掉噪声的收益当场消失（这是本常量存在的唯一理由，不是随手的小数）。
 */
export inline constexpr float kSurfaceConsumeWeightEps = 1e-4f;

/** 格数上限（表内存闸门：4M 格 × 8 槽 × 4B = 128 MB 封顶）。超出 = 场景对固定格宽过大，
 *  拒建并点名 dims——不许静默截断格（截断 = 一部分探针永远查不到，而图照样"有 GI"）。 */
export inline constexpr uint64_t kSurfaceConsumeMaxCells = 4'000'000ull;

/** 空槽哨兵（CPU 建表与 shader 跳过两侧同一值；0xFFFFFFFF 不可能是合法下标——探针数 < 2³²）。 */
export inline constexpr uint32_t kSurfaceConsumeEmptySlot = 0xFFFFFFFFu;

/**
 * 建好的消费端查找结构（三张 GPU buffer 的字节 + 元数据 + 出声用的计数）。
 * 字段即 buffer：records（probeCount 条，**下标 = 探针下标**，被溢出的探针留在表里但不可达
 * ——索引映射恒等比省 5 MB 更值）、cells（cellCount × cellStride 槽）、meta（单条）。
 */
export struct SurfaceConsumeLookup {
	std::vector<RtgiSurfaceProbeRecord> records;  ///< 探针记录（下标 = 阶段 1 内存表下标）
	std::vector<RtgiSurfaceCellEntry> cells;      ///< 哈希格扁平表（空槽 = kSurfaceConsumeEmptySlot）
	RtgiSurfaceGridMeta meta{};                   ///< 全局参数（origin/dims/cellStride/距离帽…）
	uint32_t overflow = 0;                        ///< 溢出丢弃的探针数（汇总行出声）
};

namespace detail {

/**
 * 哈希格填表本体：按**探针下标序**先到先得填到第 count[cell] 槽（确定性 = 判据前提，文件头）。
 * 计数表是**建表内部量**（不进 GPU）：固定容量语义 = 满了就丢，线性探测会把「丢弃」伪装成
 * 「搬家」，溢出计数就骗人了。
 * 格坐标 = `floor((p − origin)/cellSize)`，**float 算术与 shader 逐式同**（镜像判据的前提）；
 * 上角钳 dims−1（恰在 AABB 上角的 floor 出 dims），下角不会为负（origin 是逐分量 min）。
 * @param probes 阶段 1 内存探针表（RT 原点空间）
 * @param lo     AABB 下角（= meta.origin）
 * @param[in,out] lk cells 已按 cellCount × cellStride 铺好哨兵；本函数写槽位与 overflow
 */
inline void fillSurfaceConsumeCells(std::span<const SurfaceProbe> probes, const glm::vec3& lo,
	SurfaceConsumeLookup& lk) {
	const uint32_t dims[3] = {lk.meta.dimsX, lk.meta.dimsY, lk.meta.dimsZ};
	std::vector<uint8_t> perCell(static_cast<size_t>(dims[0]) * dims[1] * dims[2], 0u);
	for (size_t i = 0; i < probes.size(); ++i) {
		const glm::vec3& p = probes[i].pos;
		uint32_t c[3] = {0u, 0u, 0u};
		for (int axis = 0; axis < 3; ++axis) {
			const float v = std::floor((p[axis] - lo[axis]) / kSurfaceConsumeCellSize);
			c[axis] = std::min<uint32_t>(static_cast<uint32_t>(v), dims[axis] - 1u);
		}
		const uint64_t cell = (static_cast<uint64_t>(c[2]) * dims[1] + c[1]) * dims[0] + c[0];
		if (perCell[cell] >= kSurfaceConsumeMaxPerCell) {
			++lk.overflow;
			continue;
		}
		lk.cells[cell * kSurfaceConsumeMaxPerCell + perCell[cell]++].probeIndex =
			static_cast<uint32_t>(i);
	}
}

}  // namespace detail

/**
 * 探针集 → 哈希格 + 记录表（**纯函数**，判据在 tests/test_rtgi_surface_consume.cppm）。
 *
 * 输入守卫（坏形态都在装配层这一跳发生，GPU 只会忠实执行）：空探针表（显式开的门不许静默
 * 降级成"没建"）；cells 长度 ≠ 探针数 × kGridCellFloats（阶段 2 的表与阶段 1 的表对不上 =
 * 接线坏了）；位置非有限（阶段 1 已滤，第二道守卫——AABB 被 NaN 污染后 dims 算得出但格全空）；
 * 格数超上限（见 kSurfaceConsumeMaxCells）。
 * 建表：AABB（RT 原点空间，float 逐分量 min/max）→ dims = max(1, ⌈extent/格宽⌉)（double 域
 * 做除再取整）→ 按**探针下标序**先到先得填格（同格内 j 递增 = 下标升序，确定性契约）；
 * 恰落在 AABB 上角的探针 floor 出 dims ⟹ **钳到 dims−1**（不是丢弃——它是合法探针）。
 * @param probes 阶段 1 内存探针表（RT 原点空间；🔴 不许从 .bin 读回，文件头红线）
 * @param cells  阶段 2 内存 SH9 cells（探针主序 × 27 float，`RtgiSurfaceBake::cells()`）
 */
export inline std::expected<SurfaceConsumeLookup, std::string> buildSurfaceConsumeLookup(
	std::span<const SurfaceProbe> probes, std::span<const float> cells) {
	if (probes.empty())
		return std::unexpected("探针表为空——阶段 1 播种没跑或一个表面没采到（覆盖度读数见 'rtgi: surface probe' 汇总行）");
	if (cells.size() != probes.size() * kGridCellFloats)
		return std::unexpected("cells 长度 " + std::to_string(cells.size()) + " ≠ 探针数 "
			+ std::to_string(probes.size()) + " × 27——阶段 1/2 的内存表对不上（接线坏了）");
	for (const SurfaceProbe& p : probes)
		if (!(std::isfinite(p.pos.x) && std::isfinite(p.pos.y) && std::isfinite(p.pos.z)))
			return std::unexpected("探针位置含非有限分量——AABB 会被 NaN 污染（阶段 1 过滤失效指纹）");
	SurfaceConsumeLookup lk;
	// ── AABB（RT 原点空间；float 逐分量，探针本来就是 float，不存在收窄损失）──
	glm::vec3 lo = probes[0].pos;
	glm::vec3 hi = lo;
	for (const SurfaceProbe& p : probes) {
		lo = glm::min(lo, p.pos);
		hi = glm::max(hi, p.pos);
	}
	// ── dims：double 域做除再 ceil（float 的 extent/0.05 在 2³² 量级坐标上会丢整），每轴 ≥ 1 ──
	const auto axisDim = [&](float extent) {
		const double d = std::ceil(static_cast<double>(extent) / kSurfaceConsumeCellSize);
		return static_cast<uint32_t>(std::max(1.0, d));
	};
	lk.meta.dimsX = axisDim(hi.x - lo.x);
	lk.meta.dimsY = axisDim(hi.y - lo.y);
	lk.meta.dimsZ = axisDim(hi.z - lo.z);
	const uint64_t cellCount = static_cast<uint64_t>(lk.meta.dimsX) * lk.meta.dimsY * lk.meta.dimsZ;
	if (cellCount > kSurfaceConsumeMaxCells)
		return std::unexpected("格数 " + std::to_string(cellCount) + " 超上限 "
			+ std::to_string(kSurfaceConsumeMaxCells) + "（dims " + std::to_string(lk.meta.dimsX)
			+ "×" + std::to_string(lk.meta.dimsY) + "×" + std::to_string(lk.meta.dimsZ)
			+ "）——场景对固定格宽过大，拒建（静默截断 = 一部分探针永远查不到）");
	// ── meta（数值常量唯一来源 = 本模块 constexpr，经 buffer 流进 shader）──
	lk.meta.originX = lo.x;
	lk.meta.originY = lo.y;
	lk.meta.originZ = lo.z;
	lk.meta.cellSize = kSurfaceConsumeCellSize;
	lk.meta.cellStride = kSurfaceConsumeMaxPerCell;
	lk.meta.maxDistSq = kSurfaceConsumeMaxDist * kSurfaceConsumeMaxDist;
	lk.meta.weightEps = kSurfaceConsumeWeightEps;
	lk.meta.maxCandidates = kSurfaceConsumeMaxCandidates;
	lk.meta.pad0 = 0u;
	// ── records：pos/normal 逐位拷贝 + SH 27 float + pad 显式 0 ──
	lk.records.resize(probes.size());
	for (size_t i = 0; i < probes.size(); ++i) {
		const SurfaceProbe& p = probes[i];
		RtgiSurfaceProbeRecord& r = lk.records[i];
		r.posX = p.pos.x;
		r.posY = p.pos.y;
		r.posZ = p.pos.z;
		r.normalX = p.normal.x;
		r.normalY = p.normal.y;
		r.normalZ = p.normal.z;
		for (uint32_t f = 0; f < kGridCellFloats; ++f)
			r.sh[f] = cells[i * kGridCellFloats + f];
		for (float& b : r.pad)
			b = 0.0f;
	}
	// ── 哈希格（本体在 detail::fillSurfaceConsumeCells——认知复杂度红线拆的刀口）──
	lk.cells.assign(static_cast<size_t>(cellCount) * kSurfaceConsumeMaxPerCell,
		RtgiSurfaceCellEntry{.probeIndex = kSurfaceConsumeEmptySlot});
	detail::fillSurfaceConsumeCells(probes, lo, lk);
	return lk;
}

/**
 * SH9 radiance 系数 → 余弦卷积辐照度（CPU 镜像）。
 * 🔴 算式 = `scene.slang::sh9Irradiance` 的**逐字转录**（系数 3.14159265/2.09439510/
 * 0.78539816 与基函数常数、l=1 的 y,z,x 序、末尾 max(r,0) 钳制全同）——两份实现的漂移
 * 由 tests/test_rtgi_surface_consume.cppm 的闭式期望值抓（DC-only 探针 = π·0.282095·c0，
 * 单 l=1 分量 = 2.09439510·0.48860251·n.y 等，出处是 shader 契约不是本函数）。
 */
export inline glm::vec3 surfaceConsumeSh9Irradiance(const std::array<float, 27>& sh,
	const glm::vec3& n) {
	const auto coef = [&](uint32_t l) {
		return glm::vec3{sh[3 * l], sh[3 * l + 1], sh[3 * l + 2]};
	};
	glm::vec3 r = 3.14159265f * coef(0) * 0.282095f;
	r += 2.09439510f * coef(1) * (0.48860251f * n.y);
	r += 2.09439510f * coef(2) * (0.48860251f * n.z);
	r += 2.09439510f * coef(3) * (0.48860251f * n.x);
	r += 0.78539816f * coef(4) * (1.09254843f * n.x * n.y);
	r += 0.78539816f * coef(5) * (1.09254843f * n.y * n.z);
	r += 0.78539816f * coef(6) * (0.31539157f * (3.0f * n.z * n.z - 1.0f));
	r += 0.78539816f * coef(7) * (1.09254843f * n.x * n.z);
	r += 0.78539816f * coef(8) * (0.54627422f * (n.x * n.x - n.y * n.y));
	return glm::max(r, glm::vec3{0.0f, 0.0f, 0.0f});
}

namespace detail {

/**
 * 查询累加器（`surfaceConsumeQuery` 的分解件——认知复杂度红线拆的刀口，判据打的是整体行为；
 * 先例 rtgi_surface_probe::detail）。
 */
struct SurfaceQueryAccum {
	float sumW = 0.0f;
	glm::vec3 sumE{0.0f, 0.0f, 0.0f};
	uint32_t collected = 0u;
};

/**
 * 处理一格：格内 j 升序（= 建表的探针下标序），空槽跳、上界跳（**跳过不 break**，文件头
 * 确定性段）、距离帽、背向跳、`w = max(0, dot(n_probe, N))² / (d² + eps)` 加权累加。
 * 判据与 `rtgi.slang::rtgiSurfaceIrradiance` 内层循环逐条同序同式（镜像的意义所在）。
 */
inline void surfaceQueryCell(const SurfaceConsumeLookup& lk, const glm::vec3& P,
	const glm::vec3& N, uint64_t cell, SurfaceQueryAccum& acc) {
	const RtgiSurfaceGridMeta& m = lk.meta;
	for (uint32_t j = 0; j < m.cellStride; ++j) {
		const uint32_t idx = lk.cells[cell * m.cellStride + j].probeIndex;
		if (idx == kSurfaceConsumeEmptySlot || acc.collected >= m.maxCandidates)
			continue;
		const RtgiSurfaceProbeRecord& r = lk.records[idx];
		const glm::vec3 d{r.posX - P.x, r.posY - P.y, r.posZ - P.z};
		const float d2 = glm::dot(d, d);
		if (d2 > m.maxDistSq)
			continue;
		const float nd = std::max(0.0f, glm::dot(glm::vec3{r.normalX, r.normalY, r.normalZ}, N));
		if (nd <= 0.0f)
			continue;
		const float w = nd * nd / (d2 + m.weightEps);
		++acc.collected;
		acc.sumW += w;
		acc.sumE += w * surfaceConsumeSh9Irradiance(r.sh, N);
	}
}

}  // namespace detail

/**
 * 表面查找的 **CPU 镜像**（与 `rtgi.slang::rtgiSurfaceIrradiance` 逐条同序同判据）：
 * 3×3×3 邻域（z 最慢、y、x；格内 j 升序）→ 逐格交 `detail::surfaceQueryCell`。
 * 无候选（含出格）= nullopt ⟹ shader 侧回退体网格。**回退不是错误**（文件头「为什么允许」），
 * 它的两条出声读数也在这里：本函数被 `countSurfaceConsumeHoles` 拿去做启动期结构自检。
 * @param P 查询点（**RT 原点空间**——调用方负责先加 surfaceParams.yzw 那一步平移）
 * @param N 查询法向（单位长）
 */
export inline std::optional<glm::vec3> surfaceConsumeQuery(const SurfaceConsumeLookup& lk,
	const glm::vec3& P, const glm::vec3& N) {
	const RtgiSurfaceGridMeta& m = lk.meta;
	const glm::vec3 f = (P - glm::vec3{m.originX, m.originY, m.originZ}) / m.cellSize;
	const glm::ivec3 c{static_cast<int>(std::floor(f.x)), static_cast<int>(std::floor(f.y)),
		static_cast<int>(std::floor(f.z))};
	if (c.x < 0 || c.y < 0 || c.z < 0
		|| c.x >= static_cast<int>(m.dimsX) || c.y >= static_cast<int>(m.dimsY)
		|| c.z >= static_cast<int>(m.dimsZ))
		return std::nullopt;
	detail::SurfaceQueryAccum acc;
	for (int dz = -1; dz <= 1; ++dz)
		for (int dy = -1; dy <= 1; ++dy)
			for (int dx = -1; dx <= 1; ++dx) {
				const int gx = c.x + dx, gy = c.y + dy, gz = c.z + dz;
				if (gx < 0 || gy < 0 || gz < 0
					|| gx >= static_cast<int>(m.dimsX) || gy >= static_cast<int>(m.dimsY)
					|| gz >= static_cast<int>(m.dimsZ))
					continue;
				detail::surfaceQueryCell(lk, P, N,
					(static_cast<uint64_t>(gz) * m.dimsY + gy) * m.dimsX + gx, acc);
			}
	if (!(acc.sumW > 0.0f))
		return std::nullopt;
	return acc.sumE / acc.sumW;
}

/**
 * 启动期覆盖自检：对**每枚探针**用自己的 (pos, normal) 跑一遍查询，数「无候选」的枚数。
 * 结构上它恒为 0 才对——探针查得到自己（d=0、dot=1、权重有限）；**非 0 = 查找结构有洞**
 * （哈希格被清空 = 全部无候选，本模块阳性锚点的读数形态）。它给的是运行期回退的**下界**
 * （像素落在探针覆盖不到的区域时镜像看不见，那由 binding 51 的 fragment 原子计数兜）。
 * O(probeCount × 27 × cellStride)，35902 枚 ≈ 毫秒级，启动期一次。
 */
export inline uint32_t countSurfaceConsumeHoles(const SurfaceConsumeLookup& lk) {
	uint32_t holes = 0;
	for (const RtgiSurfaceProbeRecord& r : lk.records) {
		if (!surfaceConsumeQuery(lk, glm::vec3{r.posX, r.posY, r.posZ},
			glm::vec3{r.normalX, r.normalY, r.normalZ}))
			++holes;
	}
	return holes;
}

}  // namespace Knodax
