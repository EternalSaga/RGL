module;
#include <fmt/format.h>            // Σw=4π 护栏的 throw 消息（第三方头，GMF）
#include <glm/glm.hpp>             // vec3 / normalize（重投影与投影的向量数学）
#include <glm/gtc/type_ptr.hpp>    // make_vec3（源图 float 指针 → vec3）
export module env_sh;

import kdxstd;
import image_codec;  // DecodedImageF（decodeHdr 产物，等距柱状投影的输入形态）

/**
 * env_sh —— env 环境光 SH 投影的纯数学（kdxbase）：从 texture_pool.cppm 匿名 namespace
 * **逐字搬移**来的 5 个函数（cubeFaceDir / shBasis / projectRadianceSH9 /
 * srgbByteToLinearTable / projectFacesSH9），单测 = tests/test_env_sh.cppm。
 * 文件末尾另有两块**非搬移**的新增面：债-173 经纬粗网格天空表（口径与 projectRadianceSH9
 * 同源，故同模块；单测 = tests/test_sky_coarse_grid.cppm）、债-175 三带增益（受控偏差注入
 * 旋钮，吃的就是本模块产出的那 9 个系数；单测 = tests/test_env_sh_band_gain.cppm）。
 *
 * ## 为什么在 kdxbase（分层判据 = AGENTS「这段逻辑需不需要一个 VkDevice 才能跑」）
 * 输入是像素缓冲 / 字节数组，输出是 9 × vec4 SH 系数，全程零设备调用 ⟹ kdxbase，
 * `just test` 毫秒级可跑。搬移前住 texture_pool（kdxscene）的**匿名 namespace** ⟹ 单测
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

namespace Knodax {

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
export inline std::array<float, 9> shBasis(glm::vec3 d) {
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
// 均匀多面体天空表（债-172 的修法；表示选型的五次修正 → docs/还债总账.md 债-173）
//
// 为什么需要：烘焙的 miss 射线要把「这个方向有多少天空光」带回来。直接按射线方向采真图
// **不可用**——1024 条方向由 `gridGoldenRay(i)` 生成、只依赖 i（所有探针共用一组），太阳
// 0.5° / 方向间距 11°，实测 c0 误差 72–77% 且**不随射线数收敛**（比值 0.94×）。
// 付得起的解法 = 先把天空按**面积**压成若干近等面积的面，每条 miss 射线查它落在哪一面、
// 取该面的平均辐亮度；SH 累加仍逐射线做（分段常数辐亮度，不是"整面能量堆到面心"）。
// 均匀性是本质属性：经纬格子面积跨度大 ⟹ 没有任何分辨率能同时满足「格子别抹平太阳」与
// 「每个格子摊得到方向」，实测半球误差 72%；二十面体细分 1280 面 10.56%（好 7 倍）。
//
// 面数 = 20·4^level（level 3 = 1280 ≈ 出厂 1024 条射线）。level 是**契约常数**：
// 着色器按 `kSkyTableCellsPerBase` 算基面偏移，改它必须同步 `rtgi_probe_grid.comp.slang`。
//
// 🔴 定位判据的唯一真相源 = 本文件生成的平面表：CPU 分箱与着色器定位扫**同一组**三平面
// （`p_k = v_k × v_{k+1}`，`dot(p_k, dir) ≥ 0` 三者全中 = 在该面内），平面原样上传进
// StructuredBuffer ⟹ 着色器里没有第二份二十面体常数（本项目登记过的「两份事实各漂各的」）。
// ─────────────────────────────────────────────────────────────────────────────

/// 二十面体细分级数（3 ⟹ 20·4³ = 1280 面；契约常数，见上段）。
/// 🔴 **为什么是 3 而不是 4**（实测，2026-11-01）：level 4（5120 面）把聚合误差从 26.8% 抬到
/// 90.9%——细分让"含太阳的那一面"均值更大，而 1024 条共用方向落进它的概率同比缩小 ⟹ 太阳的
/// Bernoulli 方差变大（同一根因：方向集不随探针变，所有探针一起翻车）。level 2（320 面）与
/// level 3 持平（26.9%）⟹ 该误差的主项不是表的角分辨率，而是太阳的采样方差本身。
export inline constexpr uint32_t kSkyTableLevel = 3u;
/// 二十面体基面数（恒定 20；着色器第一级扫描上界）。
export inline constexpr uint32_t kSkyTableBaseFaces = 20u;
/// 每个基面的细面数 = 4^level（着色器按基面号 × 本值定偏移）。
export inline constexpr uint32_t kSkyTableCellsPerBase = 1u << (2u * kSkyTableLevel);
/// 总面数 = 20 × 4^level（1280）。
export inline constexpr uint32_t kSkyTableCells = kSkyTableBaseFaces * kSkyTableCellsPerBase;

/// 一个球面三角形的三条边平面（`p_k = v_k × v_{k+1}`；方向在该面内 ⟺ 三个点乘全 ≥ 0）。
/** 一个球面三角形的三条边平面（`p_k = v_k × v_{k+1}`；方向在该面内 ⟺ 三个点乘全 ≥ 0）。 */
export struct SkyTriPlanes {
	glm::vec3 p0{0.0f};  ///< 边 (v0→v1) 的平面法线
	glm::vec3 p1{0.0f};  ///< 边 (v1→v2)
	glm::vec3 p2{0.0f};  ///< 边 (v2→v0)
};

/**
 * 均匀多面体天空表（20 基面 + 20·4^level 细面）。
 *
 * 字段分开而不是塞一个 packed struct：几何/平面给「定位」用，`cellMean` 给「查辐亮度」用，
 * 上游（引擎 / 闭式侧）各取所需；GPU 侧的两张 buffer 由调用点按契约逐字段搬。
 */
export struct IcoSkyTable {
	std::vector<glm::vec3> verts;                     ///< 全部顶点（前 12 = 二十面体；其后 = 细分中点）
	std::vector<std::array<uint32_t, 3>> cellVerts;   ///< 细面顶点下标（1280 × 3；诊断/立体角）
	std::array<SkyTriPlanes, kSkyTableBaseFaces> base{};  ///< 基面平面（着色器第一级）
	std::vector<SkyTriPlanes> cells;                  ///< 细面平面（基面主序：b·perBase + k）
	std::vector<glm::vec3> cellMean;                  ///< 面均值辐亮度（能量加权，ΣL·dΩ/ΣdΩ）
	std::vector<float> cellSolid;                     ///< 分箱 ΣdΩ（sr；Σ 全部 = 等距柱状求积的 4π）
	uint32_t missBins = 0;  ///< 定位落哨兵的分箱数（**必须为 0**；非 0 = 覆盖有洞，见 filled）
};

/**
 * 单位球面三角形立体角（Van Oosterom–Strackee；测试与诊断的独立第二实现——不读分箱累加，
 * 只用三个顶点，抓「平面/顶点/分箱错位」）。
 * @param a 单位方向 @param b 单位方向 @param c 单位方向
 * @return 立体角（sr，恒正）
 */
export inline float skyTriSolidAngle(glm::vec3 a, glm::vec3 b, glm::vec3 c) {
	const float num = glm::dot(a, glm::cross(b, c));
	const float den = 1.0f + glm::dot(a, b) + glm::dot(b, c) + glm::dot(c, a);
	return std::abs(2.0f * std::atan2(num, den));
}

namespace skyTableDetail {

/** 二十面体 12 顶点（黄金比坐标；与 `tools/rtgi_sky_ref.py` ①e 的 IC0 逐字同表）。 */
inline constexpr std::array<std::array<float, 3>, 12> kIcoVerts{{
	{-1.0f, 1.61803398875f, 0.0f}, {1.0f, 1.61803398875f, 0.0f},
	{-1.0f, -1.61803398875f, 0.0f}, {1.0f, -1.61803398875f, 0.0f},
	{0.0f, -1.0f, 1.61803398875f}, {0.0f, 1.0f, 1.61803398875f},
	{0.0f, -1.0f, -1.61803398875f}, {0.0f, 1.0f, -1.61803398875f},
	{1.61803398875f, 0.0f, -1.0f}, {1.61803398875f, 0.0f, 1.0f},
	{-1.61803398875f, 0.0f, -1.0f}, {-1.61803398875f, 0.0f, 1.0f},
}};

/** 二十面体 20 个基面（顶点下标；与 `rtgi_sky_ref.py` ①e 的 IF0 逐字同表）。 */
inline constexpr std::array<std::array<uint32_t, 3>, 20> kIcoFaces{{
	{0, 11, 5}, {0, 5, 1}, {0, 1, 7}, {0, 7, 10}, {0, 10, 11},
	{1, 5, 9}, {5, 11, 4}, {11, 10, 2}, {10, 7, 6}, {7, 1, 8},
	{3, 9, 4}, {3, 4, 2}, {3, 2, 6}, {3, 6, 8}, {3, 8, 9},
	{4, 9, 5}, {2, 4, 11}, {6, 2, 10}, {8, 6, 7}, {9, 8, 1},
}};

/** 三条边平面（`p_k = v_k × v_{k+1}`；不归一化——判据只看符号）。 */
inline SkyTriPlanes triPlanes(glm::vec3 a, glm::vec3 b, glm::vec3 c) {
	return SkyTriPlanes{.p0 = glm::cross(a, b), .p1 = glm::cross(b, c), .p2 = glm::cross(c, a)};
}

/**
 * 点在球面三角形内的判据（three half-spaces）。
 *
 * ⚠ 容差 `-1e-6` 是**必需**的，不是宽松：二十面体的 12 个顶点方向被 5 个面共享，float 下
 * 顶点与相邻平面会出现 1 ulp 的负值（实测 3/12 个顶点落哨兵）⟹ 覆盖出现针孔。棱/顶点上的
 * 方向同时被邻面接受是**合法**的（取扫描序第一个），CPU 分箱与着色器必须用同一个容差。
 */
inline bool insideTri(const SkyTriPlanes& pl, glm::vec3 d) {
	constexpr float kEps = -1e-6f;
	return glm::dot(pl.p0, d) >= kEps && glm::dot(pl.p1, d) >= kEps
		&& glm::dot(pl.p2, d) >= kEps;
}

}  // namespace skyTableDetail

/**
 * 方向 → 细面下标（`table.cells` 的下标；基面主序 = b·`kSkyTableCellsPerBase` + k）。
 *
 * 🔴 **着色器逐字复刻这条扫描**：基面 0..19 取第一个「三平面全 ≥ 0」，再在该基面的
 * perBase 个细面里按同序取第一个。两侧唯一的共享事实是上传上去的那两份平面表
 * （本函数与 shader 都只做点乘，不各自造几何）⟹ 分箱与查询不可能"各错一半还对得上"。
 *
 * @param table 表（平面已填）
 * @param dir 方向（**单位**向量；非单位不重归一化——调用方保证）
 * @return 细面下标；无面命中（数值退化 / 非有限输入）= `kSkyTableCells` 哨兵
 */
export inline uint32_t icoSkyCellOf(const IcoSkyTable& table, glm::vec3 dir) {
	const float len2 = glm::dot(dir, dir);
	// 零向量对任何平面都"在边界上"（点乘全 0）⟹ 不先挡就会静默落进 0 号面
	if (!std::isfinite(len2) || len2 <= 0.0f)
		return kSkyTableCells;
	for (uint32_t b = 0; b < kSkyTableBaseFaces; ++b)
		if (skyTableDetail::insideTri(table.base[b], dir)) {
			const uint32_t first = b * kSkyTableCellsPerBase;
			for (uint32_t k = 0; k < kSkyTableCellsPerBase; ++k)
				if (skyTableDetail::insideTri(table.cells[first + k], dir))
					return first + k;
			return kSkyTableCells;  // 基面命中而细面全不中 = 几何/平面表坏了（哨兵）
		}
	return kSkyTableCells;
}

/**
 * 建表（实现住 `env_sh:impl` 分区——接口 BMI 不含函数体；先例 = rtgi_bake 的 :impl）。
 * @param src 解码图 @param boxFactor 分箱块边长（0/1 = 逐 texel）
 * @return 表（几何 + 逐面均值；未填图的空表 `icoSkyTableFilled` 为 false）
 */
export IcoSkyTable buildIcoSkyTable(const DecodedImageF& src, uint32_t boxFactor = 16u);

/**
 * 表是否已被真正填过（分箱立体角之和 ≈ 4π）。
 * 用途：把「locator 全 miss 导致整张表为 0」与「天空本来就是黑的」分开——前者是接线 bug，
 * 后者是合法配置；两者在逐面均值上长得一模一样。
 * @param table 表 @param tolerance 相对容差（ΣΩ/4π − 1 的绝对值上界）
 * @return true = 覆盖完整（可当天空表用）
 */
export inline bool icoSkyTableFilled(const IcoSkyTable& table, float tolerance = 1e-3f) {
	if (table.missBins != 0u)
		return false;  // 有分箱没落进任何面 = 覆盖有洞（4π 和可能只差一点点，抓不到）
	double sum = 0.0;
	for (const float s : table.cellSolid)
		sum += s;
	const double fourPi = 4.0 * 3.14159265358979323846;
	// 第二项是**等距柱状中点求积**的误差，不是覆盖误差：H 行时 ≈ (π/H)²/24（2048 行 ≈ 1e-7）。
	return std::abs(sum / fourPi - 1.0) <= static_cast<double>(tolerance);
}

// ─────────────────────────────────────────────────────────────────────────────
// 天空方向的**确定性分层逆 CDF 采样**（GT 一期机制；裁决依据 → docs/rtgi_gt_参考路径追踪.md §5d）
//
// 为什么必须是它（三条都来自实测，不是偏好）：
//  ① **均匀方向采样在这个 env 上不可积**：太阳张角 0.53° ≈ 6.7e-5 sr（占全空间 5.3e-6），
//     1024 条均匀射线的期望命中数 ≈ 0.005 ⟹ 常态是"一条都没打着"，打着的概率 ≈ 0.5%，
//     而单次命中的贡献按 §5c 实测约等于整枚探针的 400 倍。§5c 的 MC 实测变异系数 49.7%
//     就是这个机制的数值表现；确定性均匀采样只是把"随机翻车"换成"固定翻车"，同样不可用。
//  ② **解析拆太阳被否决**（§5d 二次修正）：晚上 / 阴天 / 云后漫射 / 多光源夜景都没有一个
//     可拆的球冠，判断"有没有太阳"本身就要阈值——而阈值正是本文件反复禁止的东西。
//  ③ **分层逆 CDF 对任意分布无偏、且完全确定性**：没有随机数 ⟹ 重放逐位可复现 ⟹
//     "紧累加"那条判据的推导容差一个字都不降级，只是每条射线多除一个已知常数。
//
// ## 口径（与 projectRadianceSH9 / skyCoarseGrid* 同源，改一端必须同步另一端）
//  · 经纬参数与 `projectRadianceSH9` **逐字相同**（lon = u·2π−π、lat = (0.5−v)π、
//    dir = (cos(lat)sin(lon), sin(lat), −cos(lat)cos(lon))）；
//  · 亮度 = 三通道 `max(0,·)` 的算术平均（只下界钳；上界那个 60000 属于 packHalf2x16 的
//    half 溢出保护，不在本路径上——照抄会造出 §5c 文件头第 ③ 条那个 5.157% 的假残差）；
//  · **pdf 与积分必须吃同一个亮度函数**：Python 侧第一版"先取通道均值再钳、采样器先钳再取
//    均值"造成 pdf 不再 ∝ 被积函数，l=0 的零方差性质被破坏，系统偏 2.6%——而主对照
//    （IS vs 求积）当时 z<2 完全看不出来，只有那条解析锚点红了。
//
// ## 估计量（写成公式，免得后来者从代码反推）
//   要算的是 c_l = ∫_{S²} L(ω)·Y_l(ω) dω。
//   把等距柱状图按 `cell`×`cell` 像素分箱，第 k 格：w_k = Σ_{格内} lum·dΩ、Ω_k = Σ_{格内} dΩ。
//   pdf(ω) = (w_k / A_tot) · (1 / Ω_k)，其中 A_tot = Σ_k w_k。
//   ⟹ 每条样本的贡献 = L(ω_i) / (R · pdf(ω_i)) = L(ω_i)·A_tot·Ω_k / (R·w_k)。
//   GT 侧累加 `c_l += contrib · Y_l(dir)`，R 条求和即得 c_l（已含 1/R）。
//
// ## 两条构造性不变量（单测直接钉，破了就是算错，不是"精度差一点"）
//  ① **pdf ∝ 逐像素亮度** ⟹ 灰度 env 的每条样本贡献恒为 A_tot/R（亮度在 L 与 pdf 里抵消），
//     ⟹ **c_0 = A_tot·Y0 精确成立**（A_tot = Σ lum·dΩ，与 projectRadianceSH9 同一趟逐像素和），
//     只受浮点求和顺序影响。⚠ 零方差**只对 l=0**：它要求 L·Y_l/pdf 是常数，而 Y_l 只有
//     l=0 才是常数；l>0 只剩 Y_l 的方向求积残差（实测 ≤0.15% of c0）。
//     🔴 这条性质**依赖"CDF 建在像素级"**：第一版建在 8×8 分箱上，格内只有一个亮像素时
//     只剩 ~R/64 条样本分辨它，太阳型尖峰 c0 实测偏 **15.1%**；改像素级后同一张图偏
//     **0.004%**。分箱是错误的那一层复杂度——别为了省 34 MB 前缀和把它加回来。
//  ② Σ_k w_k = A_tot，且常数 env 时 A_tot = 4π·v（等距柱状像素铺满球面）。
//
// ## 射程与调用方契约
//  · 本函数**不碰设备**（纯数学，kdxbase）⟹ `just test` 毫秒级可验；
//  · 返回空表 = 输入非法（cell 不整除、count = 0、或 **A_tot = 0**）。最后一种不是错误，
//    是 §5d env 形态表点名的"纯黑夜景：CDF 无定义"，**调用方必须显式跳过天空项**，
//    不许拿空表当"全黑"参与累加（那会把"没算"与"算出来是 0"混成一件事）。

/**
 * 天空方向的一条采样：射线方向 + 该方向**已加权**的辐射亮度贡献。
 */
export struct SkySample {
	glm::vec3 dir{};      ///< 单位方向（GT 的射线方向；与 projectRadianceSH9 同一空间）
	glm::vec3 contrib{};  ///< L/(R·pdf)。射线 miss（天空可见）时乘 Y_l(dir) 累加；
	                      ///< 射线命中几何时该项**作废**（天空被挡），不许直接累加。
};

/**
 * 天空方向的确定性分层逆 CDF 采样（GT 一期机制）。口径、估计量与不变量见本节头注释。
 * @param src decodeHdr 产物（linear float RGB，与 projectRadianceSH9 同一入参形态）
 * @param count 采样条数 R（每条探针共用同一组方向 ⟹ 这是"每探针射线数"）
 * @return R 条采样（顺序 = 分层序 i=0..R−1，确定性）；输入非法或 A_tot=0 → 空表（见头注释射程）
 */
export inline std::vector<SkySample> skyStratifiedSamples(const DecodedImageF& src, uint32_t count) {
	if (count == 0 || src.width == 0 || src.height == 0)
		return {};
	const float kPi = 3.14159265358979323846f;
	const size_t npx = static_cast<size_t>(src.width) * src.height;
	const float W = static_cast<float>(src.width);
	const float H = static_cast<float>(src.height);
	const float dOmega0 = (2.0f * kPi / W) * (kPi / H);  // 每 texel 立体角标称（θ 向 sin 另乘）

	// 🔴 **CDF 建在像素级**（不是分箱）：pdf ∝ 逐像素亮度 ⟹ 每条样本的贡献退化成
	// A_tot/R（灰度 env 逐通道都如此），亮度分布对 c0 **零贡献**。这与"分箱 + 格内随机
	// 定位"是两件事：分箱版在"格内只有一个亮像素"时只剩 ~R/格面积 条样本分辨它，
	// 实测太阳型尖峰 c0 偏 15.1%；像素版对同一张图 c0 精确（本文件同批实测）。
	// 代价 = 一条 W·H 的 float 前缀和（4K env = 34 MB，建一次），换掉的是整类分箱误差。
	std::vector<float> wpx(npx, 0.0f);
	std::vector<float> vol(npx, 0.0f);  // 逐像素立体角（dΩ 只与行有关，但要按像素取用）
	float tot = 0.0f;
	for (uint32_t y = 0; y < src.height; ++y) {
		const float lat = (0.5f - (static_cast<float>(y) + 0.5f) / H) * kPi;
		const float dOmega = std::cos(lat) * dOmega0;  // cos(lat) ≡ sin(v·π)
		for (uint32_t x = 0; x < src.width; ++x) {
			const size_t k = static_cast<size_t>(y) * src.width + x;
			const size_t o = k * 3;
			// 亮度 = 三通道**下界钳**后的算术平均（上界那个 60000 属于 packHalf2x16，不在本路径）
			const float lum = (std::max(0.0f, src.rgb[o]) + std::max(0.0f, src.rgb[o + 1]) +
				std::max(0.0f, src.rgb[o + 2])) / 3.0f;
			wpx[k] = lum * dOmega;
			vol[k] = dOmega;
			tot += wpx[k];
		}
	}
	if (!(tot > 0.0f))
		return {};  // A_tot = 0：纯黑夜景，CDF 无定义（调用方显式跳过天空项）

	// 前缀和 CDF（末项钉 1：浮点累加的末尾误差不该让 u<1 落到表外）
	std::vector<float> cdf(npx, 0.0f);
	{
		float acc = 0.0f;
		for (size_t k = 0; k < npx; ++k) {
			acc += wpx[k];
			cdf[k] = acc / tot;
		}
		cdf.back() = 1.0f;
	}

	std::vector<SkySample> out;
	out.reserve(count);
	for (uint32_t i = 0; i < count; ++i) {
		// 分层取中心：R 条样本各占 CDF 的一个等长区间 ⟹ 亮度维上是**确定性的分层**，
		// 不是随机抽样。没有随机数 ⟹ 重放逐位可复现（§5d 对紧累加判据的承诺）。
		const float u = (static_cast<float>(i) + 0.5f) / static_cast<float>(count);
		const auto it = std::upper_bound(cdf.begin(), cdf.end(), u);
		const size_t k = std::min(static_cast<size_t>(it - cdf.begin()), npx - 1);
		if (!(wpx[k] > 0.0f) || !(vol[k] > 0.0f))
			continue;  // 零权重像素概率为 0，采不到；兜底（真出现说明 CDF 与 wpx 漂了）

		uint32_t x = 0;
		uint32_t y = 0;
		{
			const size_t py = k / src.width;
			x = static_cast<uint32_t>(k - py * src.width);
			y = static_cast<uint32_t>(py);
		}
		const double uu = (static_cast<double>(x) + 0.5) / static_cast<double>(src.width);
		const double vv = (static_cast<double>(y) + 0.5) / static_cast<double>(src.height);
		const double lat = (0.5 - vv) * static_cast<double>(kPi);
		const double cl = std::cos(lat);
		const double lon = uu * 2.0 * static_cast<double>(kPi) - static_cast<double>(kPi);
		const glm::vec3 dir{static_cast<float>(cl * std::sin(lon)), static_cast<float>(std::sin(lat)),
			static_cast<float>(-cl * std::cos(lon))};

		const size_t o = k * 3;
		const glm::vec3 radiance{std::max(0.0f, src.rgb[o]), std::max(0.0f, src.rgb[o + 1]),
			std::max(0.0f, src.rgb[o + 2])};
		// contrib = L·A_tot/(R·ΣL/3)（pdf = wpx_k/A_tot，推导见本节头注释）
		const float lum = (radiance.x + radiance.y + radiance.z) / 3.0f;
		const float scale = tot / (static_cast<float>(count) * lum);
		out.push_back(SkySample{dir, radiance * scale});
	}
	return out;
}

/**
 * 采样表 → SH9 radiance 投影（估计量的**累加步**，与 `skyStratifiedSamples` 配对使用）。
 *
 * `c_l = (1/R)·Σ_i L(ω_i)/pdf(ω_i)·Y_l(ω_i)`；`SkySample::contrib` 已经把 `1/(R·pdf)` 折进去
 * （见采样器的估计量推导），所以这里只做 `c_l += contrib·Y_l(dir)`。
 *
 * 🔴 **它是 GT 自证与 GPU 侧的唯一对照口径**：GPU 全 miss 通路的输出必须逐格等于本函数对
 * 同一张采样表的累加（差异只允许是浮点求和/驱动数学的舍入级）。自证若拿另一份"看起来一样"
 * 的累加来比，比的就不是"GPU 有没有算对"，而是"两份实现是否碰巧同错"。
 *
 * @param samples `skyStratifiedSamples` 的产物（顺序无关，但两侧必须同一张表）
 * @return 9 × vec3 系数（与 `projectRadianceSH9` 的 9 × vec4 前三分量同义：radiance 投影）
 */
export inline std::array<glm::vec3, 9> skySamplesToSH9(const std::vector<SkySample>& samples) {
	std::array<glm::vec3, 9> acc{};
	for (const auto& s : samples) {
		const std::array<float, 9> y = shBasis(s.dir);
		for (int l = 0; l < 9; ++l)
			acc[l] += s.contrib * y[l];
	}
	return acc;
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
// `kdx/shaders/scene.slang::irradianceSH(n)` 的余弦卷积是**逐带对角**的——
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

}  // namespace Knodax
