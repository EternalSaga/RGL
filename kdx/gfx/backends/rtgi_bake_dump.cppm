module;
export module rtgi_bake:dump;
import kdxglm;
import kdxfmt;

/**
 * rtgi_bake 的**产物落盘与可观测性分区**（接口分区，仅兄弟分区 `:impl` import；外部
 * import rtgi_bake 拿不到，公开面一个名字都不多——先例 = rt_assembly:core 的拆法）。
 *
 * 🔴 这条缝按**职责边界**切，不是按行数找空位：本分区回答的问题是"烘焙产物怎么变成
 * 磁盘上的判据载体 + 人读的行"（失效形态 = IO 失败 / 文件名拼错 / 汇总口径漂），而
 * `:impl` 回答的是"GPU 上怎么把网格烘出来"（失效形态 = 分配/barrier/提交）。两侧红了
 * 的排查路径完全不同；`rtgi_bake_impl.cppm` 拆前 542 代码行撞 500 红线是**症状**，
 * 这两件事住一个文件才是病因。落盘契约（文件名/记录布局）的原文在
 * `shaders/rtgi_probe_grid.slang` 与本模块接口头注释，本分区只是它的执行者。
 */
import rtgi_bake;   // clang 不给 partition 单元隐式 import 主接口——必须显式（RtgiGridParams）
import :mask;       // MaskAlphaCheck（自检读数的文案与事实行）
import rtgi_probe;  // RtgiProbeRay / RtgiProbeHit / ProbeStats（IO 走 file_io）
import rtgi_probe_grid_types_generated;  // RtgiProbeGridUV（M1a 的 UV 通路记录）
import kdxstd;
import file_io;   // 文件 IO 唯一出口（内容变了才换文件 / 整读）
import kdxvk;        // vk::DeviceSize（汇总行的显存账口径）
import kdxlogger;

namespace Knodax {

namespace {

/** 把一块 POD 数组按字节看（五件 bin 落盘共用；布局由反射生成物两侧同源钉死）。 */
template <typename T>
std::span<const std::byte> asBytes(const std::vector<T>& v) {
	return {reinterpret_cast<const std::byte*>(v.data()), v.size() * sizeof(T)};
}

/** 探针坐标 dvec3 → 3×float32（probes.bin 的记录形态；收窄在**落盘边界**发生，与 rays 同规）。 */
std::vector<float> narrowPositions(const std::vector<glm::dvec3>& probes) {
	std::vector<float> out;
	out.reserve(probes.size() * 3);
	for (const auto& p : probes) {
		out.push_back(static_cast<float>(p.x));
		out.push_back(static_cast<float>(p.y));
		out.push_back(static_cast<float>(p.z));
	}
	return out;
}

}  // namespace

/** 一次落盘的成果（进汇总行；同探针 ProbeDumpResult 的形态）。 */
struct GridDumpResult {
	std::string failed;   ///< 失败文件名串（空格分隔），空 = 全部成功
	uint32_t written = 0; ///< 内容变化 ⟹ 真的换了文件的件数
	uint32_t skipped = 0; ///< 逐字节相同 ⟹ 旧文件原样保留的件数
};

/**
 * 落八件（全走 `writeIfChanged` = 内容变了才换文件；为什么"哈希输入跳过"不行 → rtgi_probe_impl
 * 的 writeIfChanged 头注释，§1.8 的因果只写那一份）。文件名里的 R/4R 是**判据可读性**的一部
 * 分：闭式侧按配置 rays_per_probe 与 kGridRayMultiplier 推出两个文件名，对不上 = 大声抛。
 * 第八件 `rtgi_grid_uv_r{4R}.bin` = M1a 的 UV 通路记录（只取高档全量，与 hits 同序）。
 *
 * 🔴 债-164：GPU 吃的是 **RT 原点空间**的探针/射线，而本仪器（`imgqa rtgi-grid`）的闭式侧
 * 按 `scene.lua` 的**绝对层**几何建世界，且判据 `guardLattice` 要 probes 与"配置 AABB 推出的
 * 格点阵"逐格相符 ⟹ **落盘边界把 rtOrigin 加回去**（double 相加、再按原有规则收窄成 f32）。
 * 平移不改变交点的 `distanceT` 与命中实例 ⟹ 工具重放绝对射线 vs 绝对几何，与 GPU 追相对射线
 * vs 相对几何给同一组结果。⚠ 这不是"把原点减两次"：GPU 侧那次减法在 `buildTlas`/射线生成处
 * 只发生一次，本处是**诊断产物的坐标约定**（probes.bin / rays.bin 仍是绝对空间）。
 */
GridDumpResult dumpGridOutputs(const RtgiGridParams& p, const glm::dvec3& rtOrigin,
	const std::vector<glm::dvec3>& probes, const std::vector<RtgiProbeRay>& rays,
	const std::vector<uint32_t>& hitInst, const std::vector<RtgiProbeGridUV>& uv,
	const std::vector<float>& cellsA, const std::vector<float>& cellsSurfaceA,
	const std::vector<float>& cellsB, const std::vector<float>& cellsSurfaceB) {
	GridDumpResult out;
	bool changed = false;
	const auto tally = [&](const std::string& name, bool ok) {
		if (!ok)
			out.failed += name + " ";
		else
			++(changed ? out.written : out.skipped);
	};
	const std::string nameA = fmt::format("rtgi_grid_cells_r{}.bin", p.raysPerProbe);
	const std::string nameB = fmt::format("rtgi_grid_cells_r{}.bin",
		p.raysPerProbe * kGridRayMultiplier);
	// 债-172：只含命中面的同形 cell（判据紧臂）。有它，"命中面项仍然逐位可对拍"这条性质
	// 在 miss 回落到天空之后依然成立——否则闭式侧拿 total 去对"面项闭式"必然对不上。
	const std::string nameSA = fmt::format("rtgi_grid_cells_surface_r{}.bin", p.raysPerProbe);
	const std::string nameSB = fmt::format("rtgi_grid_cells_surface_r{}.bin",
		p.raysPerProbe * kGridRayMultiplier);
	// 🔴 探针坐标必须先**具名持有**再取 span：`asBytes(narrowPositions(probes))` 直接把
	// asBytes 的返回值存进 auto 变量，会让那个 vector 临时量在语句结束就析构，span 悬空到
	// 后面的调用点——实机第一跑就中招（probes.bin 头 36 字节变成两个被复用的指针，格点阵
	// 对账守卫当场报「probes.bin 格点 [0.0] = -0.000000 ≠ 配置 AABB 现算 -3.5」）。
	// 其余四件的入参本来就是调用方持有的左值，没有这个问题。
	// 债-164：先加回 RT 原点（落盘约定 = 绝对空间），再走原来的收窄。
	std::vector<glm::dvec3> absoluteProbes;
	absoluteProbes.reserve(probes.size());
	for (const auto& probe : probes)
		absoluteProbes.push_back(probe + rtOrigin);
	std::vector<RtgiProbeRay> absoluteRays = rays;
	for (auto& ray : absoluteRays) {
		ray.originX = static_cast<float>(static_cast<double>(ray.originX) + rtOrigin.x);
		ray.originY = static_cast<float>(static_cast<double>(ray.originY) + rtOrigin.y);
		ray.originZ = static_cast<float>(static_cast<double>(ray.originZ) + rtOrigin.z);
	}
	const std::vector<float> probePositions = narrowPositions(absoluteProbes);
	const auto probesBytes = asBytes(probePositions);
	tally("rtgi_grid_probes.bin", file_io::writeIfChanged("rtgi_grid_probes.bin", probesBytes, changed));
	tally("rtgi_grid_rays.bin", file_io::writeIfChanged("rtgi_grid_rays.bin", asBytes(absoluteRays), changed));
	tally("rtgi_grid_hits.bin",
		file_io::writeIfChanged("rtgi_grid_hits.bin", asBytes(hitInst), changed));
	const std::string nameUV = fmt::format("rtgi_grid_uv_r{}.bin",
		p.raysPerProbe * kGridRayMultiplier);
	tally(nameUV, file_io::writeIfChanged(nameUV.c_str(), asBytes(uv), changed));
	tally(nameA, file_io::writeIfChanged(nameA.c_str(), asBytes(cellsA), changed));
	tally(nameB, file_io::writeIfChanged(nameB.c_str(), asBytes(cellsB), changed));
	tally(nameSA, file_io::writeIfChanged(nameSA.c_str(), asBytes(cellsSurfaceA), changed));
	tally(nameSB, file_io::writeIfChanged(nameSB.c_str(), asBytes(cellsSurfaceB), changed));
	return out;
}

/**
 * W-C2b：多弹射修正轮的落盘（`rtgi_grid_field_iter{k}.bin`，k = 1..轮数）。
 *
 * 每件 = **累加场** F_k = F0 + C1 + … + Ck，布局与 `rtgi_grid_cells_r*.bin` 逐字相同
 * （探针主序 × 27 float32，即 `RtgiProbeGridCell` 的落盘契约）⟹ 既有读者（imgqa）按同一条
 * 记录尺寸能直接读。第 k 轮的原始修正量 C_k 可由 F_k − F(k−1) 复原，不另存一份。
 * 全走 `writeIfChanged`（内容没变不重写；确定性 = 同一输入两次启动逐位同）。
 * @param rounds 每轮累加后的场（rounds.size() = 实际跑过的轮数；空 = 一次 IO 都不发）
 * @return true = 全部成功（含"内容相同未换"）；false = 首件 IO 失败（调用方出声）
 */
bool dumpFieldRounds(const std::vector<std::vector<float>>& rounds) {
	bool changed = false;
	for (size_t k = 0; k < rounds.size(); ++k) {
		const std::string name = fmt::format("rtgi_grid_field_iter{}.bin", k + 1u);
		if (!file_io::writeIfChanged(name.c_str(), asBytes(rounds[k]), changed))
			return false;
	}
	return true;
}

/**
 * W-C2b 的事实行（INFO；只在轮数 > 0 时打 ⟹ 默认路径的启动日志逐字不变）：
 * 每轮修正量的最大绝对值。它按轮单调下降 = Neumann 级数在收敛（|T| < 1 的经验读数）；
 * 不降 = 场/传输算子接错（如忘了减基准天空项，修正会围绕非零漏光收敛）。
 */
void logFieldRounds(uint32_t iterations, const std::vector<float>& roundMaxAbs, bool dumped) {
	auto* logger = KDXLogger::getInstance();
	if (!logger)
		return;
	std::string tail;
	for (size_t k = 0; k < roundMaxAbs.size(); ++k)
		tail += fmt::format(" C{}={:.6g}", k + 1u, roundMaxAbs[k]);
	logger->info("rtgi: grid 多弹射修正 {} 轮（命中面吃上一轮场辐照度；F = F0 + ΣCk）:{} / 落盘 {}",
		iterations, tail,
		dumped ? "rtgi_grid_field_iter{k}.bin（每轮累加场，布局同 cells）" : "🔴 失败");
}

/**
 * MASK alpha 自检的**失败文案**（空串 = 通过）。判据只有一条：违例数必须为 0——
 * "接受的表面必须是不透明的"没有任何容差可给（容差在这里等于承认"偶尔接受透明面"）。
 * `skipped > 0` 同样拒：那意味着自检对一部分射线**根本没数据**，绿色是空的。
 */
std::string maskAlphaIssue(const MaskAlphaCheck& c) {
	if (c.violations != 0u)
		return fmt::format("rtgi: MASK alpha 自检 {} 条违例（接受射线 {} 条）——首条在实例 {} "
			"UV=({:.4f},{:.4f}) 处 alpha={:.3f} < cutoff；GPU 接受了 CPU 副本判为透明的表面"
			"（纹理索引错位 / cutoff 读错 / 采样规则不一致 / alpha-test 没生效）",
			c.violations, c.acceptedRays, c.firstInstance, c.firstU, c.firstV, c.firstAlpha);
	if (c.skipped != 0u)
		return fmt::format("rtgi: MASK alpha 自检 {} 条射线没有 alpha 平面可判（接受射线 {} 条）"
			"——自检对这些射线是空的，不许当通过", c.skipped, c.acceptedRays);
	return {};
}

/** MASK alpha 自检的事实行（INFO）：判了几条、违例几条、跳过几条。 */
void logMaskAlpha(const MaskAlphaCheck& c) {
	auto* logger = KDXLogger::getInstance();
	if (!logger)
		return;
	logger->info("rtgi: MASK alpha 自检 0 违例（接受射线 {} 条逐条按 UV 复采 CPU 副本；跳过 {}）",
		c.acceptedRays, c.skipped);
}

/**
 * M1b 对拍记录（`rtgi_mask_stats.bin`，32B/实例，与 MASK 表同序）。
 *
 * 为什么要落盘而不是只打日志：这条判据要**逐材质**比"实测拒绝率 vs 贴图透明像素比例"，
 * 拿十行文本去正则解析等于把判据绑在日志格式上（格式一改判据静默失效）。记录里带上
 * `alphaBelow`（CPU 侧期望，装配层算）与 `alphaCutoff`，判据侧不需要再认识资产表。
 * 🔴 `alphaBelow = -1` = 这张图没算直方图（无纹理 / 非 MASK 路径），判据必须当"不判"，
 * 不许当"预期 0 拒绝"。
 */
struct MaskStatRecord {
    uint32_t instance;    // @0  实例下标（= objectSlot；只写 MASK 实例，但序号保留原值）
    uint32_t evaluated;   // @4  GPU：判定次数
    uint32_t rejected;    // @8  GPU：拒绝次数
    uint32_t textureId;   // @12 纹理段 id（0xFFFFFFFF = 无纹理）
    uint32_t isMask;      // @16 1 = alphaMode == MASK
    uint32_t pad;         // @20 恒 0
    float alphaBelow;     // @24 CPU 侧透明像素比例（-1 = 未算）
    float alphaCutoff;    // @28 该材质的 cutoff
};                        // 32B

/**
 * 落盘 M1b 对拍记录（只写 MASK 实例；非 MASK 实例不进文件 ⟹ 判据侧不必再过滤一遍）。
 * @param stats 逐实例记账（GPU 读回，与 `masks` 同序）
 * @param masks 装配层的 MASK 判定输入（提供 textureId/cutoff/alphaBelow）
 * @return 成功 = true；写盘失败 = false（调用方打 WARN）
 */
bool dumpMaskStats(const std::vector<RtgiProbeGridMaskStat>& stats,
	const std::vector<RtgiInstanceMask>& masks) {
	std::vector<MaskStatRecord> recs;
	for (uint32_t i = 0; i < stats.size() && i < masks.size(); ++i) {
		if (!masks[i].isMask)
			continue;
		recs.push_back(MaskStatRecord{
			.instance = i,
			.evaluated = stats[i].evaluated,
			.rejected = stats[i].rejected,
			.textureId = masks[i].textureId,
			.isMask = 1u,
			.pad = 0u,
			.alphaBelow = masks[i].alphaBelow,
			.alphaCutoff = masks[i].alphaCutoff,
		});
	}
	bool changed = false;
	return file_io::writeIfChanged("rtgi_mask_stats.bin", asBytes(recs), changed);
}

/**
 * 坏形态出声（NaN = 求交/归一化坏了；全零 = 追交/加权没跑——落一份"看起来新鲜"的坏网格
 * 正是 §1.8 点名的最贵错法，WARN 必须比文件先到人眼）。从 run 抽出来 = 认知复杂度红线，
 * 也让"落盘前必过的健康检查"在函数名上显式存在。
 */
void logGridHealth(const std::vector<float>& cellsHigh, uint32_t probeCount, uint32_t hitsHigh) {
	auto* logger = KDXLogger::getInstance();
	if (!logger)
		return;
	const auto bad = gridScanIssues(cellsHigh, probeCount);
	if (bad.nanCount > 0u)
		logger->warn("rtgi: grid 烘焙结果含 {} 个 NaN/Inf 分量——射线方向没归一 / 求交炸了 / "
			"颜色表越界读，网格不可用", bad.nanCount);
	if (bad.allZeroProbes == probeCount)
		logger->warn("rtgi: grid 烘焙**整网格全零**（hits={}）——即便有命中，SH 投影也全为 0 "
			"说明加权或归约没跑", hitsHigh);
}

/**
 * M1b 对拍的事实行（INFO，恒打）：有多少 MASK 实例、判定/拒绝各多少次。
 * 🔴 这里**不下判决**——判决（实测拒绝率是否落在 CPU 侧比例附近）住
 * `imgqa rtgi-grid --weak` 的 `rtgi-grid-mask`，判据与自检同一处；引擎只交事实，
 * 免得同一件事有两份口径。
 */
void logMaskStats(const std::vector<RtgiProbeGridMaskStat>& stats,
	const std::vector<RtgiInstanceMask>& masks, bool dumped) {
	auto* logger = KDXLogger::getInstance();
	if (!logger)
		return;
	uint64_t evaluated = 0;
	uint64_t rejected = 0;
	uint32_t instances = 0;
	for (size_t i = 0; i < stats.size() && i < masks.size(); ++i) {
		if (!masks[i].isMask)
			continue;
		++instances;
		evaluated += stats[i].evaluated;
		rejected += stats[i].rejected;
	}
	logger->info("rtgi: MASK 对拍记录 {} MASK 实例 / 判定 {} 次 / 拒绝 {} 次（{:.1f}%）→ {}",
		instances, evaluated, rejected,
		evaluated == 0u ? 0.0 : 100.0 * static_cast<double>(rejected) / static_cast<double>(evaluated),
		dumped ? "rtgi_mask_stats.bin（逐材质对拍 = imgqa rtgi-grid --weak 的 rtgi-grid-mask）"
		       : "🔴 未落盘");
}

/**
 * 打汇总行（INFO，恒打——本行是刀 5 的主要可观测产物）+ 场景无关的坏形态 WARN
 * （门关冒烟要求 warnings=0 的同一口径，先例 logProbeSummary）。
 *
 * 🔴 **格式能力读数（决定 E）是本行的第一等公民**：本机 `vulkaninfo` 不列 per-format 属性
 * （主 agent 2026-10-28 实测 `grep -c VK_FORMAT_` = 0），"RGBA32SF 能否硬件线性过滤"不许猜、
 * 不许写死成"能"——启动期现查现报，选了哪条采样路径打进日志。本刀零消费者，这条只是**把事实
 * 测出来记进日志**，真正的采样路径留给接消费者那一刀（形态先例 = 刀 3 首次读出三条设备上限）。
 */
void logGridSummary(const RtgiGridParams& p, uint32_t probeCount, uint32_t hitsA,
	uint32_t hitsB, uint32_t maskRejects, bool filterLinear, double msA, double msB,
	vk::DeviceSize rayBytes,
	vk::DeviceSize cellBytes, vk::DeviceSize planeBytes, const GridDumpResult& dumped,
	bool emitRgbCycle) {
	auto* logger = KDXLogger::getInstance();
	if (!logger)
		return;
	const uint64_t totalA = static_cast<uint64_t>(probeCount) * p.raysPerProbe;
	const uint64_t totalB = totalA * kGridRayMultiplier;
	logger->info("rtgi: grid bake {} 探针 ({}x{}x{}) / 射线 {}→{} 每探针（高档共 {} 条）/ "
		"hits {} → {}（MASK 拒绝 {}）/ RGBA32SF filterLinear={} → 采样路径 {} / 显存: rays {:.2f}MB "
		"cells {:.1f}KB planes {:.1f}KB 纹理 9×{:.1f}KB / 耗时 A {:.2f} ms B {:.2f} ms / "
		"落盘：写入 {} / 内容未变跳过 {}（文件名见 dumpGridOutputs）{}",
		probeCount, p.resX, p.resY, p.resZ, p.raysPerProbe,
		p.raysPerProbe * kGridRayMultiplier, totalB, hitsA, hitsB, maskRejects, filterLinear,
		filterLinear ? "硬件三线性（消费者可直接 sampler3D linear）"
		             : "手工 8 角点插值（RGBA32SF 不可硬件线性过滤）",
		rayBytes / 1048576.0, cellBytes / 1024.0, planeBytes / 1024.0,
		planeBytes / kGridPlaneCount / 1024.0, msA, msB, dumped.written, dumped.skipped,
		// 🔴 注入态必须打进汇总行：否则"三通道分开"的注入读数会被当成交付读数（刀 5b 实测
		// 出厂态是 0/256 非灰，两者只差这一行标注）。浅臂解析本行，见 rtgi_grid_engine。
		emitRgbCycle ? " / 🔴 发射色 = 注入的红绿蓝循环（rtgi.debug_emit_rgb_cycle，"
			 "验证通道）**本行读数不是交付态**" : "");
	if (hitsB == 0u)
		logger->warn("rtgi: grid 烘焙**全空**（{} 条射线一条不中）——射线没打出去 / TLAS 是空的 / "
			"探针 AABB 罩在场景外，网格会全零而画面照样'看着像对的'，目检骗不过这条", totalB);
}

}  // namespace Knodax
