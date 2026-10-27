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

}  // namespace RGL
