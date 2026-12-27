module;
// GMF 只放第三方头（STL 走 import rlstd，Vulkan 类型一个都不出现在本接口里——先例 rtgi_probe）。
#include <glm/glm.hpp>   // glm::dvec3 / glm::vec3（格点阵与射线的纯类型算术，非 Vulkan）
export module rtgi_bake;

import rlstd;
import vk_device;
import vk_resources;
import vkerror;
import coordinate_rebase;  // wetAnchorOffset(SpaceRt, SpaceWet)：rtOrigin − wetSceneAnchor 唯一换算入口
import coordinate_space;  // Origin<SpaceRt> / Origin<SpaceWet>（原点身份 tag）
export import runtime_config;  // WetTuning / SsrTuning（RtgiWetBakeParams 的公开成员类型 + 默认值唯一真相源）
// 命中面着色的灯契约 = 前向同一份生成物（GpuLight；数量运行期决定）
import lights_types_generated;
// 射线元素契约**复用刀 4 那一份**（RtgiProbeRay）：烘焙射线与探针射线是同一个字节形态，
// 造第二个"射线 struct" = 第二个真相源（AGENTS 哲学第 1 条）。export import 同 rtgi_probe：
// 消费者不必单独 import 生成物模块。
export import rtgi_probe_types_generated;
// M1b 自检吃逐射线 UV 记录（`RtgiProbeGridUV`）：判"GPU 接受的射线落在不透明 texel 上"
// 需要它，理由见 maskAlphaSelfCheck。
export import rtgi_probe_grid_types_generated;
// W-C1 镜面探针记录契约（SceneSpecularProbe / kSceneSpecularCubeFaceCount）：CPU 探针表
// 生成（C2c-0）返回该类型，随主接口 re-export（纯值零设备 ⟹ rlbase）。
export import scene_radiance_field_types_generated;
// MASK 判定输入 / alpha 平面 / 自检读数都住 `:mask` 分区（纯 CPU 判据，单测直接打）——
// 这里 re-export，装配层与主接口消费者照旧只 import rtgi_bake。
export import :mask;

/**
 * rtgi_bake —— 世界空间 SH9 辐照度探针网格的**启动期一次性烘焙**（RTGI 批 2 刀 5，rlgfx）。
 * brief 全文 = `git:docs/rtgi批2_场景TLAS.md` §1.11（六条设计决定的原文）；本头注释只记模块边界。
 *
 * ## 它交付什么、不交付什么
 *
 * 交付：一张 `resX×resY×resZ` 的三维探针网格，每探针 9 个 **radiance 投影系数**（SH9，基函数
 * = `shaders/sh9.slang`，与 `scene.slang::irradianceSH` / `env_sh.cppm::shBasis` 同一约定——
 * 决定 A），由 ray query 追 TLAS 烘出，落盘供 `imgqa rtgi-grid` 闭式对拍。
 * 🔴 **它不逐帧、不进渲染图，但并非零消费者**：烘出的 9 枚 SH9 3D 图由
 * `Resources::installRtgiGridImages` 装进 `light.frag` 的 GI 采样槽（binding 36..44），
 * 是 GI 的**共享 provider**：`gi = baked` 直接消费它；`gi = realtime` 现行 = ReSTIR 生产段 +
 * 共享去噪尾（legacy `rtgi_history_fix` 已退役，生产段不再读这份探针先验）。两条路径共用同一份
 * bake，切换不重烘、不重启
 * （见 skill `rgl-render-feature` 的「复杂链（RTGI 桥）」一节）。
 *
 * ## 为什么不是"图外第 5 个逐帧客户"（§1.11.1 的红字，别读漂）
 *
 * 本模块与刀 4 探针同档 = **启动期一次性**（自带 CB、随提交 waitIdle，先例 env_prefilter /
 * mip_gen / rtgi_probe），不占 `kOffGraphWorkCount`、不碰 `RgPassKind`、不触发债-16 ②
 * （那条账记的是**逐帧**图外 compute）。每帧化/增量重烘是形式 2/3 的事，届时才裁纳图。
 *
 * ## 两次烘焙 = 误差单调性判据的机器形态（决定 D）
 *
 * 同一批射线（golden 序列的**前缀性质**：低档 R 条 = 高档 4R 条的前 R 条，`gridGoldenRay`）、
 * 同一组探针，`raysPerProbe` 取 R 与 4R 各烘一次、各落一份 `.bin`。闭式侧判
 * `dev(R)/dev(4R) ≥ 1.5`（MC 噪声按 1/√N 收敛；写死 2.0 会把 GPU float 噪声读成失败——
 * 阈值住在工具侧，本模块只负责把两档都烘出来）。
 *
 * ## 落盘契约（工具 `imgqa rtgi-grid` 的读入面；五件全走 `writeIfChanged`）
 *
 *  · `rtgi_grid_probes.bin` = 探针数 × 3×float32（世界坐标，**绝对空间**——GPU 侧吃相对空间，
 *    落盘边界把 RT 原点加回，见 `dumpGridOutputs`；格点序 = `gridProbeIndex`）
 *  · `rtgi_grid_rays.bin`   = 探针数 × 4R × `RtgiProbeRay`（24B，决定 B：闭式侧**重放这批射线**；
 *    同样落绝对空间，理由同上）
 *  · `rtgi_grid_hits.bin`   = 探针数 × 4R × uint32（0 = miss，k+1 = instanceIndex k；逐射线
 *    命中事实 = 闭式侧"追交对不对"的逐条对拍面，刀 4b-1 的逐像素形态在网格里的等价物。
 *    两档各写各的，落盘在高档之后 ⟹ 文件 = 高档全量，低档判据读每探针前缀）
 *  · `rtgi_grid_cells_r{R}.bin` / `rtgi_grid_cells_r{4R}.bin` = 探针数 × `RtgiProbeGridCell`
 *    （108B，布局声明处 = `shaders/rtgi_probe_grid.slang` 文件头）
 * 🔴 探针坐标**落盘**而不是让闭式侧按公式重算：格点阵公式只有一份（本文件），闭式侧读产物 +
 * 用配置里的 AABB/分辨率**对账**它（`imgqa rtgi-grid` 的守卫），公式漂了当场响。
 *
 * ## 门关态零 Vulkan 调用（红线，同 rtgi_probe）
 *
 * 构造只存引用与门位；buffer / 纹理 / 描述符槽 / shader object 全部**惰性**到 `run()`。
 * 门 = `rtgiEnabled`（设备创建期量）：门关时装配层根本不调 `run()`——出厂态"网格烘焙产生
 * 零命令"由这条构造性保证（三枚截图锚逐位不变的前提），判据 = 门关冒烟日志里没有本模块
 * 任何一行 + `imgqa rtgi-grid` 的门关臂。
 *
 * ## 生命周期红线（AGENTS §生命周期红线）
 *
 * 本类持有 shader object、全部烘焙 VmaBuffer/VmaImage 与描述符堆槽（清单 = `Impl` 的成员声明序，不在注释里抄数）。
 * 装配层必须把它声明在 `DeviceContext` / `Resources` **之后**、与 `rtAssembly` 同作用域
 * （描述符引用 TLAS 设备地址 ⟹ 析构序必须"先毁本类、再毁 TLAS"，同 rtgi_probe 那条）。
 */
namespace RGL {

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

/**
 * 格点 → 一维下标（**落盘顺序**，闭式侧按同一公式对账：x 最快、z 最慢的 row-major）。
 * 下标 = (iz·resY + iy)·resX + ix。
 */
export inline uint32_t gridProbeIndex(const RtgiGridParams& p, uint32_t ix, uint32_t iy,
	uint32_t iz) {
	return (iz * p.resY + iy) * p.resX + ix;
}

/**
 * 格点 → 世界坐标（**单元中心**均匀格点阵：t = (i+0.5)/n，n ≥ 1）。
 * n = 1 时返回 AABB 中心（退化；`run` 在创建期就拒 n < 2，纯函数不炸是为了单测能钉这条边界）。
 */
export inline glm::dvec3 gridProbePosition(const RtgiGridParams& p, uint32_t ix, uint32_t iy,
	uint32_t iz) {
	const auto axis = [](double lo, double hi, uint32_t i, uint32_t n) {
		const uint32_t cells = std::max(n, 1u);
		return lo + (hi - lo) * (static_cast<double>(i) + 0.5) / static_cast<double>(cells);
	};
	return {axis(p.aabbMin.x, p.aabbMax.x, ix, p.resX),
		axis(p.aabbMin.y, p.aabbMax.y, iy, p.resY),
		axis(p.aabbMin.z, p.aabbMax.z, iz, p.resZ)};
}

/**
 * 全部探针坐标（**落盘顺序** = `gridProbeIndex`；probes.bin 的内容就是它逐字节转存）。
 * @return gridProbeCount(p) 个坐标
 */
export inline std::vector<glm::dvec3> gridProbePositions(const RtgiGridParams& p) {
	std::vector<glm::dvec3> out;
	out.reserve(gridProbeCount(p));
	for (uint32_t iz = 0; iz < p.resZ; ++iz)
		for (uint32_t iy = 0; iy < p.resY; ++iy)
			for (uint32_t ix = 0; ix < p.resX; ++ix)
				out.push_back(gridProbePosition(p, ix, iy, iz));
	return out;
}

/**
 * 镜面探针覆盖半径（C2c-0，纯元数据；米）：探针位于格单元中心，半径为半单元对角线
 *   spacing_k = res_k ≥ 1 ? (aabbMax_k − aabbMin_k)/res_k : 0（double 域）
 *   radius = 0.5 · |spacing|
 * 🔴 不用于查找加权：查找复用 `sceneRadianceFieldUvw/Tap/probeIndex` 三线性混合；本值只作
 * 覆盖/有效性元数据（探针表记录与诊断），不许在 shader 里另写距离加权第二套。
 */
export inline float specularProbeRadius(const RtgiGridParams& p) {
	const auto spacing = [](double lo, double hi, uint32_t n) {
		if (n <= 1u)
			return 0.0;
		return (hi - lo) / static_cast<double>(n);
	};
	const glm::dvec3 step{spacing(p.aabbMin.x, p.aabbMax.x, p.resX),
		spacing(p.aabbMin.y, p.aabbMax.y, p.resY),
		spacing(p.aabbMin.z, p.aabbMax.z, p.resZ)};
	return static_cast<float>(0.5 * glm::length(step));
}

/** 镜面 atlas 总层数 = kSceneSpecularCubeFaceCount × probeCount（与 header 同式）。 */
export inline uint32_t sceneSpecularAtlasLayers(uint32_t probeCount) {
	return probeCount * kSceneSpecularCubeFaceCount;
}

/** 镜面 atlas 单个 texel 的字节数（RGBA16F，2 字节 × 4 通道；缓存/传输尺寸唯一来源）。 */
export inline constexpr uint32_t kSpecularAtlasTexelBytes = 8u;

/** 镜面 mip level 面边长（= max(1, faceSize >> level)；faceSize 为 2 的幂）。 */
export inline uint32_t rtgiSpecularMipSize(uint32_t faceSize, uint32_t level) {
	return level >= 32u ? 1u : std::max(1u, faceSize >> level);
}

/**
 * 单枚镜面 atlas 的全 mip 原始字节数（RGBA16F，layers = probesInAtlas × 6）：
 * sum_{level=0..mipCount−1} mipSize² × layers × kSpecularAtlasTexelBytes。
 * 缓存 payload 的 atlas 字节布局 = 逐 mip 递增、每 mip 内保持 layer 主序（与
 * `vkCmdCopyImageToBuffer` 的 layerCount 连续拷贝同序）。
 */
export inline uint64_t rtgiSpecularAtlasBytes(uint32_t probesInAtlas, uint32_t faceSize,
	uint32_t mipCount) {
	if (probesInAtlas == 0u || mipCount == 0u)
		return 0u;
	const uint64_t layers = static_cast<uint64_t>(probesInAtlas) * kSceneSpecularCubeFaceCount;
	uint64_t texels = 0u;
	for (uint32_t level = 0u; level < mipCount; ++level) {
		const uint64_t side = rtgiSpecularMipSize(faceSize, level);
		texels += side * side;
	}
	return texels * layers * kSpecularAtlasTexelBytes;
}

/**
 * 生成镜面探针表（C2c-0，顺序 = `gridProbeIndex` / `gridProbePositions`：x 最快、z 最慢）。
 * 位置为 RT 原点空间（与 `RtgiGridParams` 同空间，窄到 float32 进记录）；`radius` =
 * `specularProbeRadius(p)`（覆盖元数据）；`atlasLayer = probeIndex × 6`（该探针六面首层号）；
 * `flags` 从 `probeFlags` 原样取；`pad0/pad1` 显式 0。
 * @param p 网格参数（AABB/res 唯一真相源）
 * @param probeFlags 每探针 flags（长度必须 == `gridProbeCount(p)`；不匹配返回空，不越界/不猜）
 * @return 探针表；形状不合法 = 空 vector
 */
export [[nodiscard]] inline std::vector<SceneSpecularProbe> buildSceneSpecularProbes(
	const RtgiGridParams& p, const std::vector<uint32_t>& probeFlags) {
	const uint32_t count = gridProbeCount(p);
	if (count == 0u || probeFlags.size() != static_cast<size_t>(count))
		return {};
	const std::vector<glm::dvec3> positions = gridProbePositions(p);
	const float radius = specularProbeRadius(p);
	std::vector<SceneSpecularProbe> out;
	out.reserve(count);
	for (uint32_t i = 0; i < count; ++i) {
		const glm::dvec3& pos = positions[i];
		out.push_back(SceneSpecularProbe{
			.posX = static_cast<float>(pos.x),
			.posY = static_cast<float>(pos.y),
			.posZ = static_cast<float>(pos.z),
			.radius = radius,
			.atlasLayer = i * kSceneSpecularCubeFaceCount,
			.flags = probeFlags[i],
			.pad0 = 0u,
			.pad1 = 0u,
		});
	}
	return out;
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
 * 生成全部烘焙射线（**落盘顺序** = 探针主序 × 每探针 4R 条；低档吃每探针的前 R 条——
 * `rayStride` 进 push 就是这条布局的声明）。原点 = 探针坐标（**RT 原点空间**，与 TLAS 同一空间；
 * 落盘时由 `dumpGridOutputs` 加回绝对空间，追交的 distanceT/命中实例平移不变）。
 */
export inline std::vector<RtgiProbeRay> gridGenerateRays(const RtgiGridParams& p) {
	const auto probes = gridProbePositions(p);
	const uint32_t rays = p.raysPerProbe * kGridRayMultiplier;
	std::vector<RtgiProbeRay> out(static_cast<size_t>(probes.size()) * rays);
	for (size_t pr = 0; pr < probes.size(); ++pr)
		for (uint32_t i = 0; i < rays; ++i) {
			const glm::vec3 d = gridGoldenRay(i);
			out[pr * rays + i] = RtgiProbeRay{
				.originX = static_cast<float>(probes[pr].x),
				.originY = static_cast<float>(probes[pr].y),
				.originZ = static_cast<float>(probes[pr].z),
				.dirX = d.x, .dirY = d.y, .dirZ = d.z,
			};
		}
	return out;
}

/**
 * 每实例的几何访问信息（M1：命中处读顶点池拿 UV）。
 * 装配层从 `MeshRef` → `AssetTable::get` 取；长度必须 = `instanceCount`。
 */
export struct RtgiInstanceGeometry {
	/** 顶点池 BDA + per-primitive 字节偏移（= `MeshAsset::vertexOffset`）。 */
	uint64_t vertexAddress = 0;
	/** 单顶点字节步长（48 = ModelVertex / 24 = builtin Vertex；0 = 非法）。 */
	uint32_t vertexStride = 0;
	/** Scene data 的 ObjectDraw 下标（M1a 不消费；M1b 取 alphaCutoff）。 */
	uint32_t objectSlot = 0;
	/**
	 * 拓扑字段（W-C4 缓存键；均来自 `MeshAsset`，非设备地址）：
	 * 顶点/三角形/索引个数。它们与 `vertexStride`/`objectSlot` 一起决定追交与 UV 读取的几何形状；
	 * 设备地址（`vertexAddress`）**不进键**（换设备/重分配不该让缓存失效）。
	 */
	uint32_t vertexCount = 0;
	uint32_t triangleCount = 0;
	uint32_t indexCount = 0;
	/**
	 * 装配层给出的稳定网格内容键（W-C4）：有 `UploadedAssets` 的 CPU 顶点源时 =
	 * 该资产 `ModelVertex[]` 字节的 FNV 内容哈希；无 CPU 源 = 0。**永远不是设备地址**。
	 */
	uint64_t meshContentKey = 0;
};

/**
 * 债-172 的天空表数据（一次性备好、由 `prepare` 上传）。
 *
 * 🔴 **声明住主接口、定义住 `:sky` 分区**（先例 = `rtgi_probe` 的 `readFileBytes`）：表面探针
 * 烘焙（`rtgi_surface_bake`）要复用建表——分区对模块外不可见（`import rtgi_bake:sky;` 非法），
 * 而主接口 `export import :sky` 会成环（`:sky` import 主接口；环的实录 → rtgi_bake_mask.cppm
 * "住本分区（而非主接口）是为了断环"那条——同一条规则的用法在这里取反向：要跨模块复用的
 * 声明只能上主接口）。拆成独立分区的理由不变 = **失效形态不同**：`:sky` 坏在"表/解码/覆盖"
 * （纯 CPU，单测够得着），`prepare` 坏在"GPU 资源装配"。
 */
export struct SkyTableData {
	std::vector<RtgiSkyBaseFace> base;   ///< 20 × 三边平面
	std::vector<RtgiSkyCell> cells;      ///< 20·4^level × 三边平面 + 面均值
	std::vector<RtgiProbeGridPlaneTexel> unocc;  ///< 9 × 未遮挡天空 SH（减法契约第一项）
	/**
	 * 每格的**分箱立体角**（sr；Σ 全部 = 4π）。来源 = `env_sh::IcoSkyTable::cellSolid`，
	 * 🔴 **只住 CPU 侧**——它不进 `RtgiSkyCell`（那是 shader 契约，加字段 = 改布局 = 动反射产物 +
	 * 动烘焙逐位锚），而天空亮格划分（`selectDominantSkyCell`）算通量必须有它。
	 * 与 `cells` 同长同序（分箱侧本来就是逐面写的）。
	 */
	std::vector<float> cellSolid;
};

/**
 * 把天空表的**辐亮度**部分（`cells.meanRGB` + `unocc` SH9）乘一次 `envIntensity`。
 *
 * 🔴 单一消费点：环境强度只在这里进 GI 数据。下游（探针烘焙、ReSTIR miss/NEE、镜面探针）
 * 读到的天空表**已含** envIntensity，不许再乘第二遍（旧形态就是只有镜面探针乘了、
 * 三条漫反射路径全漏乘，同一个配置在镜面和漫反射里差一个 envIntensity 的倍数）。
 * `base` / `cellSolid` 只描述几何与立体角，不缩放；`envIntensity=1` 时逐位恒等。
 * @param table 天空表（就地缩放） @param envIntensity 环境强度（= SceneEnv.intensity）
 */
export void scaleSkyTableRadiance(SkyTableData& table, float envIntensity);

/**
 * 建表：解码 env HDR → 均匀多面体天空表 → 契约 struct；同时给出未遮挡天空的精确 SH9。
 * 建表末尾调一次 `scaleSkyTableRadiance(table, envIntensity)` 把强度烘进辐亮度（单一消费点）。
 * 定义住 `rtgi_bake:sky` 分区（纯 CPU：解码/分箱/契约 struct，与 GPU 装配的失效形态分离）。
 * @param hdrPath 环境 HDR（CWD 相对；空 = 调用方已在上游拦住）
 * @param envIntensity 环境强度（乘进天空表辐亮度一次；上游 = 场景 SceneEnv.intensity）
 * @return 数据；失败 = 人类可读原因（解码失败 / 覆盖有洞）
 */
export std::expected<SkyTableData, std::string> buildSkyTableData(const std::string& hdrPath,
	float envIntensity);

/**
 * 天空亮格划分选出的那一格 = 显式采样（NEE）的**唯一**输入。
 *
 * ## 它为什么是「划分」而不是「找太阳」
 *
 * 把天空表任意切成 A = 这一格 / B = 其余：trace 对 B 做余弦采样（A 格的 meanRGB 已被零掉，
 * 见 `makeSkyCellsNoSun`），NEE 对 A 做一根确定性阴影射线。两边相加对**任意** A 的选择都无偏，
 * 所以「按通量挑最大的一格」只是降方差的启发式，不是正确性前提——换天空盒子/体积云/阴天/月亮
 * 都不需要新逻辑，重算划分即可。判据 = `tests/test_rtgi_sky_nee.cppm` 的蒙特卡洛无偏性用例。
 */
export struct RtgiSkyNeeCell {
	uint32_t index = 0;           ///< 在 `SkyTableData::cells` 里的下标（日志归因用）
	glm::vec3 direction{0.0f, 1.0f, 0.0f};  ///< 格重心（三顶点归一化后求和再归一化，单位向量）
	glm::vec3 radiance{};         ///< 该格 meanRGB（辐亮度 L，线性域，原样不乘 π）
	float solidAngle = 0.0f;      ///< 该格分箱立体角（sr）
	float fluxFraction = 0.0f;    ///< 该格通量 / 全天空通量（集中度）
};

/**
 * 天空亮格划分的启动期结果（`selectDominantSkyCell` 的返回）。
 *
 * `enabled = false` 的含义是「**这一刀不值得做**」而不是「坏了」：全天空通量里没有哪一格占到
 * `minFluxFraction`（均匀阴天）时，重尾不存在，把最大格挪进 NEE 省不下方差，反而多一根阴影射线
 * ⟹ 装配层保持原路径（trace 绑**原**天空表，图里不插 NEE pass）。日志必须出声（静默降级 =
 * 「配了门而门没生效」那类假绿）。
 */
export struct RtgiSkyNeeSelection {
	bool enabled = false;
	RtgiSkyNeeCell cell;             ///< 通量最大的那一格（enabled=false 时也填好，供日志读数）
	float totalFlux = 0.0f;          ///< Σ L·Ω（全天空，4π 立体角加权）
	float minFluxFraction = 0.0f;    ///< 判据阈值回显（= 传入值，日志里能一眼看出用的哪档）
};

/**
 * A 格进 push 的**载荷**（8 个标量）= `RtgiSkyNeePush` 与 `RestirResolvePush` 的 sun 段
 * 共同的上游。唯一构造点 = `skyNeeSunPayload`。
 *
 * 🔴 为什么要有这一层（不是"为了少写八行"）：A 格进 shader 要三件事同时成立 ——
 *  ① 取的是**哪一格**（`cell`，与 B-only 表零掉的那一格必须是同一个 index）；
 *  ② `radiance` 是**辐亮度**，进链前要乘 cosθ·Ω 再过 `toRadiance`（乘几次 π 由 shader 侧的
 *     `toRadiance` 一处决定，载荷里**不许**预先乘 Ω 或除 π）；
 *  ③ `enabled` 取的是 `selection.enabled`（= 门关 **或** 判据说无集中亮源，两种都是 false）。
 * 两个消费者各写一份映射，这三件事就有两份实现；而它们不一致时的症状是"legacy 臂收到 A 格的
 * 光而 restir 臂没收到"这种**跨臂不可比**，画面照动、VVL 照静默、编译照过。
 */
export struct RtgiSkyNeeSunPayload {
	float dirX = 0.0f, dirY = 0.0f, dirZ = 0.0f;  ///< A 格重心方向（单位向量）
	float r = 0.0f, g = 0.0f, b = 0.0f;           ///< A 格 meanRGB（辐亮度 L，线性域；天空表已含 envIntensity，不乘 π）
	float solidAngle = 0.0f;                      ///< A 格分箱立体角（sr）
	uint32_t enabled = 0u;                        ///< 1 = 启用（= selection.enabled）
};

/**
 * 由启动期划分结果构造 push 载荷（**唯一**的 cell → push 标量映射点）。
 *
 * 纯函数、零设备调用 ⟹ 单测直接打（`tests/test_rtgi_sky_nee.cppm`）。
 * `enabled=false` 时其余字段**照实填**（不清零）：shader 侧整段不进，而日志/回读要能看到
 * "判据挑出来的是哪一格"，清零会让那条读数变成"门开了但看不出它挑了什么"。
 */
export [[nodiscard]] RtgiSkyNeeSunPayload skyNeeSunPayload(const RtgiSkyNeeSelection& selection);

/**
 * 天空亮格划分：逐格算亮度 `L = 0.2126R + 0.7152G + 0.0722B`、通量 `flux = L × cellSolid`，
 * 取通量最大的一格，并按 `flux_top / totalFlux ≥ minFluxFraction` 决定要不要启用显式采样。
 *
 * 定义住 `rtgi_bake:sky` 分区（纯 CPU，单测直接打合成表）。**top-1 而不是 top-K**：最大格吃掉
 * 约四成天空通量却只占约 0.3% 立体角，重尾就在它身上；top-K 是以后「亮云/多光源不够用」时的扩展，
 * 本刀不做（多做的那部分没有判据覆盖，正是本仓登记的「看起来已完工」形态）。
 *
 * @param table 天空表（`cells` 与 `cellSolid` 必须同长——不等 = 表本身坏了，返回 disabled 并让
 *              调用方的日志读数暴露它，不在纯函数里抛）
 * @param minFluxFraction 集中度阈值（配置侧给 0.10）
 * @return 划分结果；`enabled` 的语义见 `RtgiSkyNeeSelection`
 */
export RtgiSkyNeeSelection selectDominantSkyCell(const SkyTableData& table, float minFluxFraction);

/**
 * 造 **B-only 天空表**：`table.cells` 的副本，把 `cellIndex` 那格的 `meanR/G/B` 置 0，
 * 三边平面**逐字不动**（两级查表仍要能定位到它，只是查出来的辐亮度是 0）。
 *
 * 🔴 原表**不动**：烘焙探针网格（`rtgi_probe_grid.comp`）继续吃原表，只有实时 trace 在门开时
 * 改绑这张副本。`cellIndex` 越界 = 返回原表逐字副本（不静默丢一格，也不越界写）。
 */
export std::vector<RtgiSkyCell> makeSkyCellsNoSun(const SkyTableData& table, uint32_t cellIndex);

/**
 * 天空亮格划分的**一次完整启动期计算**（判据 + 副本 + 出声），动态 GI 档的唯一入口。
 *
 * ## 为什么这三步合成一个函数（而不是让 `:impl` 分三次调）
 *
 * 「判据 → 造副本 → 出声」必须**同生同死**：判据说启用却没有副本 = trace 换绑到空 buffer；
 * 造了副本却没跑判据 = 均匀阴天也白绑（能量不丢，但那根阴影射线白付）。分开调就把一条不变式
 * 拆成了两处约定，而这两处约定在代码里读起来都对。合成一个返回值的函数后，
 * `cellsNoSun.empty() == !selection.enabled` 是**构造性**成立的。
 *
 * 门关（`gateOn = false`）= 首行返回空结果：零判据、零副本、**零日志**（出厂锚逐位不变的前提）。
 */
export struct SkyNeePartition {
	RtgiSkyNeeSelection selection;          ///< 判据结果（门关 = 默认值 = disabled）
	std::vector<RtgiSkyCell> cellsNoSun;    ///< B-only 表（仅 `selection.enabled` 时非空）
};

/**
 * 定义住 `rtgi_bake:sky` 分区（纯 CPU + 一行日志，与 GPU 装配的失效形态分离）。
 * @param table 天空表（`buildSkyTableData` 的产物，**原样不动**）
 * @param gateOn 天空亮格划分开关（= rtgi.realtime）
 * @param minFluxFraction 集中度阈值（装配层给 `kSkyNeeMinFluxFraction`）
 */
export SkyNeePartition buildSkyNeePartition(const SkyTableData& table, bool gateOn,
	float minFluxFraction);

/**
 * 由天空格的三条**边平面**（`p_k = v_k × v_{k+1}`）还原三顶点并求格重心方向。
 * 公式：`v0 ∥ p2 × p0`、`v1 ∥ p0 × p1`、`v2 ∥ p1 × p2`（每对平面都过那个顶点，叉积即其方向），
 * 三者归一化后求和再归一化 = 球面三角形重心方向。判据 = `tests/test_rtgi_sky_nee.cppm`
 * 拿三个已知顶点正算平面、再反推重心（还原不出顶点就红）。
 */
export glm::vec3 skyCellCentroid(const RtgiSkyCell& cell);

/**
 * 亮度系数（Rec.709 luma，与天空表汇总行/时序噪声量具同一组系数，别在这里换一套）。
 * 🔴 通量是**亮度**加权而不是三通道各自加权：集中度判据只要一个标量，换一组系数只会在边缘
 * 翻转 enabled，不会改方向/辐亮度（那两个量是逐通道的，与 luma 无关）。
 */
export inline constexpr glm::vec3 kSkyLumaCoeffs{0.2126f, 0.7152f, 0.0722f};

/**
 * 集中度阈值：通量最大那一格**至少**要吃掉全天空通量的这么多，才值得为它单开一根阴影射线。
 *
 * 0.10 的出处 = 均匀天空那一格只占 1/1280 ≈ 0.0008，而 bistro 出厂 env 的最大面均值 401.2 对
 * 全天空平均 0.78（烘焙汇总行的既有读数）——两者之间差三个数量级，阈值落在哪一档都不影响结论，
 * 所以它**不是**一个要调的旋钮，是「重尾在不在」的分界。真要把阈值做成配置键，先想清楚换 env 时
 * 谁来保证它不失效（那才是本刀的设计红线）。
 */
export inline constexpr float kSkyNeeMinFluxFraction = 0.10f;

/**
 * 实时 trace（`rtgi_trace` 计算 pass）需要的**烘焙已持有**的
 * 描述符堆槽（M1-C 起从四枚扩到五枚 + 一枚计数，见 `instances` / `instanceCount` 的声明注释）。
 *
 * 🔴 这四枚槽的**归属是烘焙**：TLAS 是 `RtAssembly` 建的、烘焙领了它的 AS 描述符槽
 * （`eAccelerationStructureKHR`，挂号名 `rtgi.bake.tlas`）；颜色表与两张天空表是烘焙自己的
 * host-mapped VmaBuffer。实时 trace 只是**第二个读者**，经本 struct 拿同一批槽号，
 * 由 `makeMappedCompute` 烘进它自己的 shader object。
 *
 * **为什么不另建第二份表**（AGENTS 哲学第 1 条「单一来源不承重，访问路径必须消费那个来源」）：
 * 实时侧自领一枚槽去指同一个 TLAS / 自己从 registry 再抄一份 baseColor，两边都能"看起来对"——
 * 烘焙改了发射色（含 `debug_emit_rgb_cycle` 那条验证通道）而实时读旧值，**零报错**。复用槽号
 * ⟹ 两条路径读的是同一块内存，结构上不可能分家。
 *
 * **为什么带两张天空表**（任务单只点了 TLAS / 颜色表 / 细面表三枚）：miss 射线的天空查表是
 * **两级**扫描（先 20 枚基面定位、再在该基面的 64 枚细面里定位），只给细面表就得扫满 1280 面
 * ——那是另一个算法，也就是在 trace 里抄了第二份查表。任务单自己推荐的是「抽成共享纯函数给
 * 两家家用」，而那份函数**必须**有基面表才能与烘焙逐字同序。多带一枚槽是那条推荐的必然代价。
 *
 * 类型 = 裸 `uint32_t` 槽号（不是 `HeapSlot`）：本 struct 住 `rtgi_bake` 接口，而 `HeapSlot`
 * 住 `shader`（rlgfx 的 shader object 工厂）——把工厂类型拉进烘焙接口是给一条不存在的依赖边
 * 让路。消费点（`RtgiRealtime`）自己包 `HeapSlot{...}`。
 */
export struct RtgiTraceSlots {
	uint32_t tlas = 0;      ///< TLAS（`eAccelerationStructureKHR`，烘焙 slotSpecs[0]）
	/**
	 * C2b：两枚 **previous TLAS** 的 AS 描述符堆槽（烘焙 slotSpecs[15]/[16]）。
	 * 地址启动期从 `RtAssembly::previousTlasDeviceAddress(0/1)` 固定写入，每帧只由 temporal
	 * push 的 `prevTlasSlot` 选 0/1。ring 未建（dynamic_tlas=false）时两枚都兜底指当前 TLAS
	 * （合法描述符，mode 2 不读；mode 2 的蕴含判点在 DI 装配层拒启动）。
	 */
	uint32_t prevTlas0 = 0;
	uint32_t prevTlas1 = 0;
	/** 两枚 previous 的**设备地址**（0 = ring 未建，描述符已兜底指当前 TLAS）；装配层的蕴含判据读它。 */
	uint64_t prevTlasAddress0 = 0;
	uint64_t prevTlasAddress1 = 0;
	uint32_t colors = 0;    ///< 颜色表（storage buffer，烘焙 slotSpecs[2]）
	uint32_t skyBase = 0;   ///< 天空**基**面表（storage buffer，烘焙 slotSpecs[7]）
	uint32_t skyCells = 0;  ///< 天空细面表（storage buffer，烘焙 slotSpecs[8]）
	/**
	 * **B-only** 天空细面表（storage buffer，烘焙 slotSpecs[15]）= `skyCells` 的副本、通量最大那格的
	 * meanRGB 置 0。动态 GI 开**且**天空确有集中亮源时才是有效槽；否则 = 0（未分配），
	 * trace 照旧绑 `skyCells`。
	 *
	 * 🔴 为什么 trace 要换绑这张副本而不是改 shader：`restir_init.comp.slang` 一个字不动 ⟹ 它的
	 * SPV 与浮点序逐位不变，门开的读数与门关的锚之间唯一的差别就是「输入 buffer 换了」这一件事，
	 * 波纹的归因才干净。两级查表仍指原 `skyBase`（副本的三边平面逐字保留，仍能定位到那一格，
	 * 只是查出来的辐亮度是 0 = 把这一格从余弦采样里**拿掉**，交给 NEE 那根确定性射线）。
	 */
	uint32_t skyCellsNoSun = 0;
	/**
	 * 天空亮格划分的启动期结果（动态 GI 档）。`enabled=false` = 门关**或**均匀阴天无集中亮源
	 * （两种来源在烘焙的汇总日志里分开点名）。它随槽号一起给，是为了让「trace 换绑副本」与
	 * 「NEE pass 发射线」这两个动作读的是**同一次判定**——两处各判一次就有「一边换绑一边没补」的
	 * 双计/漏计形态（= 能量偏 π 倍那一类，本刀的主判据正是能量）。
	 */
	RtgiSkyNeeSelection skyNee;
	/**
	 * 实例几何表（`RtgiProbeGridInstance`，storage buffer，烘焙 slotSpecs[11]）——M1-C 加。
	 * 实时链 `rtgi_trace` 用它算**命中点的几何法向**（阴影射线起点抬升要它），顶点池的
	 * BDA/步长只在这张表里。同 `colors` 一条理由：不另建第二份表。
	 */
	uint32_t instances = 0;
	/// 逐实例 MASK/材质纹理索引表（`RtgiProbeGridMask`，slotSpecs[13]；A3c-4 命中面 baseColor 纹理 tint 与 alpha）。
	uint32_t masks = 0;
	/**
	 * 实例数（= `RtgiBakeInput::instanceCount`，也是上面两张表的颜色/实例长度）。
	 * 为什么随槽号一起给：shader 侧解法向要**越界守卫**（`instanceIndex ≥ 本值` 就不读表），
	 * 而"表有多长"这件事只有装配期知道——让消费方自己再数一遍 TLAS 实例数是第二个真相源。
	 */
	uint32_t instanceCount = 0;
};

/**
 * A3c 收尾：烘焙命中面湿面调制的全部输入（与逐帧 scene data 同源同契约的**值快照**）。
 *
 * 四个字段对应实时链 `deferred_geometry` / `restir_init` 读的四个来源：
 *  · `tuning` = WetTuning 六枚（默认值唯一真相源 = 成员初始化器）；
 *  · `ssr` = SsrTuning（**只消费** roughFull/roughCutoff 两枚 = 湿面身份门控，与 readSsrGate 同源；
 *    其余轨迹参数与烘焙无关，不入缓存键）；
 *  · `sceneRadius` = SceneBounds.radius（水洼频率 = puddleFreqRadii / sceneRadius 的尺度锚点）；
 *  · `wetSceneAnchor` = WetAnchor::position（世界锚，绝对层 double；图案自变量 = world − anchor）。
 * 配合 `RtgiBakeInput::rtOrigin`（RT 原点空间）由 `rtgiProbeGridWetRecord` 组装成 GPU 的
 * `RtgiProbeGridWet`（rtToWetAnchorXZ = (rtOrigin − anchor).xz，double 域做差后收窄）。
 */
export struct RtgiWetBakeParams {
	WetTuning tuning;                       ///< 6 枚湿面调制参数
	SsrTuning ssr;                          ///< 只消费 roughFull / roughCutoff（湿面身份门控）
	float sceneRadius = 0.0f;               ///< 场景包围球半径（空场景 0，shader max 守卫）
	glm::dvec3 wetSceneAnchor{0.0, 0.0, 0.0};  ///< 湿面图案世界锚（绝对层 double）
};

/**
 * 组装烘焙 GPU 侧的湿面参数快照（`RtgiProbeGridWet`，48B 标量表）。
 *
 * 唯一映射点：`rtgi_bake:gpu` 的上传与 `rtgi_bake:cache` 的缓存键都调它 ⟹ 键里序列化的
 * 就是着色器真正读到的同一组值（不给「键算一份、shader 读另一份」留第二个来源）。
 * `rtToWetAnchor` 走 `coordinate_rebase::wetAnchorOffset(Origin<SpaceRt>, Origin<SpaceWet>)`：
 * double 域做差、最后一步收窄到 float32（同 deferred_geometry 的 ws.zw 纪律）。
 * @param wet 湿面输入快照
 * @param rtOrigin RT 原点（= 网格/射线/TLAS 所在空间原点，绝对层 double）
 * @return 48B 参数记录（pad 恒 0）
 */
export inline RtgiProbeGridWet rtgiProbeGridWetRecord(const RtgiWetBakeParams& wet,
	const glm::dvec3& rtOrigin) {
	const glm::dvec2 off = wetAnchorOffsetRt(Origin<SpaceRt>{rtOrigin},
		Origin<SpaceWet>{wet.wetSceneAnchor});
	RtgiProbeGridWet rec{};
	rec.strength = wet.tuning.strength;
	rec.dark = wet.tuning.dark;
	rec.roughLo = wet.tuning.roughLo;
	rec.roughHi = wet.tuning.roughHi;
	rec.rippleAmp = wet.tuning.rippleAmp;
	rec.puddleFreqRadii = wet.tuning.puddleFreqRadii;
	rec.rtToWetAnchorX = off.x;
	rec.rtToWetAnchorZ = off.y;
	rec.ssrGateLo = wet.ssr.roughFull;
	rec.ssrGateHi = wet.ssr.roughCutoff;
	rec.sceneRadius = wet.sceneRadius;
	rec.pad = 0.0f;
	return rec;
}

/**
 * 一次网格烘焙的全部输入（全纯类型，零 Vulkan 句柄——接口 unit 因此不 import rlvk）。
 * 形态逐字照 `RtgiProbeInput`（TLAS 只给地址+背身字节；颜色表由装配层从 registry 取）。
 */
export struct RtgiBakeInput {
	/** TLAS 设备地址（= `RtAssembly::tlasDeviceAddress()`；0 = 未建，`run` 直接拒）。 */
	uint64_t tlasAddress = 0;
	/** TLAS 背身字节（= `RtAssembly::tlasSize()`，AS 描述符 `pAddressRange.size`）。 */
	uint64_t tlasSize = 0;
	/**
	 * C2b：previous TLAS ring 两枚的**设备地址**（= `RtAssembly::previousTlasDeviceAddress(0/1)`）。
	 * 0 = ring 未建（dynamic_tlas=false）⟹ 描述符兜底指当前 TLAS。大小与主 TLAS 同（ring clone
	 * 要求同 size/type），故不再单列 size。
	 */
	uint64_t prevTlasAddress0 = 0;
	uint64_t prevTlasAddress1 = 0;
	/** TLAS 实例数（= `RtAssembly::tlasWorldMatrices().size()`；颜色表长度必须等于它）。 */
	uint32_t instanceCount = 0;
	/**
	 * instanceIndex（= objectSlot，决定 A 的稠密排布）→ 静态派生材质表（A3c：r/g/b 保留
	 * baseColorFactor 兼容旧 GT；diffuse/spec/roughness/model/flags 来自 MaterialLobes）。
	 * 装配层从 `MaterialAsset`（canonical + SurfaceModel + wet_film）派生；不含纹理/UV（债-169）。
	 */
	std::vector<RtgiProbeGridColor> instanceColors;
	/** M1：每实例的几何访问信息（命中处读 UV 的唯一来源）；长度必须 = instanceCount。 */
	std::vector<RtgiInstanceGeometry> instanceGeometries;
	/**
	 * W-C4：每实例的 TLAS 世界矩阵（RT 原点空间 float，= `RtAssembly::tlasWorldMatrices()`；
	 * 下标 = objectSlot，长度必须 = instanceCount）。它决定 TLAS 里的几何位置/朝向/尺度 ⟹
	 * **必须进缓存键**（Transforms 组；不含设备地址，也不含设备地址）。
	 */
	std::vector<glm::mat4> instanceTransforms;
	/** M1b：每实例的 MASK 判定输入（纹理 id / cutoff / 是否 MASK）；长度必须 = instanceCount。 */
	std::vector<RtgiInstanceMask> instanceMasks;
	/**
	 * M1b 自检的**第二份数据**：MASK 纹理的 CPU 侧 alpha 平面（按 textureId 去重）。
	 * 空 = 没有 MASK 纹理或调用方没提供 ⟹ 自检跳过并如实计数（`MaskAlphaCheck::skipped`）。
	 */
	std::vector<RtgiMaskAlphaMap> maskAlphaMaps;
	/**
	 * 🔴 **验证通道**（刀 5b，owner 定向）：开 = 上面那份 `instanceColors` **整个作废**，
	 * 发射色按 `instanceIndex % 3` 循环成纯红/绿/蓝。
	 *
	 * 为什么需要它：出厂 bistro 实测系数三通道**逐位相同**（0/256 枚非灰），而"资产没颜色"
	 * 与"发射色通路坏了"在正常跑法下**长得一模一样**——只有注入已知颜色才能分开。
	 * 用途全文 → `RuntimeConfig::rtgiGridDebugEmitRgbCycle` 声明处。默认关 = 交付路径不碰。
	 */
	bool debugEmitRgbCycle = false;
	/** 网格参数（configs/runtime.lua `rtgi.grid`；**RT 原点空间**——装配层用 `gridParamsFrom(runtime,
	 *  rtOrigin)` 减过原点，与 TLAS 实例矩阵同一个空间）。 */
	RtgiGridParams params;
	/**
	 * 多弹射 Neumann 修正轮数（configs/runtime.lua `rtgi.grid.iterations`；合法域
	 * [0, `kMaxGridFieldIterations`]，越界 = `run` 拒）。
	 *
	 * 0 = 现行单弹射烘焙**逐位不变**（修正段整个不进：无额外 dispatch、无场读 buffer 的有效读取）。
	 * k ≥ 1 = 在基准高档 `F0` 之后跑 k 轮 `C_k = T·C_{k−1}`：命中面用**上一轮场**的三线性辐照度
	 * 代替未遮挡天空，且不再加直接光/ambient；`F_k = F0 + C1 + … + C_k` 由宿主累加并落盘，
	 * 再打包写回 `planesBuffer` 装成 9 枚 3D 纹理（W-C3a）。
	 * 轮数是缓存键的一员（C4）且进 push（shader 侧分支的唯一来源）。
	 */
	uint32_t fieldIterations = 0;
	/**
	 * C2c-4：镜面探针烘焙参数快照（装配层从 `RuntimeConfig::rtgiSpecular*` 填入；默认值唯一
	 * 真相源仍是 RuntimeConfig 成员初始化，此处零默认不复制默认档）。全部入缓存键 `specular`
	 * 组；`specularEnabled=false` 时缓存 payload 不带镜面段（present=0）。
	 */
	bool specularEnabled = false;
	uint32_t specularFaceSize = 0u;
	uint32_t specularMipCount = 0u;
	uint32_t specularRaysPerTexel = 0u;
	uint32_t specularPrefilterSamples = 0u;
	/**
	 * **RT 原点**（= `RtAssembly::rtOrigin()`；params/射线住这个空间，TLAS 也是）。
	 *
	 * 唯一用途 = **落盘边界把探针坐标与射线原点加回绝对空间**（probes.bin / rays.bin 的契约
	 * 仍是绝对层，闭式侧按 `scene.lua` 的绝对几何重放；平移不改变 distanceT 与命中实例）。
	 * 🔴 它**不进** GPU 计算路径（那侧吃的是 `params` 的相对坐标）。
	 */
	glm::dvec3 rtOrigin{0.0, 0.0, 0.0};
	/** 射线远界（= `Camera::farPlane`，米；与刀 4 探针同源）。 */
	float tMax = 0.0f;
	/**
	 * W-C4：装配层观察到的动态 BLAS 数（= `RtAssembly::dynamicBlasCount()`）。
	 * **> 0 = 场景含蒙皮/逐帧重写几何** ⟹ 静态烘焙场不再是场景的纯函数，缓存必须整条旁路
	 * （`RtgiBake::run` 见 >0 就 WARN + 冷烘，不读也不写磁盘缓存）。
	 */
	uint32_t dynamicBlasCount = 0;
	/**
	 * W-C4：调用方显式要求**冷跑/诊断运行**（不读也不写缓存）。门禁工具
	 * `just rtgi-gate-on` 经 `RGL_RTGI_CACHE=0` 之外也可用本字段；正常启动保持 false。
	 */
	bool cacheBypass = false;
	/**
	 * 🔴 债-172：环境 HDR 路径（= `scene.lua` 的 `environment.hdr`，CWD 相对）。
	 * 烘焙用它建**均匀多面体天空表**——miss 射线回落成 0 等于"远处天空那一次弹射整个消失"
	 * （bistro 87.1% 的射线打空）。烘焙链路**自己解码**（同 `rt_gt_sky`：每条离线/启动期
	 * 链路各自解码，不共享产物）；空 = 输入非法（宁可拒跑，不许静默退回全黑天空）。
	 */
	std::string skyHdrPath;
	/**
	 * 天空亮格划分开关（= 动态 GI 在不在，调用方传 `rtgi.realtime`）：开 = 烘焙顺手算**天空亮格
	 * 划分**并上传一张 B-only 天空表（`RtgiTraceSlots::skyCellsNoSun`）。关 = 零 buffer 零堆槽零
	 * 日志（非实时档的构造性逐位不变）。ReSTIR 是唯一生产段，它需要这次划分来把 A 格交给
	 * NEE、把 B 格留给余弦采样。
	 *
	 * 🔴 为什么这件事住在烘焙而不是新开一个启动期 pass：B-only 表是天空表的**派生副本**，而天空表
	 * 本体只在这里成形（`buildSkyTableData`）。另建一处去 `data/` 读回那张表 = 第二个真相源，
	 * 且它必须与烘焙用的那份逐字节同源，否则「trace 少采的那一格」与「NEE 补回的那一格」不是同一格
	 * ——那种错不报错，只在画面上表现为整体偏亮/偏暗（AGENTS 哲学第 1 条）。
	 */
	bool skyNee = false;
	/**
	 * 命中面着色的场景光照**值快照**（与逐帧 scene data 同源同契约）：
	 * `lights`/`lightCount` = 前向灯数组（`render_list::fillLightData` 的唯一换算点产出），
	 * `sunDirection`/`sunColor`/`ambient` = 头区单灯（灯数组为空时的回落），
	 * `envIntensity` = `SceneEnv.intensity`（天空表建表时已把强度乘进辐亮度；消费端不再乘）。
	 *
	 * 🔴 为什么是值快照而不是绑 scene data 的 binding 22/24/27：本烘焙是**启动期** pass，
	 * scene data 的逐帧内容由 `renderListSystem` 在渲染循环里写，此刻还没发生过——绑它会
	 * 读到全 0，命中面一律全黑 = 静默把 GI 关掉（而且不报错）。值来自与逐帧写入**同一批
	 * 来源**（registry 的 Light 实体 / SceneEnv），不是第二份配置。
	 * 灯位置已相对 **RT 原点**（与射线同一空间；调用点用 `rtOrigin` 调 `fillLightData`）。
	 */
	std::vector<GpuLight> lights;
	glm::vec3 sunDirection{0.0f, -1.0f, 0.0f};
	glm::vec3 sunColor{0.0f};
	glm::vec3 ambient{0.0f};
	float envIntensity = 0.0f;
	/**
	 * A3c 收尾：命中面湿面调制输入快照（见 `RtgiWetBakeParams`）。烘焙命中处用
	 * `wet_surface.slang::applyWetSurface` 调制 diffuseBase / hitN，再算直光/环境/体场；
	 * 实时链的 `deferred_geometry` / `restir_init` 与它吃同一份 WetTuning 与同一算式。
	 * 🔴 它全部入缓存键（Wet 组）——改任意一枚都必须 cache miss，不能错吃旧烘焙。
	 */
	RtgiWetBakeParams wetBake;
};

/**
 * C2c-4：镜面探针缓存段（`rtgi_grid` v4 payload 的可选后半段）。
 * 纯数据（零 Vulkan/零磁盘类型），由 `RtgiSpecularBake` 冷烘后从 GPU 读回并组装，
 * 或从缓存解析后交给 `RtgiSpecularBake::installCached` 直接上传装槽。
 */
export struct RtgiSpecularCacheSection {
	uint32_t faceSize = 0u;       ///< specular mip0 面边长（与 input.specularFaceSize 同一份）
	uint32_t mipCount = 0u;       ///< 总 mip 数
	uint32_t atlasCount = 0u;     ///< 1 或 2（按设备 maxArrayLayers 拆分）
	uint32_t probesPerAtlas = 0u; ///< 第一枚 atlas 探针数（atlas1 = probeCount − 本值）
	SceneRadianceFieldHeader header{};                 ///< 统一场 header（v3，含 specular 维度/flag）
	std::vector<SceneSpecularProbe> probes;            ///< probeCount × 32B（含最终 flags）
	std::vector<uint8_t> atlas0;                       ///< atlas0 全 mip 原始 RGBA16F 字节
	std::vector<uint8_t> atlas1;                       ///< atlas1 全 mip 原始 RGBA16F 字节（可空）
};

/**
 * 校验镜面缓存段与烘焙输入/形状/header/字节数自洽（空串 = 合法；非空 = 人类可读问题）。
 * 缓存读盘校验与 `installCached` 上传前校验共用同一份纯函数判据。
 * @param input 烘焙输入（取网格形状与 `specular*` 参数/开关）
 * @param section 待校验缓存段
 * @return 问题描述；空串 = 合法
 */
export std::string rtgiSpecularCacheSectionIssue(const RtgiBakeInput& input,
	const RtgiSpecularCacheSection& section);

/**
 * 烘焙结果的坏形态扫描（**纯函数**，判据在 tests/test_rtgi_bake.cppm；引擎侧只负责出声）：
 * NaN/Inf 分量计数 + 全零探针计数。坏形态的归因（NaN = 求交/归一化坏了；全零 = 追交/加权
 * 没跑）在 logGridSummary 的 WARN 文案里，本函数只数不判。
 * @param cells 读回的 cell 数组（float32 展平，长度 = probeCount × kGridCellFloats）
 * @param probeCount 网格探针数
 */
export struct GridScanResult {
	uint32_t nanCount = 0;       ///< NaN/Inf 分量个数
	uint32_t allZeroProbes = 0;  ///< 27 个分量全为 0 的探针个数
};

/**
 * 扫描实现（对空数组恒返回全 0 ⟹ 调用方先钉 probeCount > 0——run 的输入守卫保证；
 * skill rgl-test-discipline「对空集合的断言要加前提守卫」的写侧同款）。
 */
export inline GridScanResult gridScanIssues(const std::vector<float>& cells,
	uint32_t probeCount) {
	GridScanResult r;
	for (const float v : cells)
		if (!std::isfinite(v))
			++r.nanCount;
	for (uint32_t p = 0; p < probeCount; ++p) {
		bool zero = true;
		for (uint32_t f = 0; f < kGridCellFloats; ++f)
			if (cells[static_cast<size_t>(p) * kGridCellFloats + f] != 0.0f)
				zero = false;
		if (zero)
			++r.allZeroProbes;
	}
	return r;
}

// ── W-C4：RTGI 网格烘焙的持久磁盘缓存（纯 CPU 键/校验 + 原子落盘）────────────────────────
//
// 缓存对象 = `bakeOnce` 两档 + `fieldIterations` 轮修正后的**最终场 F_k** 的
// `packGridFieldPlanes` 字节（9 枚 RGBA32F 3D 纹理的平面主序 texel）。命中时仍执行
// `prepare`（天空表/输入上传/堆槽）+ `createGridImages` + `uploadGridPlanes` +
// `copyPlanesToImages`（装 9 枚纹理），只跳过 ray-query dispatch、修正轮与诊断落盘。
//
// 目录 = `.cache/rtgi_grid/`（与 textures/env/bc 平级，语义独立不混用）。
// 禁用 = 环境变量 `RGL_RTGI_CACHE=0`，或 `RtgiBakeInput::cacheBypass`，或动态 BLAS > 0 自动旁路。
// 目录覆盖 = `RGL_RTGI_CACHE_DIR`；清空 = 删除 `.cache/rtgi_grid`（键是内容哈希，删了只会重烘）。
//
// 文件格式（小端、宿主 ABI 无关；192 B 头 + payload）：
// ```
//   0  char[8]  magic          = "RLRTGI01"
//   8  uint32   formatVersion  = kRtgiGridCacheFormatVersion
//  12  uint32   headerBytes    = kRtgiGridCacheHeaderBytes (192)
//  16  uint64   keyHash        （= RtgiGridCacheKey::hash）
//  24  uint64   payloadBytes   = 9 × probeCount × 16
//  32  uint64   payloadHash    （payload 字节的 FNV-1a 8 字节字折叠）
//  40  uint32   probeCount
//  44  uint32   resX / @48 resY / @52 resZ
//  56  uint32   raysPerProbe
//  60  uint32   fieldIterations
//  64  uint32   keyGroupCount  = kRtgiGridCacheGroupCount (14)
//  68  uint32   reserved       = 0
//  72  uint64   groupHashes[14]（偏移 72 + 8*g，共 112 B，到 184）
// 184  uint64   reserved[1]    = 0（到 192）
// 192  payload：
//      前半 = 小端 float32 × 9 × probeCount × 4（最终漫反射场平面，长度固定）
//      后半 = 64B specular 段头（magic/version/present/形状/字节长）+ [present=1 时]
//             64B SceneRadianceFieldHeader 小端 + probeCount×32B probe 表小端 +
//             atlas0 全 mip 原始字节 + atlas1 全 mip 原始字节
// payloadBytes 必须 = 文件长 - 192；specular 段字节数必须与形状逐项对上（见 cache 校验）。
// ```
// 头部逐字段校验 magic/版本/key/groupHashes/形状/长度/校验和；任一不符 = WARN + 删文件 + 重烘。

/** 网格烘焙 compute shader 的相对路径（缓存键的 SPV 内容身份与 `prepare` 加载必须同一份）。 */
export inline constexpr std::string_view kRtgiProbeGridSpvPath
	= "generated_shaders/rtgi_probe_grid.comp.spv";
/** C2c 镜面烘焙三枚 shader 的相对路径（缓存键 specular 组的内容身份与烘焙加载同一份）。 */
export inline constexpr std::string_view kRtgiSpecularProbeSpvPath
	= "generated_shaders/rtgi_specular_probe.comp.spv";
export inline constexpr std::string_view kRtgiSpecularBoxSpvPath
	= "generated_shaders/rtgi_specular_box.comp.spv";
export inline constexpr std::string_view kRtgiSpecularPrefilterSpvPath
	= "generated_shaders/rtgi_specular_prefilter.comp.spv";
/** RTGI 网格缓存载荷格式版本（只有磁盘字节布局/头部字段变才抬；v4 = specular 段 + 14 组哈希）。 */
export inline constexpr uint32_t kRtgiGridCacheFormatVersion = 4u;
/** RTGI 网格烘焙口径版本（C++ 侧烘焙/天空表/打包数学变了但 SPV 与布局没变时抬；v5 = 命中材质表 +ORM/wet 因子与 Mask ormTextureId）。 */
export inline constexpr uint32_t kRtgiGridCacheBakerVersion = 5u;
/** 缓存键分组数（miss 归因/头部存储共用；枚举与常量 static_assert 对齐；v4 = +specular）。 */
export inline constexpr uint32_t kRtgiGridCacheGroupCount = 14u;
/** 缓存文件头字节数（偏移表见上）。 */
export inline constexpr uint32_t kRtgiGridCacheHeaderBytes = 192u;
/** 缓存文件 magic（8 字节，无 NUL）。 */
export inline constexpr std::string_view kRtgiGridCacheMagic = "RLRTGI01";
/** 默认缓存目录（相对 CWD = build/rgl；`RGL_RTGI_CACHE_DIR` 可覆盖）。 */
export inline constexpr std::string_view kRtgiGridCacheDefaultDir = ".cache/rtgi_grid";
/** 与 asset_cache 同一族 FNV-1a 64 偏移基准（期望值出处 = FNV 规范）。 */
export inline constexpr uint64_t kRtgiHashOffsetBasis = 0xcbf29ce484222325ull;
/** 与 asset_cache 同一族 FNV-1a 64 素数。 */
export inline constexpr uint64_t kRtgiHashPrime = 0x100000001b3ull;

/** 缓存键分组（`RtgiGridCacheKey::groups` 下标；日志里点名哪组变了）。 */
export enum class RtgiGridCacheGroup : uint32_t {
	Format = 0,   ///< 磁盘格式版本 + baker 版本 + 打包/射线常量
	Shader = 1,   ///< rtgi_probe_grid.comp.spv 内容哈希 + 字节数
	Grid = 2,     ///< AABB(min/max double) + resXYZ + raysPerProbe
	Bake = 3,     ///< fieldIterations + tMax + skyNee + debugEmitRgbCycle
	Instances = 4,///< instanceCount + instanceColors
	Geometry = 5, ///< 逐实例 stride/objectSlot/拓扑计数 + CPU 网格内容键（不含设备地址）
	Masks = 6,    ///< 逐实例 textureId/alphaCutoff/isMask/alphaBelow
	AlphaMaps = 7,///< maskAlphaMaps 的 id/尺寸/alpha 字节内容
	Lights = 8,   ///< 静态灯数组内容（GpuLight 逐字段）
	Lighting = 9, ///< sunDirection/sunColor/ambient/envIntensity
	Sky = 10,     ///< sky HDR 字节内容哈希 + 尺寸 + 天空表形状常量 + NEE 阈值
	Transforms = 11, ///< 逐实例 TLAS 世界矩阵（RT 原点空间 float，决定命中几何位置）
	Wet = 12,     ///< 命中面湿面调制：WetTuning 六枚 + ssrGate 两枚 + sceneRadius + rtToWetAnchor
	Specular = 13,///< 镜面烘焙参数（enabled/face/mip/rays/prefilter）+ 三枚镜面 SPV 内容身份
};

/**
 * 缓存键：13 组独立内容哈希 + 由全部组哈希折叠出的总键（文件名用总键）。
 * 分组让 miss 日志能点名「哪一组输入变了」，而不是静默换键。
 */
export struct RtgiGridCacheKey {
	uint64_t hash = 0;  ///< 总键（文件名 `rtgi_grid-<hash16>-...`）
	std::array<uint64_t, kRtgiGridCacheGroupCount> groups{};  ///< 每组内容哈希（下标 = RtgiGridCacheGroup）
};

/**
 * 缓存键的**文件内容身份**输入（纯数据，便于无设备测试打）：
 * SPV 与天空 HDR 的字节内容哈希/长度（不是路径、mtime、设备地址）。
 */
export struct RtgiGridCacheKeyMeta {
	uint64_t shaderContentHash = 0;  ///< rtgi_probe_grid.comp.spv 字节内容哈希
	uint64_t shaderContentSize = 0;  ///< SPV 字节数
	uint64_t skyHdrContentHash = 0;  ///< 天空 HDR 原始字节内容哈希
	uint64_t skyHdrContentSize = 0;  ///< HDR 字节数
	uint64_t specularProbeShaderHash = 0;  ///< rtgi_specular_probe.comp.spv 字节内容哈希
	uint64_t specularProbeShaderSize = 0;
	uint64_t specularBoxShaderHash = 0;    ///< rtgi_specular_box.comp.spv 字节内容哈希
	uint64_t specularBoxShaderSize = 0;
	uint64_t specularPrefilterShaderHash = 0;  ///< rtgi_specular_prefilter.comp.spv 哈希
	uint64_t specularPrefilterShaderSize = 0;
};

/**
 * FNV-1a 64 的 8 字节字折叠核心（与 asset_cache:disk::fnvWords 同口径；小端组字、尾字节逐字节；
 * 分块链式调用与整段一次扫同值，前提 = 前面每块长度为 8 的倍数）。
 * @param data 起始字节（size=0 时允许空指针）
 * @param size 字节数
 * @param seed 初始状态（默认偏移基准；内容哈希/校验和用不同种子）
 * @return 64 位哈希
 */
export uint64_t rtgiHashWords(const uint8_t* data, size_t size, uint64_t seed);

/** 组下标 → 稳定英文名（miss 日志/测试对账用；越界返回 "unknown"）。 */
export std::string_view rtgiGridCacheGroupName(uint32_t group);

/**
 * 由烘焙输入 + 文件内容身份构造缓存键（可指定格式/烘焙版本 —— 测试验版本入键；运行期用常量）。
 *
 * 入键字段：格式/烘焙版本 + 打包常量；SPV 内容哈希+长度；grid AABB/res/rays；
 * fieldIterations/tMax/skyNee/debugEmitRgbCycle；instanceCount/instanceColors；
 * instanceGeometries 的 stride/objectSlot/vertexCount/triangleCount/indexCount/meshContentKey；
 * instanceTransforms（每实例 TLAS 世界矩阵 16 float；缺失/长度不符由输入校验拒）；
 * instanceMasks（textureId/cutoff/isMask/alphaBelow）；maskAlphaMaps（id/尺寸/内容）；
 * lights 全字段；sunDirection/sunColor/ambient/envIntensity；sky HDR 内容哈希+长度 +
 * 天空表形状常量 + `kSkyNeeMinFluxFraction`；wetBake（`rtgiProbeGridWetRecord` 的 11 个
 * 非 pad 字段：WetTuning 六枚 + ssrGate 两枚 + sceneRadius + rtToWetAnchor xz）。
 * **不入键**：tlasAddress/tlasSize/prevTlasAddress*、vertexAddress 等设备地址；skyHdrPath；
 * rtOrigin（单独值时只影响诊断落盘的绝对坐标平移；它与 wetSceneAnchor 的组合只通过
 * rtToWetAnchor 进 Wet 组）。
 * @param input 烘焙输入
 * @param meta SPV/天空 HDR 的字节身份
 * @param formatVersion 磁盘格式版本（默认常量）
 * @param bakerVersion 烘焙口径版本（默认常量）
 * @return 键（含 13 组哈希与总键）
 */
export RtgiGridCacheKey rtgiGridCacheKeyWithVersions(const RtgiBakeInput& input,
	const RtgiGridCacheKeyMeta& meta, uint32_t formatVersion, uint32_t bakerVersion);

/**
 * 稳定序列化后哈希全部入键字段的缓存键（版本 = `kRtgiGridCache*Version`）。
 * @param input 烘焙输入
 * @param meta SPV/天空 HDR 字节身份
 * @return 缓存键
 */
export RtgiGridCacheKey rtgiGridCacheKey(const RtgiBakeInput& input,
	const RtgiGridCacheKeyMeta& meta);

/**
 * 比较两个键的 13 组哈希，返回发生变化的组名（顺序 = 枚举序）；空 = 全组相同。
 * @param a 旧/参照键
 * @param b 新键
 * @return 变化的组名列表
 */
export std::vector<std::string> rtgiGridCacheChangedGroups(const RtgiGridCacheKey& a,
	const RtgiGridCacheKey& b);

/** 读文件字节的内容身份（FNV-1a 字折叠；分块链式，块长 64KiB 为 8 的倍数）。 */
export bool rtgiGridCacheFileIdentity(const std::string& path, uint64_t& contentHash,
	uint64_t& contentSize);

/** 缓存目录：`RGL_RTGI_CACHE_DIR` 非空则用它，否则 `.cache/rtgi_grid`（相对 CWD）。 */
export std::string rtgiGridCacheDir();

/** 环境开关：`RGL_RTGI_CACHE` 为 `"0"`/`"false"`/`"off"`（不分大小写）⟹ true（禁用缓存）。 */
export bool rtgiGridCacheDisabledByEnv();

/**
 * 缓存键 → 文件路径（纯字符串运算，不建目录）：`<dir>/rtgi_grid-<hash16>-p<probeCount>-v<ver>.bin`。
 * @param key 缓存键
 * @param probeCount 探针数（文件名第二维度，头部仍逐字段核对）
 * @param cacheDir 缓存目录（空 = 默认目录）
 * @return 文件路径
 */
export std::string rtgiGridCachePath(const RtgiGridCacheKey& key, uint32_t probeCount,
	const std::string& cacheDir);

/** 一次缓存读取的三种结果（与 asset_cache 同一区分：没有 ≠ 坏了）。 */
export enum class RtgiGridCacheReadStatus : uint32_t { Hit, MissMissing, Rejected };

/** 缓存读取结果（命中 = 最终场平面 floats；未命中/被拒 = 空）。 */
export struct RtgiGridCacheReadResult {
	RtgiGridCacheReadStatus status = RtgiGridCacheReadStatus::MissMissing;
	std::string path;             ///< 查找的文件路径
	std::string reason;           ///< 未命中/拒绝原因（miss 含相对最近条目的变更组）
	std::vector<float> planes;    ///< 命中：9×probeCount×4 float（平面主序）
	/**
	 * 命中：镜面缓存段；`nullopt` = payload present=0（本次写入时镜面门关/设备不支持跳过）。
	 * 调用方在 `input.specularEnabled` 且能力可用时对 `nullopt` 走冷烘（然后覆盖写回完整缓存）。
	 */
	std::optional<RtgiSpecularCacheSection> specular;
	uint64_t payloadBytes = 0;    ///< 命中：payload 字节数（漫反射平面 + specular 段）
	double readMs = 0.0;          ///< 读盘+校验墙钟毫秒（命中/被拒）
};

/**
 * 读缓存条目：验证 magic/版本/头长/键/组哈希/形状/文件长/payload 校验和。
 * 文件不存在 = MissMissing（不出 warn，附相对最近缓存条目的变更组归因）；任一校验不符 =
 * WARN 点名原因 + 删除坏文件 + Rejected（调用方重烘）；全部通过 = Hit（计命中/读盘时间）。
 * @param key 期望键
 * @param input 烘焙输入（取网格形状/修正轮数/specular 参数）
 * @param cacheDir 缓存目录
 * @return 读取结果
 */
export RtgiGridCacheReadResult rtgiGridCacheLoad(const RtgiGridCacheKey& key,
	const RtgiBakeInput& input, const std::string& cacheDir);

/**
 * 原子写缓存条目（同目录唯一 tmp + rename；失败只 WARN 不阻断启动，与 asset_cache 同口径）。
 * 写前校验 `planes` 长度 = 9×probeCount×4；payload 转小端字节落盘。
 * @param key 缓存键
 * @param input 烘焙输入（取网格形状/修正轮数/specular 参数）
 * @param planes 最终场平面 floats（`packGridFieldPlanes` 产物）
 * @param specular 镜面缓存段（`nullopt` = present=0 仅写漫反射段）
 * @param cacheDir 缓存目录
 * @return true = 已写成功；false = 形状非法或 IO 失败（已出声）
 */
export bool rtgiGridCacheStore(const RtgiGridCacheKey& key, const RtgiBakeInput& input,
	const std::vector<float>& planes, const std::optional<RtgiSpecularCacheSection>& specular,
	const std::string& cacheDir);

/**
 * 缓存决策（启动期一次）：动态几何/显式冷跑/环境禁用/无法读取文件内容 ⟹ enabled=false 并出声；
 * 否则读 SPV/HDR 内容身份并构造键。单独成函数是为了把旁路判据收一处（`run` 不重复判）。
 */
export struct RtgiGridCachePlan {
	bool enabled = false;       ///< true = 本次走缓存（读/写都启用）
	RtgiGridCacheKey key;       ///< enabled=true 时的键
	std::string cacheDir;       ///< 解析后的目录
};

/**
 * 本次烘焙的缓存决策（含旁路日志/计数）。
 * @param input 烘焙输入（读 dynamicBlasCount/cacheBypass/skyHdrPath/键字段）
 * @return 计划；enabled=false 时已按原因打日志并计旁路
 */
export RtgiGridCachePlan rtgiGridCachePlan(const RtgiBakeInput& input);

/** RTGI 网格缓存计数（进程内诊断读数；命中/未命中/损坏/写盘/旁路/读盘秒）。 */
export struct RtgiGridCacheCounters {
	uint64_t hits = 0;      ///< 命中次数
	uint64_t misses = 0;    ///< 未命中次数（含损坏被拒）
	uint64_t corrupt = 0;   ///< 其中文件存在但被拒的次数
	uint64_t writes = 0;    ///< 成功写盘次数
	uint64_t bypasses = 0;  ///< 旁路次数（动态几何/显式冷跑/环境禁用/文件不可读）
	double readSeconds = 0; ///< 命中/被拒时的读盘+校验累计秒
};

/** 进程内唯一的 RTGI 网格缓存计数（函数内静态，同 asset_cacheCounters 先例）。 */
export RtgiGridCacheCounters& rtgiGridCacheCounters();

/** 打一条旁路日志（warn=true 用于动态几何/文件不可读；false 用于显式冷跑/环境禁用）并计数。 */
export void rtgiGridCacheLogBypass(std::string_view reason, bool warn);

/** 打一行汇总（有活动才出声：`rtgi: grid bake cache: 命中 H / 未命中 M / 损坏 C / 写盘 W / 旁路 B / 读盘 R ms`）。 */
export void rtgiGridCacheLogSummary();

/**
 * C2c-4：`RtgiBake::run` 与上层（`runRtgiGridBake` → `RtgiSpecularBake`）之间的缓存交接。
 * - 命中：`cacheHit=true`、`diffusePlanes` = 磁盘平面、`specular` = 磁盘镜面段（可空）；
 * - 冷跑：`cacheHit=false`、`diffusePlanes` = 本次最终场平面、`specular` 空；
 *   `specularEnabled=true` 时 `RtgiBake` **不写盘**（暂存于此），由上层在镜面冷烘后把两段
 *   一起落成一条 v4 缓存；镜面门关时仍由 `RtgiBake` 自己写漫反射段并打汇总。
 */
export struct RtgiBakeCacheHandoff {
	bool cacheEnabled = false;  ///< true = 本次走缓存（key/cacheDir 有效）
	bool cacheHit = false;      ///< true = 漫反射命中磁盘（无 bakeOnce/修正轮/dump）
	RtgiGridCacheKey key;       ///< cacheEnabled=true 时的键
	std::string cacheDir;       ///< 解析后的缓存目录
	std::vector<float> diffusePlanes;  ///< 最终漫反射场平面（命中来自盘，冷跑来自本次）
	std::optional<RtgiSpecularCacheSection> specular;  ///< 命中时磁盘镜面段（present=0 为空）
};

/**
 * 启动期一次性 SH9 探针网格烘焙。门关 = 装配层根本不构造/不调用（零分配零 shader object）。
 *
 * 用法（装配层）：门开、`buildTlas` 之后（且在 `runRtgiProbe` 同段——两者互不依赖，但都在
 * TLAS 成形后）构造本类（只存引用）→ `run(input)`（自带两次 submit + waitIdle + 落盘 +
 * 汇总日志）。析构只做销毁。
 */
export class RtgiBake {
   public:
	/**
	 * 只存引用与门位，**不碰设备**（门关态零 Vulkan 调用的落点）。
	 * @param device 设备层（raii device、图形队列与命令池经它取；门位 `rtgiEnabled()`）
	 * @param resources 资源层（VMA 分配器 + descriptor heap + compute 访问日志经它取）
	 * @parallel_group rtgi_surface_mirror —— 与 `rtgi_surface_bake.cppm::RtgiSurfaceBake` 的构造刻意
	 * 平行（表面探针/烘焙是同一套装配的两条路径）；合并会跨模块改接口面，理由见
	 * `rtgi_surface_bake_gpu.cppm` 头注释「重复的是 plumbing，不是事实」。
	 */
	RtgiBake(RGL::DeviceContext& device, RGL::Resources& resources);
	/** 销毁 buffer / 纹理 / shader object（描述符槽随 Resources 生命周期，本类不归还）。
	 * @parallel_group rtgi_surface_mirror —— 与 `RtgiSurfaceBake` 的析构刻意平行。 */
	~RtgiBake();

	/** 禁拷贝：持有独占 GPU buffer/纹理与 raii shader object。
	 * @parallel_group rtgi_surface_mirror —— 与 `RtgiSurfaceBake` 的禁拷贝声明刻意平行。 */
	RtgiBake(const RtgiBake&) = delete;
	/** 拷贝赋值删除：同上。 */
	RtgiBake& operator=(const RtgiBake&) = delete;

	/**
	 * 跑一次完整烘焙（两档射线）：CPU 生成射线 → 上传 → dispatch(R) → dispatch(4R) →
	 * 读回 + 多弹射修正轮（轮数 > 0 时最终场写回 planes）→ 拷进 9 枚 RGBA32F 3D 纹理 →
	 * 落盘 + 打汇总行（含**格式能力读数**，决定 E）。
	 * @param input TLAS + 颜色表 + 网格参数（见 `RtgiBakeInput`）
	 * @param handoff C2c-4 可选缓存交接（见 `RtgiBakeCacheHandoff`；nullptr = 旧行为，
	 *        specularEnabled=true 时不落盘缓存）
	 * @return 成功 = 已落盘并打完汇总（specularEnabled 且带 handoff 时写盘延后给上层）；
	 *         Error = 门关 / 输入非法 / 分配或提交失败
	 */
	[[nodiscard]] std::expected<void, Error> run(const RtgiBakeInput& input,
		RtgiBakeCacheHandoff* handoff = nullptr);

	/**
	 * 网格是否可作为**渲染器 GI 输入**（light.frag 的 9 均 3D 纹理）。
	 * 判据 = `run` 成功 **且** RGBA32F 支持 SAMPLED_IMAGE_FILTER_LINEAR（三线性采样前提）。
	 * 门关 / 烘焙失败 / 格式不可过滤 ⟹ false ⟹ 装配层把 `RtgiGridTuning::consume` 留 false，
	 * light.frag 按 `grid.x = 0` 早退（不采样）。
	 * @return true = 可以消费
	 */
	[[nodiscard]] bool consumable() const;

	/**
	 * 把另一张**同尺寸**静态烘焙场的 9 枚 SH 系数平面并入主体体场（启动期一次性）。
	 * SH9 辐照度线性：SH9(c_vol, N) + SH9(c_emissive, N) ≡ SH9(c_vol + c_emissive, N)。
	 * 源场本体不动；主体 `planes` 相加后经同一路径重装 9 枚 3D 纹理。
	 * @param planes `packGridFieldPlanes` 产物（长度须 = 9 × probeCount × 4）
	 * @param sourceParams 来源场网格参数（resX/Y/Z 须与主体一致）
	 * @return Error = 未烘焙 / 已合并过 / 尺寸不一致 / 上传或提交失败
	 */
	[[nodiscard]] std::expected<void, Error> mergeFieldPlanes(std::span<const float> planes,
		const RtgiGridParams& sourceParams);

	/**
	 * 实时 trace 需要的三枚烘焙堆槽（TLAS / 颜色表 / 天空细面表，语义见 `RtgiTraceSlots`）。
	 *
	 * @return 有值 = 烘焙已 `run` 且 `prepare` 成功（槽号有效、描述符已写）；
	 *         **nullopt** = 门关 / 从未 `run` / `prepare` 之前就失败。
	 *
	 * 🔴 判据是 `initialized`（= `run` 全链成功）而**不是** `trace.has_value()`（= `prepare`
	 * 成功）。两者差着 `createGridImages` → 两档 `bakeOnce` → `copyPlanesToImages` → 天空哨兵
	 * 与 M1b 自检那一段：那一段失败时槽号确实还有效，但**烘焙产物是坏的**（或半程 GPU 状态
	 * 未知），此时让实时侧接上去 = 把一次失败的烘焙洗成一次看起来正常的运行。装配层拿到
	 * nullopt 是**硬失败抛**（点名"烘焙没跑或失败"），不是静默不接。
	 *
	 * ⚠ 返回 nullopt 不区分"门关"与"烘焙失败"——装配层的错误消息把两种来源一起点名（区分它们
	 * 要把 `run` 的 Error 存下来，那是给一条只用于启动期一次的路由加状态；`Device rtgi gate:`
	 * 那行日志已经能一眼看出是哪一种）。
	 */
	[[nodiscard]] std::optional<RtgiTraceSlots> traceSlots() const;

   private:
	/** 全部成员（buffer、纹理、槽号、shader object）住实现分区（接口 unit 不含 Vulkan 类型）。 */
	struct Impl;
	/** 实现分区容器（不完整类型 + 出线构造/析构 = 标准 pImpl）。 */
	std::unique_ptr<Impl> impl;
};

}  // namespace RGL
