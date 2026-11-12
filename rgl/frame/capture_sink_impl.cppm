module;
#include <filesystem>
#include <chrono>
#include <fmt/format.h>
#include <nlohmann/json.hpp>  // manifest.json（第三方头，不受 GMF STL 白名单约束）
module capture_sink:capture;

import capture_sink;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import rlstd;
import image_codec;  // PNG 写盘（替代旧 stb_image_write）
import rlvk;
import rllogger;
import vkerror;
import vk_renderer;
import raw_image;  // 原始回读容器 encode + 头字段回读（bpp 进 manifest）

namespace RGL {

namespace {

/** uint32 位模式 → float（免 std::bit_cast，memcpy 走 rlstd 导出面）。 */
float u32ToFloat(uint32_t b) {
	float f;
	std::memcpy(&f, &b, sizeof(f));
	return f;
}

/**
 * IEEE binary16 → float（HDR 后缓冲 R16G16B16A16_SFLOAT 回读转换）。
 * denorm（exp=0）走规格化移位；exp=31 透传 ±Inf/NaN（frac 原样搬入尾数）。
 * @param h 16 位半精度位模式（调用端按小端拼合）
 * @return 对应单精度值
 */
float halfToFloat(uint16_t h) {
	const uint32_t sign = static_cast<uint32_t>(h & 0x8000u) << 16;
	int32_t exp = (h >> 10) & 0x1F;
	uint32_t frac = h & 0x3FFu;
	if (exp == 0) {
		if (frac == 0)
			return u32ToFloat(sign);
		exp = 127 - 15 + 1;  // denorm → 规格化
		while ((frac & 0x400u) == 0) {
			frac <<= 1;
			--exp;
		}
		frac &= 0x3FFu;
		return u32ToFloat(sign | (static_cast<uint32_t>(exp) << 23) | (frac << 13));
	}
	if (exp == 31)
		return u32ToFloat(sign | 0x7F800000u | (frac << 13));
	exp = exp - 15 + 127;
	return u32ToFloat(sign | (static_cast<uint32_t>(exp) << 23) | (frac << 13));
}

/**
 * 线性 [0,1] → sRGB 字节（PNG 惯例存 sRGB 编码值；HDR/线性 UNORM 后缓冲需要编码）。
 * 标准 sRGB 传输函数（0.0031308 分段阈值），先 clamp 再四舍五入取整。
 * @param v 线性值（可越界，clamp 到 [0,1]）
 * @return sRGB 编码字节
 */
uint8_t toSrgb(float v) {
	v = std::clamp(v, 0.0f, 1.0f);
	const float s = v <= 0.0031308f ? v * 12.92f
	                                : 1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f;
	return static_cast<uint8_t>(s * 255.0f + 0.5f);
}

/** 诊断直出（GB float 通道：clamp 线性映射，不做 gamma——数据观察优先语义直观）。 */
uint8_t raw8(float v) {
	return static_cast<uint8_t>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f);
}

/** B8G8R8A8_SRGB → RGBA8：BGRA 字节序、值已 sRGB 编码，仅换 B/R 通道。 */
void convBgraSrgb(const uint8_t* src, uint8_t* out, size_t px) {
	for (size_t i = 0; i < px; ++i) {
		out[i * 4 + 0] = src[i * 4 + 2];
		out[i * 4 + 1] = src[i * 4 + 1];
		out[i * 4 + 2] = src[i * 4 + 0];
	}
}

/** B8G8R8A8_UNORM → RGBA8：换 B/R 通道 + gamma（线性 UNORM 后缓冲需编码）。 */
void convBgraUnorm(const uint8_t* src, uint8_t* out, size_t px) {
	for (size_t i = 0; i < px; ++i) {
		out[i * 4 + 0] = toSrgb(src[i * 4 + 2] / 255.0f);
		out[i * 4 + 1] = toSrgb(src[i * 4 + 1] / 255.0f);
		out[i * 4 + 2] = toSrgb(src[i * 4 + 0] / 255.0f);
	}
}

/** RGBA8_UNORM → RGBA8：逐通道 gamma；gbufRaw 诊断直出 = 原字节（无 gamma）。 */
void convRgbaUnorm(const uint8_t* src, uint8_t* out, size_t px, bool gbufRaw) {
	for (size_t i = 0; i < px; ++i) {
		for (int c = 0; c < 3; ++c) {
			const float v = src[i * 4 + c] / 255.0f;
			out[i * 4 + c] = gbufRaw ? static_cast<uint8_t>(src[i * 4 + c]) : toSrgb(v);
		}
	}
}

/** A2B10G10R10_UNORM_PACK32 → RGBA8：拆 10bit 通道归一（/1023）+ gamma。 */
void convA2B10G10R10(const uint8_t* src, uint8_t* out, size_t px) {
	for (size_t i = 0; i < px; ++i) {
		uint32_t p;
		std::memcpy(&p, src + i * 4, 4);
		out[i * 4 + 0] = toSrgb(static_cast<float>(p & 0x3FFu) / 1023.0f);
		out[i * 4 + 1] = toSrgb(static_cast<float>((p >> 10) & 0x3FFu) / 1023.0f);
		out[i * 4 + 2] = toSrgb(static_cast<float>((p >> 20) & 0x3FFu) / 1023.0f);
	}
}

/** R16G16B16A16_SFLOAT（HDR）→ RGBA8：half→float，gbufRaw 直出 raw8 / 否则 sRGB。
 * alpha = **raw8 直出**（数据不是颜色，与 convR32Uint/convR8Unorm 同纪律）：交付路径
 * alpha 恒 1.0 → 255 = 与旧行为（out 预填 255）逐字节相同，PNG 哈希不受影响；
 * taa_out 的拒收诊断码（`taa.diag_reject`）住在 alpha，raw 直出才可精确解码。 */
void convRgba16Half(const uint8_t* src, uint8_t* out, size_t px, bool gbufRaw) {
	for (size_t i = 0; i < px; ++i) {
		for (int c = 0; c < 3; ++c) {
			const float v = halfToFloat(
				static_cast<uint16_t>(src[i * 8 + c * 2] | (src[i * 8 + c * 2 + 1] << 8)));
			out[i * 4 + c] = gbufRaw ? raw8(v) : toSrgb(v);
		}
		out[i * 4 + 3] = raw8(halfToFloat(static_cast<uint16_t>(
			src[i * 8 + 6] | (src[i * 8 + 7] << 8))));
	}
}

/** R16G16_SNORM（GB normal）→ RGBA8：oct 编码 (x,y)∈[-1,1] → 中点 0.5 展开。 */
void convRg16Snorm(const uint8_t* src, uint8_t* out, size_t px) {
	for (size_t i = 0; i < px; ++i) {
		const auto x = static_cast<int16_t>(src[i * 4] | (src[i * 4 + 1] << 8));
		const auto y = static_cast<int16_t>(src[i * 4 + 2] | (src[i * 4 + 3] << 8));
		out[i * 4 + 0] = raw8(static_cast<float>(x) / 32767.0f * 0.5f + 0.5f);
		out[i * 4 + 1] = raw8(static_cast<float>(y) / 32767.0f * 0.5f + 0.5f);
	}
}

/** R32G32B32A32_SFLOAT（GB position）→ RGBA8：世界坐标 clamp 显示。 */
void convRgba32Sfloat(const uint8_t* src, uint8_t* out, size_t px) {
	for (size_t i = 0; i < px; ++i) {
		for (int c = 0; c < 3; ++c) {
			float v;
			std::memcpy(&v, src + i * 16 + c * 4, 4);
			out[i * 4 + c] = raw8(v);
		}
	}
}

/**
 * R8_UNORM（ao 附件，Phase 11 批 11.4）→ RGBA8：单通道灰度**原字节**展开到 RGB，A 恒 255。
 *
 * 与颜色格式的根本差别：AO 是**数据不是颜色**——它已是 [0,1] 线性遮蔽量，没有 sRGB 编码
 * 可解（过 `toSrgb` 会把 128 变成 188，读回再解一次又添取整误差），故一律 raw 直出。
 * 观测方（tools/imgqa）要问“这个像素的 AO 字节是多少”，且判据要能分辨 12 样本螺旋的
 * **离散台阶**（相邻台阶只差几个 LSB）⟹ 转换必须逐字节可逆。与 convR32Uint 同理：
 * **数据格式一律 raw，不走 gamma**。
 */
void convR8Unorm(const uint8_t* src, uint8_t* out, size_t px) {
	for (size_t i = 0; i < px; ++i) {
		const uint8_t v = src[i];  // r8_unorm = 1 字节/像素
		out[i * 4 + 0] = v;
		out[i * 4 + 1] = v;
		out[i * 4 + 2] = v;
	}
}

/**
 * R32_UINT（object_id，Phase 12 批 12.2）→ RGBA8：raw u32 像素 id **无损**编进
 * RGB24（小端字节序直接取前 3 字节，alpha 恒 255），不做 gamma / clamp。
 *
 * 为什么要有这个编码而不是让 QA 直接读裸 u32：回读产物唯一的落盘出口是 PNG
 * （`writeCapturePng`），而 QA 层拿到图后要能**逐像素精确解码** id——"这个 primitive
 * 覆盖了多少像素"是图像断言的锚点，容不得有损。
 *
 * **24 位上限**：id ≥ 2²⁴ 会静默回绕（高位丢弃）。当前图最大 objectIndex 来自
 * 场景 primitive 数（bistro 1591），离 1677 万极远；但若将来出现百万级 primitive 的
 * 场景，这条编码就不再有效——届时改走多图分片或 16bit 双图，不要在这里加"截断"分支。
 */
void convR32Uint(const uint8_t* src, uint8_t* out, size_t px) {
	for (size_t i = 0; i < px; ++i)
		std::memcpy(out + i * 4, src + i * 4, 3);  // R=id[7:0] G=[15:8] B=[23:16]
}

/**
 * 回读原格式 → RGBA8（行紧凑 stride 4；alpha 恒 255，输出初值即 255 白）。
 * gbufRaw = G-buffer 直读（RPC `/shot {"gbuf":N}`，无 gamma）。覆盖 = swapchain 候选格式
 *（sdl3window selectFormat）+ G-buffer 词表 4 格式（albedo/metalRough 与
 * srgb/unorm 用例共用，normal rg16_snorm / position rgba32_sfloat 专用用例）+
 * object_id 的 r32_uint（批 12.2 QA 锚点源；**与 gbufRaw 无关**——id 是编码不是颜色，
 * 既不过 gamma 也不 clamp，见 convR32Uint）+ ao 附件的 r8_unorm（批 11.4 数据面，
 * 同样 raw 直出，见 convR8Unorm）；
 * 表外 = 返回空（调用方报错，不静默出图）。逐格式转换见上方 conv* 辅助。
 * @param cap 本帧捕获产物（width/height/format/pixels 原格式行紧凑）
 * @param gbufRaw true = G-buffer 直读通道（线性 clamp，不做 sRGB 编码）
 * @return RGBA8 字节序列（w×h×4）；空 = 该格式无转换规则
 */
std::vector<uint8_t> toRgba8(const Renderer::FrameCapture& cap, bool gbufRaw) {
	const size_t px = static_cast<size_t>(cap.width) * cap.height;
	std::vector<uint8_t> out(px * 4, 255);
	const uint8_t* src = cap.pixels.data();
	switch (cap.format) {
		case vk::Format::eB8G8R8A8Srgb:  // BGRA 字节序，值已 sRGB 编码：仅换通道
			convBgraSrgb(src, out.data(), px);
			return out;
		case vk::Format::eB8G8R8A8Unorm:  // BGRA 线性：换通道 + gamma
			convBgraUnorm(src, out.data(), px);
			return out;
		case vk::Format::eR8G8B8A8Srgb:  // 已 sRGB 编码且通道序一致：原样拷贝
			std::memcpy(out.data(), src, px * 4);
			return out;
		case vk::Format::eR8G8B8A8Unorm:
			convRgbaUnorm(src, out.data(), px, gbufRaw);
			return out;
		case vk::Format::eA2B10G10R10UnormPack32:
			convA2B10G10R10(src, out.data(), px);
			return out;
		case vk::Format::eR16G16B16A16Sfloat:  // HDR：half→float，clamp（旧 UNORM RT 同近似）
			convRgba16Half(src, out.data(), px, gbufRaw);
			return out;
		case vk::Format::eR16G16Snorm:  // GB normal：oct 编码 (x,y)∈[-1,1] → 中点 0.5 展开
			convRg16Snorm(src, out.data(), px);
			return out;
		case vk::Format::eR32G32B32A32Sfloat:  // GB position：世界坐标 clamp 显示
			convRgba32Sfloat(src, out.data(), px);
			return out;
		case vk::Format::eR32Uint:  // object_id（批 12.2 QA 锚点源）：raw id 无损编进 RGB24
			convR32Uint(src, out.data(), px);
			return out;
		case vk::Format::eR8Unorm:  // ao 附件（批 11.4）：数据非颜色，raw 灰度展开（见 convR8Unorm）
			convR8Unorm(src, out.data(), px);
			return out;
		default:
			return {};
	}
}

}  // namespace

/** 实现流水（语义/契约见接口声明）：takeFrameCapture（无产物 = Error）→
 * toRgba8（gbufRaw 由 gbufChannel 判定）→ 路径解析（gbuffer_N.png / attach_<名>.png /
 * cfg.file / 时间戳名）→ create_directories + image_codec::writePng → 返回绝对路径。 */
/**
 * 建截图的输出目录，返回错误消息（空 = 成功或无需建）。
 *
 * 两个不显然的点：① 裸文件名（无目录段）时 `create_directories("")` 会置
 * `Invalid argument`，**必须跳过**——旧代码把 ec 整个吞掉所以从没暴露，一旦给 ec 加判据，
 * 「任何裸文件名的截图都失败」立刻发生（2026-10-19 实测，被实机对拍的回归锚抓到）。
 * ② ec 原先被接住又**丢掉**：写盘失败时日志只剩一个路径，读者无从区分目录建不了 / 没权限 /
 * 盘满。RPC 侧 500 的口径是「本通道不诊断，根因看引擎日志」⟹ 日志必须真的能诊断，否则那句
 * 话是空的（docs/archive/能力观测_plan.md §4 批 3）。
 * @param parent 目标文件的父目录（空 = 落在 CWD，不建）
 * @return 错误消息（空 = 成功）
 */
std::string ensureOutputDir(const std::filesystem::path& parent) {
	if (parent.empty())
		return {};
	std::error_code ec;
	std::filesystem::create_directories(parent, ec);
	return ec ? ec.message() : std::string{};
}

/**
 * 写盘失败时**观察得到的事实**：`writePng` 只回 bool（stb 包装），拿不到根因。
 * 「建了但 0 字节」与「根本没建」是两类故障（写失败 / 盘满 vs 路径不可写），分开报才有诊断价值。
 * 不猜 errno——它可能是更早某次调用留下的陈旧值，报出来是假精确。
 * @param path 目标文件
 * @return 一句观察结果
 */
std::string observeWriteFailure(const std::filesystem::path& path) {
	std::error_code ec;
	const auto sz = std::filesystem::file_size(path, ec);
	return ec ? fmt::format("文件未创建（{}）", ec.message())
	          : fmt::format("文件已创建但只有 {} 字节", sz);
}

/**
 * FrameCapture → RGBA8 → PNG 的**唯一**转换/写盘路径（`/shot` 与 `/readback` 共用）。
 *
 * 为什么必须共用：PNG 那一路是数据格式的有损面（AO 台阶 / 法线编码都被压成 8bit），
 * 原始 `.bin` 才是判据本体。两条通路若各写一份 toRgba8 调用顺序，任何一处改动都会让
 * 「人眼图」与「字节图」描述不同的帧内容，而两者本应来自同一个 FrameCapture。
 * @param cap 捕获产物（原格式行紧凑）
 * @param relPath 目标 PNG 路径（相对或绝对）
 * @param gbufRaw true = G-buffer 直读（无 gamma）
 * @return 成功或错误（消息含路径）
 */
std::expected<void, Error> writeCaptureImage(const Renderer::FrameCapture& cap,
	const std::filesystem::path& relPath, bool gbufRaw) {
	auto logger = RLLogger::getInstance();
	auto rgba = toRgba8(cap, gbufRaw);
	if (rgba.empty()) {
		if (logger)
			logger->error("capture_sink: 回读格式 {} 无转换规则", static_cast<int>(cap.format));
		return std::unexpected(Error{ErrorCode::Unknown,
			fmt::format("capture_sink: unsupported capture format {}",
				static_cast<int>(cap.format))});
	}
	if (auto why = ensureOutputDir(relPath.parent_path()); !why.empty()) {
		if (logger)
			logger->error("capture_sink: 建输出目录失败 {} —— {}", relPath.parent_path().string(), why);
		return std::unexpected(Error{ErrorCode::Unknown,
			fmt::format("capture_sink: cannot create output directory {}（根因见引擎日志 error 行）",
				relPath.parent_path().string())});
	}
	if (!writePng(relPath.string(), cap.width, cap.height, rgba.data())) {
		const auto observed = observeWriteFailure(relPath);
		if (logger)
			logger->error("capture_sink: writePng failed: {} —— {}", relPath.string(), observed);
		return std::unexpected(Error{ErrorCode::Unknown,
			fmt::format("capture_sink: failed to write PNG: {}（{}；根因见引擎日志 error 行）",
				relPath.string(), observed)});
	}
	return {};
}

std::expected<std::string, Error> writeCapturePng(RGL::Renderer& renderer, std::string_view file) {
	auto cap = renderer.takeFrameCapture();
	if (!cap)
		return std::unexpected(Error{ErrorCode::Unknown, "capture_sink: no frame capture pending"});
	const bool gbufRaw = cap->gbufChannel >= 0;
	std::filesystem::path relPath;
	if (gbufRaw)
		relPath = fmt::format("screenshots/gbuffer_{}.png", cap->gbufChannel);
	else if (!file.empty())
		relPath = file;  // 显式路径优先（RPC 永远给；命名附件的默认名只是兜底）
	else if (!cap->attachmentName.empty())
		// 具名附件（批 12.2 QA）：object_id 走这条。没给 file 的具名捕获才落到这里。
		relPath = fmt::format("screenshots/attach_{}.png", cap->attachmentName);
	else
		relPath = fmt::format("screenshots/capture_{}.png",
			std::chrono::duration_cast<std::chrono::seconds>(
				std::chrono::system_clock::now().time_since_epoch()).count());
	if (auto wrote = writeCaptureImage(*cap, relPath, gbufRaw); !wrote)
		return std::unexpected(wrote.error());
	return std::filesystem::absolute(relPath).string();
}

/** 把一个二进制缓冲写到磁盘（流状态检查；失败消息带观察结果与路径）。 */
std::expected<void, Error> writeBinaryFile(const std::filesystem::path& path,
	std::span<const uint8_t> bytes, std::string_view what) {
	std::ofstream out(path, std::ios::binary | std::ios::trunc);
	out.write(reinterpret_cast<const char*>(bytes.data()),
		static_cast<std::streamsize>(bytes.size()));
	if (!out) {
		const auto observed = observeWriteFailure(path);
		if (auto* logger = RLLogger::getInstance())
			logger->error("capture_sink: write {} failed: {} —— {}", what, path.string(), observed);
		return std::unexpected(Error{ErrorCode::Unknown,
			fmt::format("capture_sink: failed to write {}: {}（{}；根因见引擎日志 error 行）",
				what, path.string(), observed)});
	}
	return {};
}

/** 写一份 JSON 文本（同上检查流状态）。 */
std::expected<void, Error> writeJsonFile(const std::filesystem::path& path,
	const nlohmann::json& json, std::string_view what) {
	std::ofstream out(path, std::ios::trunc);
	out << json.dump(2);
	if (!out) {
		const auto observed = observeWriteFailure(path);
		if (auto* logger = RLLogger::getInstance())
			logger->error("capture_sink: write {} failed: {} —— {}", what, path.string(), observed);
		return std::unexpected(Error{ErrorCode::Unknown,
			fmt::format("capture_sink: failed to write {}: {}（{}；根因见引擎日志 error 行）",
				what, path.string(), observed)});
	}
	return {};
}

/**
 * 单附件落盘：`.bin`（容器编码）+ 同帧 `.png` + manifest 条目。
 * 把「格式名必填 → 编码 → 自解析拿元数据 → 两个文件」收在一处，是为让编排函数
 * （writeRawCapture）只剩顺序与 manifest 拼装——否则嵌套分支会越过认知复杂度红线，
 * 而红线本身不是目的：嵌套 5 层的错误处理最容易漏掉其中一条出口。
 */
std::expected<nlohmann::json, Error> writeOneRawAttachment(const Renderer::FrameCapture& cap,
	const std::filesystem::path& dir, std::string_view prefix, RawCaptureOutput& out) {
	if (cap.formatName.empty())
		return std::unexpected(Error{ErrorCode::Unknown,
			fmt::format("capture_sink: raw capture '{}' has no format name（不能猜格式）",
				cap.attachmentName)});
	std::vector<uint8_t> encoded;
	try {
		encoded = encodeRawImage(cap.width, cap.height, cap.formatName, cap.pixels);
	} catch (const std::invalid_argument& e) {
		return std::unexpected(Error{ErrorCode::Unknown,
			fmt::format("capture_sink: encodeRawImage('{}'): {}", cap.attachmentName, e.what())});
	}
	const auto parsed = parseRawImageHeader(encoded);
	if (!parsed)
		return std::unexpected(Error{ErrorCode::Unknown,
			fmt::format("capture_sink: encoded raw image '{}' failed self-parse", cap.attachmentName)});
	// /gt-direct 的输入缓存：在**已经拿到 payload** 的这一跳拷一份，避免消费方再回读磁盘
	// （理由见 RawCaptureOutput 字段注释）。位置/法线按 kRawReadbackAttachments 的固定顺序取。
	if (cap.attachmentName == kRawReadbackAttachments[1] ||
		cap.attachmentName == kRawReadbackAttachments[2]) {
		const auto* base = encoded.data() + kRawImageHeaderBytes;
		auto& dst = cap.attachmentName == kRawReadbackAttachments[1] ? out.positionPayload
		                                                           : out.normalPayload;
		dst.assign(base, base + parsed->payloadBytes);
		out.width = parsed->width;
		out.height = parsed->height;
	}
	const std::string stem = std::string(prefix) + cap.attachmentName;
	const std::filesystem::path binPath = dir / (stem + ".bin");
	const std::filesystem::path pngPath = dir / (stem + ".png");
	if (auto wrote = writeBinaryFile(binPath, encoded, "raw image"); !wrote)
		return std::unexpected(wrote.error());
	if (auto wrote = writeCaptureImage(cap, pngPath, false); !wrote)
		return std::unexpected(wrote.error());
	out.files.push_back(std::filesystem::absolute(binPath).string());
	out.pngs.push_back(std::filesystem::absolute(pngPath).string());
	return nlohmann::json{{"name", cap.attachmentName},
		{"file", binPath.filename().string()},
		{"png", pngPath.filename().string()},
		{"format", parsed->formatTag},
		{"width", parsed->width},
		{"height", parsed->height},
		{"bytesPerPixel", parsed->bytesPerPixel}};
}

std::expected<RawCaptureOutput, Error> writeRawCapture(RGL::Renderer& renderer,
	const RawCaptureMeta& meta) {
	auto captures = renderer.takeRawFrameCapture();
	if (!captures || captures->empty())
		return std::unexpected(Error{ErrorCode::Unknown, "capture_sink: no raw frame capture pending"});
	const std::filesystem::path dir = meta.dir;
	if (auto why = ensureOutputDir(dir); !why.empty()) {
		if (auto* logger = RLLogger::getInstance())
			logger->error("capture_sink: 建原始回读目录失败 {} —— {}", meta.dir, why);
		return std::unexpected(Error{ErrorCode::Unknown,
			fmt::format("capture_sink: cannot create output directory {}（根因见引擎日志 error 行）",
				meta.dir)});
	}
	RawCaptureOutput out;
	nlohmann::json attachments = nlohmann::json::array();
	for (const auto& cap : *captures) {
		auto entry = writeOneRawAttachment(cap, dir, meta.prefix, out);
		if (!entry)
			return std::unexpected(entry.error());
		attachments.push_back(std::move(*entry));
	}
	const std::filesystem::path manifestPath = dir / "manifest.json";
	const nlohmann::json manifest{
		{"version", 1},
		{"frame", meta.frame},
		{"renderOrigin", {meta.renderOrigin[0], meta.renderOrigin[1], meta.renderOrigin[2]}},
		{"camera", {{"position", {meta.cameraPosition[0], meta.cameraPosition[1],
				meta.cameraPosition[2]}},
			{"target", {meta.cameraTarget[0], meta.cameraTarget[1], meta.cameraTarget[2]}},
			{"fovDegrees", meta.cameraFovDegrees}}},
		{"attachments", std::move(attachments)}};
	if (auto wrote = writeJsonFile(manifestPath, manifest, "manifest.json"); !wrote)
		return std::unexpected(wrote.error());
	out.manifest = std::filesystem::absolute(manifestPath).string();
	return out;
}

}  // namespace RGL
