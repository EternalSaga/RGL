module;
#include <glm/glm.hpp>   // glm::vec3（golden 射线方向的纯类型算术，非 Vulkan）
export module rtgi_bake:grid_math;

/**
 * rtgi_bake 的**格点 / 射线 / 场平面纯数学分区**（`:grid_math`）。
 *
 * ## 这条缝按什么切
 * 按**依赖方向与可测性**切：本分区只吃 `std::vector` / `glm` / 生成的纯值类型，**不 import
 * 主接口**（不认 `RtgiBakeInput` / 任何 Vulkan 类型；`RtgiGridParams` 与镜面网格容量纯函数
 * 也住本分区），因此可以在 `just test` 里闭式打；主接口这些「带类型契约的规则与缓存键」与
 * 「纯数值公式」失效形态不同轴（后者坏 = 公式/步长/容量算错，前者坏 = 键漏字段/契约漂）。
 * 主接口 `export import :grid_math;` 重新导出 ⟹ 所有既有消费者零改动。
 *
 * ## 为什么拆（触发条件与余量）
 * 第一次（方案 A）：主接口实测 489/500 代码行贴线，把无模块类型依赖的数值函数整体搬出
 * （`addEmissiveCells` 等）。第二次（C2c 设备容量自适应）：主接口加了镜面容量纯函数后
 * 487/500 贴线，按同一职责边界把 `RtgiGridParams` 与镜面网格派生/容量收敛整组搬入本分区
 * （函数体逐字不动，主接口 `export import :grid_math;` 照旧对外可见）。
 */
import kdxstd;
import scene_radiance_field_types_generated;  // kSceneSpecularCubeFaceCount（镜面 atlas 容量纯函数）

namespace Knodax {

/**
 * 高档/低档射线数倍率（误差单调性判据的"×4"）。🔴 这是**两侧共同契约**：引擎按它烘两档，
 * `imgqa rtgi-grid` 按它推高档文件名与射线上界——漂了的第一现场 = 工具读不到文件/互推失败
 * 而**大声抛**（不是静默错值），所以不另建生成物通道（同 kProbeTMin 的"出处点名"口径）。
 */
export inline constexpr uint32_t kGridRayMultiplier = 4u;

/** 一条 cell 的 float 数（9 系数 × rgb；声明处 = rtgi_probe_grid.slang，此处只给纯函数用）。 */
export inline constexpr uint32_t kGridCellFloats = 27u;

/**
 * 多弹射 Neumann 修正轮数上界（`RtgiBakeInput::fieldIterations` 的合法域 = [0, 本值]）。
 *
 * 为什么是 3：每轮是一整次 `probeCount × 4R` 的 ray query 重放（与基准高档同量级），
 * 而 albedo < 1 的 Neumann 级数在 2–3 轮后修正量已落到首轮的量级百分比以下（计划
 * docs/ssgi_gtao_plan.md §2.3 的"至少 2–3 轮"）。上界是**输入校验**的判据（超了硬失败），
 * 不是渲染画质开关：调大它必须同时有预算读数（V20）。
 */
export inline constexpr uint32_t kMaxGridFieldIterations = 3u;

/**
 * 修正轮数是否在合法域内（纯函数，`RtgiBake::run` 的输入守卫与单测共用同一条判据）。
 * @param iterations 配置来的轮数（0 = 不跑修正）
 * @return true = 可烘
 */
export inline bool gridFieldIterationsValid(uint32_t iterations) {
	return iterations <= kMaxGridFieldIterations;
}

/**
 * 把一轮修正量并进累加场并返回本轮的最大绝对值（W-C2b）。
 *
 * 纯函数（无设备）⟹ 单测直接打：`Fk = F(k−1) + Ck` 是「F 是 Neumann 级数和」这条语义的
 * **唯一实现点**（写成覆盖 `field = correction` = 只剩最后一轮；maxAbs 读数照样单调下降、
 * 落盘的场却是错的，没有别的读数会响）。长度不等 = 调用方坏了：只算较短段（不越界读），
 * 返回值也只覆盖那一段。
 * @param[in,out] field 累加场（F(k−1) → Fk）
 * @param correction 本轮修正量 Ck
 * @return max |Ck|（收敛读数；空修正 = 0 且 field 不动）
 */
export inline float accumulateFieldRound(std::vector<float>& field,
	const std::vector<float>& correction) {
	const size_t n = std::min(field.size(), correction.size());
	float maxAbs = 0.0f;
	for (size_t i = 0; i < n; ++i) {
		field[i] += correction[i];
		maxAbs = std::max(maxAbs, std::abs(correction[i]));
	}
	return maxAbs;
}

/**
 * 方案 A：把自发光探针场 S_emit 的 SH9 cells 逐元素加进基准总传输 F0
 * （$F_0^{new} = F_0 + S_{emit}$，SH9 线性）。
 *
 * 纯函数（无设备）⟹ 单测直接打：它是方案 A「自发光场前置并入 F0」的**唯一叠加实现点**
 * （写成覆盖 `field = emissiveCells` = 丢失天空/命中面基准项）。尺寸不等 = 两个场不同网格
 * （调用方坏了）：不修改 `field`、不越界读、返回 false（硬失败由调用方报，不许静默加短段
 * 把自发光错位叠到别的探针上）。
 * @param[in,out] field 基准总传输 cells（探针主序，长度 = probeCount × `kGridCellFloats`）
 * @param emissiveCells 自发光场 cells（同布局；长度须与 `field` 相等且非空）
 * @return true = 已逐元素相加；false = 长度不等/空（`field` 逐位不动）
 */
export inline bool addEmissiveCells(std::vector<float>& field,
	const std::vector<float>& emissiveCells) {
	if (field.empty() || field.size() != emissiveCells.size())
		return false;
	for (size_t i = 0; i < field.size(); ++i)
		field[i] += emissiveCells[i];
	return true;
}

/**
 * 纹理平面数 = SH 系数数（每系数一枚 RGBA32F 3D 纹理，texel.rgb = c_l.rgb、a = 0；
 * 汇总行"纹理 9×"与显存账共用本常数。工具侧经日志读数对账，不另抄——决定 E 的存储映射）。
 */
export inline constexpr uint32_t kGridPlaneCount = 9u;
/** `g_skyUnocc` 尾部为每格天空追加的载荷条数：2 枚 texel = (方向xyz, pad) + (权重RGB, pad)。 */
export inline constexpr uint32_t kGridSkyVisPayloadPerCell = 2u;
static_assert(kGridPlaneCount * 3u == kGridCellFloats,
	"每平面 3 通道 × 9 平面必须等于一条 cell 的 float 数（27）");

/**
 * 把探针主序的累加场打包成 9 枚 3D 纹理的**平面主序 texel 字节**（W-C3a）。
 *
 * 布局（与基准烘焙 shader 写 `g_planes` 的映射逐 texel 相同：
 * `g_planes[l * probeCount + p] = float4(c_l.r, c_l.g, c_l.b, 0)`）：
 *   out[((l * probeCount) + p) * 4 + c] = field[p * kGridCellFloats + l * 3 + c]  (c = 0,1,2)
 *   out[((l * probeCount) + p) * 4 + 3] = 0
 * 其中 `l` = SH 系数（`kGridPlaneCount` 枚平面对应 9 个系数，顺序同 `RtgiProbeGridCell`），
 * `p` = 探针（`gridProbeIndex` 序）；`field` 是 `bakeFieldRounds` 的最终累加场 F_k。
 *
 * 纯函数（零设备依赖）⟹ 单测直接打；平面主序与探针主序不可互换、a 必须恒 0（shader 只读 rgb，
 * 但平面 texel 的 a 若沾上系数值 = 打包布局违规、RGBA32F 显存内容错）。
 * @param field 探针主序累加场（长度必须恰为 `probeCount * kGridCellFloats`）
 * @param probeCount 探针数
 * @return 平面主序 float 数组（长度 = `kGridPlaneCount * probeCount * 4`）；
 *         **形状不合法**（`probeCount == 0` 或长度不匹配）返回空 vector，不越界读、不猜
 */
export [[nodiscard]] inline std::vector<float> packGridFieldPlanes(
	const std::vector<float>& field, uint32_t probeCount) {
	if (probeCount == 0u
		|| field.size() != static_cast<size_t>(probeCount) * kGridCellFloats)
		return {};
	std::vector<float> planes(
		static_cast<size_t>(kGridPlaneCount) * probeCount * 4u, 0.0f);
	for (uint32_t plane = 0; plane < kGridPlaneCount; ++plane)
		for (uint32_t probe = 0; probe < probeCount; ++probe)
			for (uint32_t c = 0; c < 3u; ++c)
				planes[(static_cast<size_t>(plane) * probeCount + probe) * 4u + c]
					= field[static_cast<size_t>(probe) * kGridCellFloats
						+ static_cast<size_t>(plane) * 3u + c];
	return planes;
}

/**
 * 第 i 条 golden 序列球面方向（单位向量，y-up；CPU 生成、逐条落盘——决定 B 的射线来源）。
 *
 * Kronecker 序列 `{i·α}`、`{i·β}`，α = 1/ρ、β = 1/ρ²，ρ = 塑数（x³ = x + 1 的唯一实根，
 * 字面量即推导：1, α, β 有理无关 ⟹ 序列在环面上均匀分布，且**任意前缀**都均匀——
 * 这正是"同一探针、射线数 ×4"要的前缀性质：低档 R 条 = 高档 4R 条的前 R 条，
 * 单调性判据比较的才是同一批方向上的噪声收敛，而不是两批不同方向的差）。
 *
 * 🔴 与分层随机/逐帧重掷的差别（`docs/rtgi_plan.md` §8 确定性三条）：本序列无帧号输入、
 * 无种子状态，第 i 条恒等第 i 条——两次启动逐位同（`writeIfChanged` 的"内容没变不重写"成立）。
 */
export inline glm::vec3 gridGoldenRay(uint32_t i) {
	constexpr double rho = 1.3247179572447460;  // 塑数（x³=x+1 唯一实根）
	constexpr double alpha = 1.0 / rho;
	constexpr double beta = alpha * alpha;
	constexpr double twoPi = 6.283185307179586476925286766559;  // 2π（球面参数化用，非 SH 约定）
	const double zArg = (static_cast<double>(i) + 0.5) * alpha;
	const double z = 1.0 - 2.0 * (zArg - std::floor(zArg));  // z ∈ (−1, 1]
	const double pArg = static_cast<double>(i) * beta;
	const double phi = twoPi * (pArg - std::floor(pArg));
	const double r = std::sqrt(std::max(0.0, 1.0 - z * z));
	// y-up：极轴落在 y（引擎世界系），x/z 是赤道面。收窄到 float32 是 buffer 布局必需。
	return glm::vec3{static_cast<float>(r * std::cos(phi)), static_cast<float>(z),
		static_cast<float>(r * std::sin(phi))};
}

/**
 * 网格参数（configs/runtime.lua `rtgi.grid` 子表，决定 F；默认值唯一真相源 =
 * `RuntimeConfig::rtgiGrid*` 成员初始化，本 struct 的默认只是"未注入配置时的同值兜底"，
 * 装配层永远从 RuntimeConfig 显式构造它）。
 *
 * 🔴 AABB 在**装配层**从同一份场景配置读出后，经 `toRelative(·, rtOrigin)` 换成 **RT 原点空间**
 * （与 TLAS 实例矩阵同一个空间，债-164）；闭式侧解析的是**同一份配置的绝对值**，落盘的
 * probes/rays 也会在边界加回绝对空间 ⟹ 两侧仍是同一个世界映射。不许任何一侧"自动算包围盒"
 * （第二个来源，场景一改就漂）。
 */
export struct RtgiGridParams {
	glm::dvec3 aabbMin{-4.0, 0.5, -4.0};  ///< 下 corner（含）
	glm::dvec3 aabbMax{4.0, 4.5, 4.0};    ///< 上 corner（含）；须逐分量 > aabbMin
	uint32_t resX = 8, resY = 4, resZ = 8;  ///< 每维格点数（**含两端点**，各须 ≥ 2）
	uint32_t raysPerProbe = 256;            ///< 低档射线数 R（高档恒 = R·kGridRayMultiplier）
};

/** 探针总数（= 三维格点乘积；0 = 非法输入，由 `RtgiBake::run` 拒，纯函数不拒）。 */
export inline uint32_t gridProbeCount(const RtgiGridParams& p) {
	return p.resX * p.resY * p.resZ;
}

/**
 * 镜面探针网格的探针数上限（2 枚 cube atlas × 设备 maxArrayLayers=8192 → 每枚 floor(8192/6)=1365
 * 枚；2×1365 = 2730）。镜面场是低频反射，不需要跟漫反射体场同样密的格点；超过容量时自动推导
 * 一档同 AABB 的较粗镜面网格（见 `specularGridParams`），避免把整个镜面场跳过回落无遮挡 skybox。
 */
export inline constexpr uint32_t kSpecularGridMaxProbes = 2730u;

/** 网格探针总数（uint64；specularGridParams 的预算判据用，防乘溢出）。 */
export inline uint64_t gridProbeCount64(const RtgiGridParams& p) {
	return static_cast<uint64_t>(p.resX) * p.resY * p.resZ;
}

/** 镜面网格单轴缩放：floor(n × scale) 夹到 [2, n]（§specularGridParams 的派生步）。 */
export inline uint32_t specularScaledAxis(uint32_t n, double scale) {
	const uint32_t v = static_cast<uint32_t>(std::floor(static_cast<double>(n) * scale));
	return std::max(2u, std::min(v, n));
}

/** 按轴下标读镜面网格分辨率（0=x/1=y/2=z）。 */
export inline uint32_t gridResAxis(const RtgiGridParams& p, uint32_t axis) {
	if (axis == 0u) return p.resX;
	if (axis == 1u) return p.resY;
	return p.resZ;
}

/** 按轴下标写镜面网格分辨率（仅 0..2；调用方保证）。 */
export inline void setGridResAxis(RtgiGridParams& p, uint32_t axis, uint32_t value) {
	if (axis == 0u) p.resX = value;
	else if (axis == 1u) p.resY = value;
	else p.resZ = value;
}

/** 逐次削减当前最大轴（每轴下限 2）直到乘积 ≤ 预算；预算内原样返回。 */
export inline RtgiGridParams clampGridResToBudget(RtgiGridParams out, uint32_t maxProbes) {
	while (gridProbeCount64(out) > maxProbes) {
		uint32_t bestAxis = 3u;
		uint32_t bestValue = 2u;
		for (uint32_t axis = 0u; axis < 3u; ++axis) {
			const uint32_t v = gridResAxis(out, axis);
			if (v > bestValue) {
				bestValue = v;
				bestAxis = axis;
			}
		}
		if (bestAxis == 3u)
			break;
		setGridResAxis(out, bestAxis, bestValue - 1u);
	}
	return out;
}

/**
 * 从漫反射网格派生镜面探针网格：同一 AABB、同一 RT 原点空间，仅把三轴格点数等比收紧到
 * `maxProbes` 预算内（每轴至少 2；预算内或 maxProbes=0 原样返回）。确定性纯函数：
 * 引擎烘焙、缓存校验与单测共用同一份，不由各调用点另算。
 */
export inline RtgiGridParams specularGridParams(const RtgiGridParams& diffuse,
	uint32_t maxProbes = kSpecularGridMaxProbes) {
	const uint64_t product = gridProbeCount64(diffuse);
	if (maxProbes == 0u || product <= maxProbes)
		return diffuse;
	const double ratio = static_cast<double>(maxProbes) / static_cast<double>(product);
	const double scale = std::pow(ratio, 1.0 / 3.0);
	RtgiGridParams out = diffuse;
	out.resX = specularScaledAxis(diffuse.resX, scale);
	out.resY = specularScaledAxis(diffuse.resY, scale);
	out.resZ = specularScaledAxis(diffuse.resZ, scale);
	return clampGridResToBudget(out, maxProbes);
}

/** 镜面 atlas 至多两枚（`rtgi_specular_bake` 的容器/描述符/缓存段布局上限）。 */
export inline constexpr uint32_t kSpecularMaxAtlases = 2u;

/**
 * 设备数组层上限 → 镜面探针容量（每探针 6 个 cube 面层，至多 maxAtlases 枚 atlas）。
 * maxArrayLayers < 6 ⟹ 一枚 cube 都装不下，返回 0（= 设备不支持；调用方按硬失败处理）。
 */
export inline uint32_t specularMaxProbesForMaxLayers(uint32_t maxArrayLayers,
	uint32_t maxAtlases = kSpecularMaxAtlases) {
	if (maxArrayLayers < kSceneSpecularCubeFaceCount)
		return 0u;
	return (maxArrayLayers / kSceneSpecularCubeFaceCount) * maxAtlases;
}

/**
 * 把期望镜面网格收敛到设备容量（maxProbes；0 或已满足 = 原样返回）。
 * 保持 AABB/raysPerProbe 等其他字段不变：循环把**当前最大且 >1** 的轴减 1 直到
 * gridProbeCount ≤ maxProbes（各轴下限 1；确定性纯函数，设备容量自适应唯一消费点）。
 */
export inline RtgiGridParams fitSpecularGridToCapacity(const RtgiGridParams& desired,
	uint32_t maxProbes) {
	if (maxProbes == 0u || gridProbeCount64(desired) <= maxProbes)
		return desired;
	RtgiGridParams out = desired;
	while (gridProbeCount64(out) > maxProbes) {
		uint32_t bestAxis = 3u;
		uint32_t bestValue = 1u;
		for (uint32_t axis = 0u; axis < 3u; ++axis) {
			const uint32_t v = gridResAxis(out, axis);
			if (v > bestValue) {
				bestValue = v;
				bestAxis = axis;
			}
		}
		if (bestAxis == 3u)
			break;
		setGridResAxis(out, bestAxis, bestValue - 1u);
	}
	return out;
}


}  // namespace Knodax
