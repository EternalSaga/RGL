module;
#include <glm/glm.hpp>  // glm::dvec3 / vec3（像素坐标的 double 域减法与法线解码）
export module rt_gt_pixel_math;

/**
 * rt_gt_pixel_math —— GT 逐像素 direct 里**不碰设备**的那一段。
 *
 * ## 为什么单独一个模块（可测逻辑必须住进库，AGENTS「引擎四库分层」）
 * 输入是 `/readback` 落下的原始字节（`gbuffer_position` = rgba32_sfloat、`gbuffer_normal` =
 * rg16_snorm oct 编码），输出是 `RtGtPixel::run` 吃的 GPU 记录。中间三件事全是纯算术，
 * 却每一件错了都会**静默出数**：
 *  · 位置：`render-relative + RenderOrigin − rtOrigin` 必须在 **double 域**做完最后一步才收窄
 *    （与 `coordinate_rebase::toRelative` 同一条纪律）；提前在 float 里做 = 大数进 float32。
 *  · 法线：oct 解码必须与 `deferred_geometry.frag` / `scene.slang::octDecode` 同式自反；
 *    符号乘子写反时法线在赤道带翻转，而画面"看起来还有明暗"。
 *  · 落盘头：工具侧按 magic/字段读，头写错 = 工具读到错位 payload。
 * 这些都能在 `just test` 里毫秒级钉住（判据 = `tests/test_rt_gt_pixel.cppm`）。
 *
 * ## 射程
 * 只做字节 → 纯数据；不碰 GPU、不碰配置、不写文件（写盘仍在 `rt_gt_pixel.cppm`）。
 */

import kdxstd;
import vkerror;
import coordinate_rebase;                 // toRelative：全仓唯一「绝对 → 相对」减法
import rt_gt_sky_types_generated;         // RtGtSkyProbe / RtGtDirection / RtGtPixelDirect / RtGtPixelDirectRgba

namespace Knodax {

/** 一次逐像素 direct 的 CPU 输入（像素主序；位置已在 RT 原点空间）。 */
export struct GtPixelInput {
	std::vector<RtGtSkyProbe> positions;  ///< 像素位置（RT 原点空间，float 已收窄）
	std::vector<RtGtDirection> normals;   ///< 像素世界单位法线（纯旋转，无机位平移）
	uint32_t width = 0;                   ///< 像素宽
	uint32_t height = 0;                  ///< 像素高
	float tMax = 0.0f;                    ///< 射线远界（= Camera::farPlane）
};

/** 逐像素 direct 的输出读数（写进日志；不放回包含非有限/负值，判据据此出声）。 */
export struct GtPixelStats {
	uint32_t pixels = 0;       ///< 参与统计的像素数
	uint32_t nonFinite = 0;    ///< 任一分量 NaN/Inf 的像素数
	uint32_t negative = 0;     ///< 任一分量 < 0 的像素数（辐照度物理上非负）
	double minLuminance = 0.0; ///< 三通道均值亮度的最小值
	double meanLuminance = 0.0;
	double maxLuminance = 0.0;
	double elapsedMs = 0.0;    ///< 由调用方填（本模块只出数，不读时钟）
	std::string file;          ///< 落盘的绝对路径（由调用方填；空 = 没落盘）
};

/**
 * octahedral 解码（与 `scene.slang::octDecode` 逐式一致）。
 *
 * 输入是 RG16_SNORM 归一化后的 `[-1,1]` 两分量；输出单位向量。符号乘子取
 * `select(n.xy >= 0.0, 1.0, -1.0)` 的 C++ 等价形——**先取原 n 的符号，再按 n.yx 算幅值**，
 * 交换这两步会在赤道带产生 180° 翻转（`deferred_geometry.frag` 的 2026-09-15 勘误同一条）。
 * @param ex 编码 x 分量（`int16 / 32767`）
 * @param ey 编码 y 分量
 * @return 单位法线；退化输入（全零）返回 z=1 的合法法线
 */
export inline glm::vec3 decodeGtOctNormal(float ex, float ey) {
	glm::vec3 n{ex, ey, 1.0f - std::abs(ex) - std::abs(ey)};
	if (n.z < 0.0f) {
		const float ox = n.x;
		const float oy = n.y;
		n.x = (1.0f - std::abs(oy)) * (ox >= 0.0f ? 1.0f : -1.0f);
		n.y = (1.0f - std::abs(ox)) * (oy >= 0.0f ? 1.0f : -1.0f);
	}
	const float len = glm::length(n);
	return len > 0.0f ? n / len : glm::vec3{0.0f, 0.0f, 1.0f};
}

namespace detail {

/** 从字节流读一个小端标量（容器与 payload 都是宿主 ABI，与 raw_image 同惯例）。 */
template <typename T>
T readScalar(std::span<const uint8_t> bytes, size_t offset) {
	T out{};
	std::memcpy(&out, bytes.data() + offset, sizeof(T));
	return out;
}

}  // namespace detail

/**
 * `/readback` 的两份 payload → GPU 记录（像素主序）。
 *
 * 位置口径：`gbuffer_position` 是**渲染相对**空间（见 `raw_image.cppm` 头注），本函数把
 * `position + renderOrigin` 当作绝对层 double，再用 `toRelative(absolute, rtOrigin)` 减 RT 原点
 * ——减法只在 double 域发生一次，收窄发生在其后。法线是方向量，**不减原点**（平移不改变方向）。
 *
 * @param positionPayload `gbuffer_position` 的 payload（去 64B 容器头）
 * @param normalPayload `gbuffer_normal` 的 payload（去 64B 容器头）
 * @param width / height 像素尺寸（来自容器头）
 * @param renderOrigin 本帧渲染原点（绝对层，`RenderOrigin::position`）
 * @param rtOrigin GT 的 RT 原点（绝对层，`RtAssembly::rtOrigin()`）
 * @param tMax 射线远界（原样带进输入）
 * @return 像素输入；Error = 尺寸/字节数不符（"读错了"必须出声，不许截断）
 */
export std::expected<GtPixelInput, Error> decodeGtPixelInput(
	std::span<const uint8_t> positionPayload, std::span<const uint8_t> normalPayload,
	uint32_t width, uint32_t height, const glm::dvec3& renderOrigin, const glm::dvec3& rtOrigin,
	float tMax) {
	if (width == 0u || height == 0u)
		return std::unexpected(Error{ErrorCode::Unknown,
			"rtgt pixel: 像素尺寸为 0——/readback 的容器头坏了或没落盘"});
	const uint64_t pixels = static_cast<uint64_t>(width) * height;
	const uint64_t expectedPosition = pixels * 16u;  // rgba32_sfloat
	const uint64_t expectedNormal = pixels * 4u;     // rg16_snorm
	if (positionPayload.size() != expectedPosition)
		return std::unexpected(Error{ErrorCode::Unknown,
			"rtgt pixel: gbuffer_position payload 字节数不符（应为 width*height*16）"});
	if (normalPayload.size() != expectedNormal)
		return std::unexpected(Error{ErrorCode::Unknown,
			"rtgt pixel: gbuffer_normal payload 字节数不符（应为 width*height*4）"});
	if (!std::isfinite(renderOrigin.x) || !std::isfinite(renderOrigin.y) ||
		!std::isfinite(renderOrigin.z) || !std::isfinite(rtOrigin.x) ||
		!std::isfinite(rtOrigin.y) || !std::isfinite(rtOrigin.z))
		return std::unexpected(Error{ErrorCode::Unknown,
			"rtgt pixel: 原点含非有限分量——坐标换算不可信"});

	GtPixelInput out;
	out.positions.resize(static_cast<size_t>(pixels));
	out.normals.resize(static_cast<size_t>(pixels));
	out.width = width;
	out.height = height;
	out.tMax = tMax;
	for (uint64_t i = 0; i < pixels; ++i) {
		const size_t pOff = static_cast<size_t>(i) * 16u;
		const float px = detail::readScalar<float>(positionPayload, pOff + 0);
		const float py = detail::readScalar<float>(positionPayload, pOff + 4);
		const float pz = detail::readScalar<float>(positionPayload, pOff + 8);
		// 绝对层：渲染相对 + 渲染原点（double 域相加），再减 RT 原点（toRelative 内一次减法）。
		const glm::dvec3 absolute{static_cast<double>(px) + renderOrigin.x,
			static_cast<double>(py) + renderOrigin.y, static_cast<double>(pz) + renderOrigin.z};
		const glm::vec3 rel = toRelative(absolute, rtOrigin);
		out.positions[static_cast<size_t>(i)] = RtGtSkyProbe{.x = rel.x, .y = rel.y, .z = rel.z};

		const size_t nOff = static_cast<size_t>(i) * 4u;
		const int16_t nx = detail::readScalar<int16_t>(normalPayload, nOff + 0);
		const int16_t ny = detail::readScalar<int16_t>(normalPayload, nOff + 2);
		const glm::vec3 n = decodeGtOctNormal(static_cast<float>(nx) / 32767.0f,
			static_cast<float>(ny) / 32767.0f);
		out.normals[static_cast<size_t>(i)] = RtGtDirection{.x = n.x, .y = n.y, .z = n.z};
	}
	return out;
}

/** 一枚像素的三通道均值亮度（只作统计口径，不参与任何物理定义）。 */
export inline double gtPixelLuminance(const RtGtPixelDirect& p) {
	return (static_cast<double>(p.r) + static_cast<double>(p.g) + static_cast<double>(p.b)) / 3.0;
}

/**
 * GPU out（16B `RtGtPixelDirectRgba`）→ 落盘 payload（12B `RtGtPixelDirect`）的**读回边界收窄**。
 *
 * 存在的理由 = 两份布局各自服务两个消费者（契约 → rt_gt_sky.slang）：GPU buffer 必须 16B/像素
 * 才拷得进 RGBA32F 屏幕纹理（`vkCmdCopyBufferToImage` 按块大小紧排），而
 * `rt_gt_pixel_direct.bin` 是 3 float/像素（工具/A-B 已消费的落盘契约，不许动）。逐分量**原值
 * 拷贝**（无舍入、无色彩变换），第 4 分量（恒 0）丢弃——失效形态只有"拷错分量/拷漏像素"，
 * 判据 = tests/test_rt_gt_pixel.cppm（逐像素 r/g/b 保真 + 长度 + 空输入反向）。
 * @param rgba 读回的输出（像素主序）
 * @return 落盘记录（同序同长；空输入 → 空输出）
 */
export inline std::vector<RtGtPixelDirect> narrowGtPixelDirect(
	std::span<const RtGtPixelDirectRgba> rgba) {
	std::vector<RtGtPixelDirect> out(rgba.size());
	for (size_t i = 0; i < rgba.size(); ++i)
		out[i] = RtGtPixelDirect{.r = rgba[i].r, .g = rgba[i].g, .b = rgba[i].b};
	return out;
}

/**
 * 逐像素输出的健康读数：非有限 / 负值计数与亮度 min/mean/max。
 *
 * 判据口径：辐照度 **必须有限且非负**；这两个计数 > 0 一定不是浮点噪声（求交/权重/归一化
 * 某处符号错）。`pixels == 0` 表示"没测"，不是"全绿"。
 * @param pixels 读回的输出数组
 * @return 统计（长度 0 时保持全零）
 */
export inline GtPixelStats analyzeGtPixelDirect(std::span<const RtGtPixelDirect> pixels) {
	GtPixelStats s;
	if (pixels.empty())
		return s;
	s.pixels = static_cast<uint32_t>(pixels.size());
	double sum = 0.0;
	s.minLuminance = s.maxLuminance = gtPixelLuminance(pixels[0]);
	for (const auto& p : pixels) {
		if (!std::isfinite(p.r) || !std::isfinite(p.g) || !std::isfinite(p.b))
			++s.nonFinite;
		if (p.r < 0.0f || p.g < 0.0f || p.b < 0.0f)
			++s.negative;
		const double lum = gtPixelLuminance(p);
		sum += lum;
		s.minLuminance = std::min(s.minLuminance, lum);
		s.maxLuminance = std::max(s.maxLuminance, lum);
	}
	s.meanLuminance = sum / static_cast<double>(pixels.size());
	return s;
}

/** 落盘 magic（8 字节，含末尾 NUL；消费方按前 7 字符 "KDXGTD1" 比较）。 */
export inline constexpr std::array<char, 8> kGtPixelFileMagic{
	'K', 'D', 'X', 'G', 'T', 'D', '1', '\0'};

/** 落盘格式版本（改字段/语义时 +1，消费方按它决定怎么读）。 */
export inline constexpr uint32_t kGtPixelFileVersion = 1u;

/**
 * `rt_gt_pixel_direct.bin` 的头（32B，小端、宿主 ABI）。
 *
 * 布局：
 * ```
 *  0  char[8]  magic        = "KDXGTD1\0"
 *  8  u32      version      = 1
 * 12  u32      width
 * 16  u32      height
 * 20  u32      pixelCount   (= width*height)
 * 24  u64      payloadBytes (= pixelCount*12)
 * 32  payload：pixelCount × RtGtPixelDirect（3×float，像素主序、top-down）
 * ```
 */
export struct GtPixelFileHeader {
	char magic[8];        ///< kGtPixelFileMagic
	uint32_t version;     ///< kGtPixelFileVersion
	uint32_t width;       ///< 像素宽
	uint32_t height;      ///< 像素高
	uint32_t pixelCount;  ///< = width*height
	uint64_t payloadBytes; ///< = pixelCount*sizeof(RtGtPixelDirect)
};
static_assert(sizeof(GtPixelFileHeader) == 32,
	"rt_gt_pixel_direct.bin 的头必须恰好 32 字节（工具侧按它读）");

/**
 * 组装 `rt_gt_pixel_direct.bin` 的完整字节（头 + payload）。
 * @param pixels 逐像素输出（像素主序）
 * @param width / height 像素尺寸
 * @return 完整文件字节；长度与 width*height 不符 → 空表（调用方当失败，不许静默截断）
 */
export inline std::vector<std::byte> encodeGtPixelFile(std::span<const RtGtPixelDirect> pixels,
	uint32_t width, uint32_t height) {
	const uint64_t expected = static_cast<uint64_t>(width) * height;
	if (width == 0u || height == 0u || pixels.size() != expected)
		return {};
	GtPixelFileHeader header{};
	std::memcpy(header.magic, kGtPixelFileMagic.data(), kGtPixelFileMagic.size());
	header.version = kGtPixelFileVersion;
	header.width = width;
	header.height = height;
	header.pixelCount = static_cast<uint32_t>(pixels.size());
	header.payloadBytes = static_cast<uint64_t>(pixels.size() * sizeof(RtGtPixelDirect));
	std::vector<std::byte> out(sizeof(GtPixelFileHeader) + header.payloadBytes);
	std::memcpy(out.data(), &header, sizeof(header));
	std::memcpy(out.data() + sizeof(header), pixels.data(), header.payloadBytes);
	return out;
}

}  // namespace Knodax
