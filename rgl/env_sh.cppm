module;
#include <fmt/format.h>            // Σw=4π 护栏的 throw 消息（第三方头，GMF）
#include <glm/glm.hpp>             // vec3 / normalize（重投影与投影的向量数学）
#include <glm/gtc/type_ptr.hpp>    // make_vec3（源图 float 指针 → vec3）
export module env_sh;

import rlstd;
import image_codec;  // DecodedImageF（decodeHdr 产物，等距柱状投影的输入形态）

/**
 * env_sh —— env 环境光 SH 投影的纯数学（rlbase）：从 texture_pool.cppm 匿名 namespace
 * **逐字搬移**来的 5 个函数（cubeFaceDir / shBasis / projectRadianceSH9 /
 * srgbByteToLinearTable / projectFacesSH9），单测 = tests/test_env_sh.cppm。
 * 文件末尾另有两块**非搬移**的新增面：债-173 经纬粗网格天空表（口径与 projectRadianceSH9
 * 同源，故同模块；单测 = tests/test_sky_coarse_grid.cppm）、债-175 三带增益（受控偏差注入
 * 旋钮，吃的就是本模块产出的那 9 个系数；单测 = tests/test_env_sh_band_gain.cppm）。
 *
 * ## 为什么在 rlbase（分层判据 = AGENTS「这段逻辑需不需要一个 VkDevice 才能跑」）
 * 输入是像素缓冲 / 字节数组，输出是 9 × vec4 SH 系数，全程零设备调用 ⟹ rlbase，
 * `just test` 毫秒级可跑。搬移前住 texture_pool（rlscene）的**匿名 namespace** ⟹ 单测
 * **够不着**——这正是债-141 工作包第一步要解开的结：债-141（docs/还债总账.md 债-141 行）
 * 要求把两条口径变成机器判据，而函数不可达则判据无从写起：
 *  ① sRGB 口径与上传格式**同源**（srgbByteToLinearTable / projectFacesSH9 的 srgb 旗标，
 *     调用点按实际上传格式 eR8G8B8A8Srgb 决定旗标，2026-10-21）；
 *  ② faces 与 HDR 两路**同尺度**（Σw = 4π：projectFacesSH9 的 solidAngleScale 与
 *     projectRadianceSH9 的等距柱状 dΩ 求和必须同为 4π，否则缺 HDR 素材回落 faces 时
 *     曝光尺度分家——原缺陷漏乘 (2/size)² 放大 ~6.5 万倍、出厂全白）。
 *
 * ## 消费者
 *  · texture_pool（上传路径）：loadEnvCubeMapHdr → projectRadianceSH9 / cubeFaceDir；
 *    loadEnvCubeMapFiles → projectFacesSH9。sampleEquirect **留在** texture_pool（它只服务
 *    HDR 重投影，与 SH 投影判据无关，搬它 = 无判据收益的 churn）。
 *  · tests/test_env_sh.cppm（①② 判据本体）。
 *  · 债-173 经纬粗网格天空表（skyCoarseGrid / skyCoarseGridIndex /
 *    skyCoarseGridSolidAngles，见文件末尾分节注释）：RTGI 探针烘焙 miss 分支的天空回落；
 *    单测 = tests/test_sky_coarse_grid.cppm。它与 projectRadianceSH9 **共用**等距柱状约定，
 *    这是两函数写在同一模块的理由（口径必须同源，分文件 = 两份 π 字面量各漂各的）。
 *
 * ## 🔴 逐字搬移红线（截图逐位不变的前提）
 * 浮点运算顺序就是行为：出厂 HDR 路（projectRadianceSH9 + cubeFaceDir）的产物进
 * irradiance(N) 参与每帧着色，任何结合律重排 / FMA 合并都会挪动出厂截图锚（像素 sha256
 * bbc951f3a333206e…，2026-10-27 实测）。要改算式必须先 `just regress` 重立锚，不在本模块
 * 「顺手优化」的授权范围内。Σw=4π 的启动期 throw 护栏**原样保留**（它是 faces 路唯一的
 * 运行期防线，单测只是它的第二判据，不是替代）。
 */

namespace RGL {

/**
 * 单面重投影：cubemap 面 (x,y)（top-down，s/t ∈ [−1,1]）→ 方向向量 → 等距柱状经纬度。
 * 面方向表 = Vulkan/D3D/GL 立方体贴图标准（+X:(1,−t,−s) −X:(−1,−t,s) +Y:(s,1,t)
 * −Y:(s,−1,−t) +Z:(s,−t,1) −Z:(−s,−t,−1)）；经度 = atan2(x, −z)（图像中心朝 −Z，
 * GL 惯例），纬度 = asin(y)。
 * @param face 面号 0-5（+X,−X,+Y,−Y,+Z,−Z）
 * @param x 面内列（0 = 左）
 * @param y 面内行（0 = 上）
 * @param size 面边长
 * @return 归一化方向（未归一——经纬度换算只需比例，asin 前 clamp）
 */
export glm::vec3 cubeFaceDir(uint32_t face, uint32_t x, uint32_t y, uint32_t size) {
	const float s = 2.0f * (static_cast<float>(x) + 0.5f) / static_cast<float>(size) - 1.0f;
	const float t = 2.0f * (static_cast<float>(y) + 0.5f) / static_cast<float>(size) - 1.0f;
	switch (face) {
		case 0: return {1.0f, -t, -s};
		case 1: return {-1.0f, -t, s};
		case 2: return {s, 1.0f, t};
		case 3: return {s, -1.0f, -t};
		case 4: return {s, -t, 1.0f};
		default: return {-s, -t, -1.0f};
	}
}

/** 球谐 9 基（real SH，归一化常数烘焙进基函数——与 scene.slang irradiance 求值逐式相同，
 * 两端必须一致）。dir 须归一化；输出 9 项 Y00..Y22。
 * 归一化常数字面量与 scene.slang irradianceSH 逐字符一致（改一端必须同步另一端）。 */
inline std::array<float, 9> shBasis(glm::vec3 d) {
	return {
		0.282095f,
		0.48860251f * d.y,
		0.48860251f * d.z,
		0.48860251f * d.x,
		1.09254843f * d.x * d.y,
		1.09254843f * d.y * d.z,
		0.31539157f * (3.0f * d.z * d.z - 1.0f),
		1.09254843f * d.x * d.z,
		0.54627422f * (d.x * d.x - d.y * d.y)};
}

/**
 * 等距柱状 radiance → 漫反射辐照度 SH9（Phase 8 批次 ④a）。逐 texel 按 equirect 立体角
 * 余弦无关投影 radiance  onto SH（权重 = dΩ = cosθ·dφ·dθ，θ=纬度）；返回的 9 系数是
 * **radiance 投影**——余弦卷积（辐照度）在 shader `irradiance(N)` 里做（π·Y0·L0 +
 * (2π/3)·Σ_l1 + (π/4)·Σ_l2，与 learnopengl RadianceToIrradiance 同款，CPU/GPU 逐式对齐）。
 * @param src decodeHdr 产物（linear float RGB）
 * @return 9 × vec4 radiance SH 系数（.xyz=系数、.w 留白；未做辐照度卷积）
 */
export inline std::array<glm::vec4, 9> projectRadianceSH9(const DecodedImageF& src) {
	std::array<glm::vec3, 9> acc{};
	const float W = static_cast<float>(src.width);
	const float H = static_cast<float>(src.height);
	const float kPi = 3.14159265358979323846f;
	const float dOmega = (2.0f * kPi / W) * (kPi / H);  // 每 texel 立体角标称（θ 向 sin 另乘）
	for (uint32_t y = 0; y < src.height; ++y) {
		const float v = (static_cast<float>(y) + 0.5f) / H;
		const float lat = (0.5f - v) * kPi;              // [π/2, −π/2]
		const float cl = std::cos(lat);
		const float dy = std::sin(lat);
		const float weight = cl * dOmega;                // = sin(v·π)·dΩ（cosθ = sin(vπ)）
		for (uint32_t x = 0; x < src.width; ++x) {
			const float u = (static_cast<float>(x) + 0.5f) / W;
			const float lon = u * 2.0f * kPi - kPi;      // [−π, π]
			const glm::vec3 dir{cl * std::sin(lon), dy, -cl * std::cos(lon)};
			const glm::vec3 rgb = glm::make_vec3(&src.rgb[(static_cast<size_t>(y) * src.width + x) * 3]);
			const auto basis = shBasis(dir);
			for (int i = 0; i < 9; ++i) acc[i] += rgb * basis[i] * weight;
		}
	}
	std::array<glm::vec4, 9> sh;
	for (int i = 0; i < 9; ++i) sh[i] = glm::vec4{acc[i], 0.0f};
	return sh;
}

/** sRGB EOTF 查表（字节 → 线性）。与 cube 默认上传格式 eR8G8B8A8Srgb 的采样解码同式；
 *  上传被策略/DIAG 降到 UNORM 时调用方传 srgb=false（口径跟**实际格式**走，见调用点）。 */
export inline std::array<float, 256> srgbByteToLinearTable() {
	std::array<float, 256> table{};
	for (int i = 0; i < 256; ++i) {
		const float c = static_cast<float>(i) / 255.0f;
		table[static_cast<size_t>(i)] =
			c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
	}
	return table;
}

/** PNG faces 回落路径的 SH 近似：6 面 RGBA8 → 逐 texel 按面内坐标的 cube 立体角投影。
 * 🔴 2026-10-21 修两处标定（**缺 HDR 素材时"贴图全白"的根因**，与 mdi_shadow / 驱动无关）：
 *  ① **每 texel 立体角必须含 (2/size)² 归一**——只写 1/(1+s²+t²)^{3/2} 是**相对**权重，
 *     512² 面下把 SH 整体放大 ~6.5 万倍，漫反射 IBL 直接把 albedo 乘爆成白面；乘
 *     (2/size)² 后 Σw = 4π，与 projectRadianceSH9（等距柱状 dΩ 求和同为 4π）同尺度。
 *  ② 源是 sRGB 编码、cube 上传为 eR8G8B8A8Srgb（GPU 采样时解码）⟹ CPU 侧必须做同式
 *     sRGB→线性；按裸字节当线性会再亮 ~2–4 倍。
 *  面内坐标 (s,t) 与 `cubeFaceDir` 同式（2·(x+0.5)/size − 1），立体角用 (s,t) 而不是
 *  归一化方向的 x,y——后者角向衰减偏平，corner texel 另有 ~1.5× 误差。
 *  @param srgb 源字节是否为 sRGB 编码（= 上传格式是 eR8G8B8A8Srgb） */
export inline std::array<glm::vec4, 9> projectFacesSH9(const std::array<const uint8_t*, 6>& faces,
	uint32_t size, bool srgb) {
	std::array<glm::vec3, 9> acc{};
	const float inv255 = 1.0f / 255.0f;
	const auto srgbLut = srgbByteToLinearTable();
	const float solidAngleScale = 4.0f / (static_cast<float>(size) * static_cast<float>(size));
	const auto channel = [&](uint8_t byte) {
		return srgb ? srgbLut[byte] : static_cast<float>(byte) * inv255;
	};
	float wSum = 0.0f;  // 自检累积：见循环后的 4π 判据
	for (uint32_t face = 0; face < 6; ++face)
		for (uint32_t y = 0; y < size; ++y)
			for (uint32_t x = 0; x < size; ++x) {
				const glm::vec3 dir = glm::normalize(cubeFaceDir(face, x, y, size));
				const size_t idx = (static_cast<size_t>(y) * size + x) * 4;
				const glm::vec3 rgb(channel(faces[face][idx + 0]),
					channel(faces[face][idx + 1]), channel(faces[face][idx + 2]));
				const float s = 2.0f * (static_cast<float>(x) + 0.5f) / static_cast<float>(size) - 1.0f;
				const float t = 2.0f * (static_cast<float>(y) + 0.5f) / static_cast<float>(size) - 1.0f;
				const float r2 = 1.0f + s * s + t * t;
				const float w = solidAngleScale / (r2 * std::sqrt(r2));
				wSum += w;
				const auto basis = shBasis(dir);
				for (int i = 0; i < 9; ++i) acc[i] += rgb * basis[i] * w;
			}
	// 🔴 机器判据（2026-10-21）：权重按定义必须求和 = 4π（cube 覆盖全立体角）。这正是上面 ①
	//   的护栏——漏乘 (2/size)² 时 Σw ≈ 6·size²·0.5（512² 下约 78 万），启动期当场炸，
	//   而不是渲染成白屏让大家当"曝光风格"看着。实测 size=512 比例 1.000001。
	constexpr float kFourPi = 12.566370614f;
	if (std::abs(wSum - kFourPi) > 0.02f * kFourPi)
		throw std::runtime_error(fmt::format(
			"env faces SH: 立体角权重和 {} ≠ 4π（{}）——每 texel 的 (2/size)² 归一丢了？",
			wSum, kFourPi));
	std::array<glm::vec4, 9> sh;
	for (int i = 0; i < 9; ++i) sh[i] = glm::vec4{acc[i], 0.0f};
	return sh;
}

// ─────────────────────────────────────────────────────────────────────────────
// 经纬粗网格天空表（债-173）—— RTGI 探针烘焙 miss 分支的回落辐亮度。
//
// 为什么存在：rtgi_probe_grid.comp.slang 的射线打空时把 L 记成 0，而「miss 必须回落到
// 天空」是已裁决项（回落成 0 = 远处天空那一次弹射整个消失；实测丢掉的天空项是它交出的
// 全部 GI 的 3.29 倍）。选型否掉了「展开 env 自己的 SH9」（半球错 45%）与「二十面体均匀
// 细分」（均匀性只值 1.6× 格子数、定位要扫 320×3 次点乘），定案 = **经纬粗网格**：着色器
// 侧定位只要两次浮点取整。本刀只做 CPU 侧烘焙与定位，不碰 shader / 契约 / imgqa。
//
// 🔴 等距柱状约定与 projectRadianceSH9 **逐字同源**（v/lat/cl/dy/u/lon/dΩ 全部同式同序）：
// 两张表吃同一份解码图、同一套面积权重，任何一侧「顺手改一下」都会变成两份事实漂移。
//
// 🔴 上界**不钳制**（只做 max(0,·) 下界）。这一点极易搞错，理由钉死：
// texture_pool 里那个 glm::clamp(…, 0, 60000) 位于 loadEnvCubeMapHdr 的 packHalf2x16 之前，
// 注释自述理由是「超亮 texel packHalf2x16 溢出成 inf」——half 上限 65504，**是存储格式
// 约束，不是辐射度量约定**。sampleEquirect 本体没有任何上界钳制，而 projectRadianceSH9
// 吃的是未钳的解码图。本表面向 float32 StructuredBuffer，不存在 half 溢出；若误加钳制会
// 静默削掉本图 5.157% 的天空能量（超 60000 的纹素只占 0.00026% 面积，但那是太阳）。
// ─────────────────────────────────────────────────────────────────────────────

/** 与 projectRadianceSH9 同一个 π 字面量（两侧必须逐字符相同，否则 dΩ 逐位不等）。 */
inline constexpr float kSkyPi = 3.14159265358979323846f;

/**
 * 轴向定位：单位方坐标 f ∈ [0,1] → 第几格。**这就是契约**（着色器侧逐字复刻）。
 * 右端点 f = 1 归最后一格；f 略越界先钳回（NaN 走 `f > 0` 为假 ⟹ 落第 0 格，而两个
 * 调用点都已在门口把非有限输入判成哨兵/早退，此臂不可达、无对应单测）。
 * @param f 单位方坐标（调用方保证有限）
 * @param n 该轴格数（≥ 1）
 */
inline uint32_t skyAxisIndex(float f, uint32_t n) {
	const float c = f > 0.0f ? (f < 1.0f ? f : 1.0f) : 0.0f;
	const uint32_t i = static_cast<uint32_t>(c * static_cast<float>(n));
	return i < n ? i : n - 1;
}

/**
 * 把 env 逐 texel 的 L·dΩ 与 dΩ 各自累进它所属的那一格（**唯一**的分箱实现；
 * skyCoarseGrid 与 skyCoarseGridSolidAngles 共用，避免两份映射漂移）。
 * 分子分母同一个掩模 ⟹ 逐格均值 L̄ = lum/solid 的能量由构造守恒。
 * 🔴 均值**不许**靠「在格里打几个点」求——太阳 0.5° 必然漏，故按面积累加。
 * @param src decodeHdr 产物（linear float RGB）
 * @param nx 经度格数（≥ 1） @param ny 纬度格数（≥ 1）
 * @param solid 输出：逐格 Σ dΩ（sr），长度 nx·ny，主序 iy·nx + ix；空格为 0
 * @param lum 输出：逐格 Σ(L·dΩ)，L 已做 max(0,·) 下界
 */
inline void skyGridAccumulate(const DecodedImageF& src, uint32_t nx, uint32_t ny,
	std::vector<float>& solid, std::vector<glm::vec3>& lum) {
	const size_t cells = static_cast<size_t>(nx) * ny;
	solid.assign(cells, 0.0f);
	lum.assign(cells, glm::vec3{0.0f});
	const float W = static_cast<float>(src.width);
	const float H = static_cast<float>(src.height);
	const float dOmega = (2.0f * kSkyPi / W) * (kSkyPi / H);  // 每 texel 立体角标称（同 projectRadianceSH9）
	for (uint32_t y = 0; y < src.height; ++y) {
		const float v = (static_cast<float>(y) + 0.5f) / H;
		const float lat = (0.5f - v) * kSkyPi;  // [π/2, −π/2]，y=0 是**上方**
		const float weight = std::cos(lat) * dOmega;
		const uint32_t rowBase = skyAxisIndex(v, ny) * nx;  // iy·nx（iy 与 v 同向：0 = 上方）
		for (uint32_t x = 0; x < src.width; ++x) {
			const float u = (static_cast<float>(x) + 0.5f) / W;
			const size_t texel = static_cast<size_t>(y) * src.width + x;
			const glm::vec3 rgb = glm::make_vec3(&src.rgb[texel * 3]);
			// 只做下界：负值（坏解码）不可表示为辐亮度；上界见分节头红线。
			const glm::vec3 L{rgb.x > 0.0f ? rgb.x : 0.0f, rgb.y > 0.0f ? rgb.y : 0.0f,
				rgb.z > 0.0f ? rgb.z : 0.0f};
			const uint32_t cell = rowBase + skyAxisIndex(u, nx);
			lum[cell] += L * weight;
			solid[cell] += weight;
		}
	}
}

/**
 * 经纬粗网格表：把等距柱状 env 按**面积**分箱成 nx×ny 格，逐格求能量守恒的均值辐亮度。
 * 输出 = nx·ny 个 glm::vec3，主序 = iy·nx + ix（ix 经度、iy 纬度，iy=0 对应**上方**，
 * 与源图 v 同向）。逐格均值 = Σ(L·dΩ) / Σ(dΩ)（分子分母同一掩模 ⟹ 能量由构造守恒）。
 * @param src decodeHdr 产物（linear float RGB，与 projectRadianceSH9 同一入参形态）
 * @param nx 经度格数（≥ 1；0 = 非法，返回空表）
 * @param ny 纬度格数（≥ 1；0 = 非法，返回空表）
 * @return nx·ny 格均值辐亮度；nx 或 ny 为 0 → 空表；格子比 texel 细而落空的格 → 0（不是 NaN）
 */
export inline std::vector<glm::vec3> skyCoarseGrid(const DecodedImageF& src, uint32_t nx,
	uint32_t ny) {
	if (nx == 0 || ny == 0)
		return {};  // 哨兵早退：形状无定义，不返回「长度 0 但看起来像 nx=0 的表」
	std::vector<float> solid;
	std::vector<glm::vec3> lum;
	skyGridAccumulate(src, nx, ny, solid, lum);
	std::vector<glm::vec3> table(lum.size());
	for (size_t i = 0; i < lum.size(); ++i) {
		const float w = solid[i];
		table[i] = w > 0.0f ? lum[i] / w : glm::vec3{0.0f};  // 空格 → 0，不许 0/0 = NaN
	}
	return table;
}

/**
 * 逐格立体角（sr），主序同 skyCoarseGrid。与 skyCoarseGrid 共用同一次分箱累加，
 * 因此「Σ solid = 4π」是**这张表自己的**面积守恒判据（极区退化在这里出声），
 * 而不是测试另算一份权重。下游闭式探针用它把表还原成总能量。
 * @param src 与 skyCoarseGrid 同一张图（只用它的宽高）
 * @return nx·ny 个立体角；nx 或 ny 为 0 → 空表
 */
export inline std::vector<float> skyCoarseGridSolidAngles(const DecodedImageF& src, uint32_t nx,
	uint32_t ny) {
	if (nx == 0 || ny == 0)
		return {};
	std::vector<float> solid;
	std::vector<glm::vec3> lum;
	skyGridAccumulate(src, nx, ny, solid, lum);
	return solid;
}

/**
 * 方向 → 格子下标。**它就是契约**：着色器侧将逐字复刻下面两个表达式与线性化，
 * 烘焙与查询只要有一份漂移，总能量一位不变而画面全错（本项目登记过的反模式：
 * 「对账伙伴模块：判据必须钉序/映射，不能只钉聚合量」）。
 *
 * 约定（与 projectRadianceSH9 / skyGridAccumulate 同源）：
 *   t = 0.5 − asin(clamp(dir.y, −1, 1)) / π      // 纬度参数，0 = 正上方
 *   s = (atan2(dir.x, −dir.z) + π) / (2π)        // 经度参数，与源图 u 同向
 *   iy = int(t · ny)（t=1 归 ny−1）、ix = int(s · nx)（s=1 归 nx−1）
 *   index = iy · nx + ix                          // 🔴 ix 是快变轴
 *
 * @param nx 经度格数 @param ny 纬度格数
 * @param dir **单位**方向（世界空间，与 irradiance(N) 同一空间）
 * @return 格子下标；dir 非单位向量 / 非有限（NaN、inf、零向量）/ nx 或 ny 为 0 → 返回
 *         nx·ny 哨兵（越出表尾，调用方须处理，不许直接当下标索引）
 */
export inline uint32_t skyCoarseGridIndex(uint32_t nx, uint32_t ny, glm::vec3 dir) {
	if (nx == 0 || ny == 0)
		return nx * ny;  // == 0，仍是「越出表尾」的哨兵（表尾在 nx·ny−1）
	const float len2 = glm::dot(dir, dir);
	// 先验有限性与单位性：NaN 参与比较恒 false，不先挡就会把坏方向算成某个合法格子（假绿）。
	if (!std::isfinite(len2) || std::abs(len2 - 1.0f) > 1e-4f)
		return nx * ny;
	const float t = 0.5f - std::asin(std::clamp(dir.y, -1.0f, 1.0f)) / kSkyPi;
	const float s = (std::atan2(dir.x, -dir.z) + kSkyPi) / (2.0f * kSkyPi);
	return skyAxisIndex(t, ny) * nx + skyAxisIndex(s, nx);
}

// ─────────────────────────────────────────────────────────────────────────────
// 受控偏差注入：环境 radiance SH9 的**三带增益**（债-175 的验收线量具，引擎侧那一半）
//
// 为什么存在：GT 主判据 L1 已换到**辐照度域**（docs/rtgi_gt_参考路径追踪.md §0/§3），
// 但那条验收线本身还没有数——「出射漫反射辐照度差百分之几，画面开始可辨」只能实测
// （债-175）。实测要一个能**单独缩放某一带**的旋钮：全局强度只覆盖 DC（l=0）一种误差
// 形状，而实测的表示误差住在**高阶**（①i：同一个型系数域 46.87% → 辐照度域 13.31%，
// 差额正是余弦卷积把 l=2 阻尼到 0.25 抹掉的）⟹ 线必须取三带里**最敏感**那一带的阈值，
// 定高了会放过可见误差。
//
// 🔴 缩辐亮度带 = 缩辐照度带（本旋钮的合法性前提，不写清后来人会以为缩错了量）：
// `rgl/shaders/scene.slang::irradianceSH(n)` 的余弦卷积是**逐带对角**的——
// A = [π, 2π/3×3, π/4×5]（l0 / l1 三项 / l2 五项），即 E 的第 l 项只含 c 的第 l 项。
// ⟹ 把 g 乘在辐亮度系数 c_l 上，与乘在辐照度 E 的第 l 带贡献上，是同一个数。
// 本旋钮缩的就是「出射辐照度的第 l 带」，不是某个中间量。
//
// 🔴 射程（只此一路）：作用在送进 scene data 的那 9 个系数上，唯一作用点 =
// `render_list_impl` 每帧拷 `sceneData.irradianceSH` 那一句（`Environment` 存的是**未缩放的
// 原值**）。刻意放在**每帧拷贝处**而不是装载期的 setIrradianceSH：这样增益住 `SceneEnv` ctx、
// 可热重载，扫一档 ≈0.3s 而不是重开进程 ≈13s（理由全文 → scene_context.cppm 字段头注释）。
// 天空盒背景与镜面立方图（loadEnvCubeMapHdr 的 packHalf2x16 那条路）吃的是**另一份数据**
// （env cubemap 资产），一个 bit 都不经过这里；shader 侧 `irradianceSH` 的求值端也不动
// （它是共用求值端，动它 = 动交付图其他消费者）。
// 接线唯一性由 tests/test_env_sh_band_gain.cppm 的源树对账用例钉。
//
// 🔴 恒等必须**零成本**（三枚出厂截图锚逐位不变的前提）：默认 {1,1,1} 走早退，一次乘法
// 都不做。乘 1.0f 本身在 IEEE754 下确实逐位不变，但"确实不变"依赖「这一句没被和别的
// 算术融合/重排」——本模块头那条「浮点运算顺序就是行为」红线不许拿这种依赖去赌出厂锚，
// 故用分支把恒等档与注入档**结构性分开**（先例 = asset_profile::applyUnitScale 的恒等早退）。
// 分支的另一半是**可观测**：返回的 applied 说"这一档真的动过系数"（单测钉它——光看 9 个
// 系数分不出"早退"与"乘了 1.0"）。**出声**不在作用点：那是每帧路径，打日志会刷屏，warn 由
// 配置侧按 isIdentity() 各打一次（main_assets 装载 / main_wiring 热重载）。
// 量具必须能区分"这一档看不出画面变化"与"旋钮根本没接上"——两者在像素上完全同形。
// ─────────────────────────────────────────────────────────────────────────────

/**
 * 环境 radiance SH9 的三带增益（配置 `environment.sh_band_gain = { l0, l1, l2 }`）。
 * 🔴 本结构的成员初值 = 这三枚默认值的**全项目唯一真相源**（配置层缺键回落到它，
 * 不另抄一份 1.0f）。默认全 1 = 恒等 = 出厂画面逐位不变。
 */
export struct ShBandGain {
	float l0 = 1.0f;  ///< l=0 带（SH 系数下标 0）
	float l1 = 1.0f;  ///< l=1 带（下标 1..3；基里是 **y,z,x** 序，三量共用本增益）
	float l2 = 1.0f;  ///< l=2 带（下标 4..8）

	/**
	 * 三枚增益是否恰为 1.0f。🔴 用 `==` 而不是容差：恒等档的语义是「一个 bit 都不动」，
	 * 与 1.0 差 1e-7 的增益是**注入档**（它要乘），把它读成恒等 = 静默丢掉一档实验。
	 * @return 全为 1.0f → true
	 */
	[[nodiscard]] bool isIdentity() const { return l0 == 1.0f && l1 == 1.0f && l2 == 1.0f; }
};

/**
 * 第 l 项（l ∈ [0,9)）该乘哪一带 —— **带→索引映射的唯一声明点**。
 * 边界写 1/4 两个常数（不是 0/3/5 三段式）：l1 占 1..3、l2 占 4..8 与
 * `scene.slang::irradianceSH` 的 sh[0..8] 同序（l1 三分量 = y,z,x）。
 * 🔴 export 的理由不是"外面要用它算"，是**这条映射本身就是契约**，单测逐下标钉它
 * （结果侧的"哪几格变了"由 applyShBandGain 的用例钉，两处一起改才过 = 交叉核对）。
 * @param g 三带增益
 * @param l SH 系数下标（调用方保证 0..8；越界落到 l2 带，无调用点这么用）
 */
export inline float bandGainOf(const ShBandGain& g, int l) {
	return l < 1 ? g.l0 : (l < 4 ? g.l1 : g.l2);
}

/** applyShBandGain 的产物：缩放后的系数 + 「这一档真的动过没有」。 */
export struct ShBandGainResult {
	std::array<glm::vec4, 9> sh;  ///< 缩放后的 radiance SH9（恒等档 = 入参逐位拷贝）
	bool applied = false;  ///< false = 恒等档（早退，一次乘法都没做）；true = 已注入偏差
};

/**
 * 逐带缩放 radiance SH9（受控偏差注入的本体；纯函数，零设备）。
 * @param sh projectRadianceSH9 / projectFacesSH9 的产物（.xyz = 系数、.w 留白）
 * @param g 三带增益
 * @return 缩放结果；恒等档逐位返回入参且 applied = false
 */
export inline ShBandGainResult applyShBandGain(const std::array<glm::vec4, 9>& sh,
	const ShBandGain& g) {
	if (g.isIdentity())
		return {sh, false};  // 恒等早退：出厂路径上本旋钮不存在（见分节头红线）
	std::array<glm::vec4, 9> out;
	for (int l = 0; l < 9; ++l)
		out[l] = sh[l] * bandGainOf(g, l);  // .w 恒 0，乘任何有限增益仍是 0
	return {out, true};
}

}  // namespace RGL
