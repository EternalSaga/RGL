export module capture_sink:pixel;

import kdxstd;
import kdxvk;         // vk::Format（映射档的输入就是「格式 + 行紧凑字节」这两件事）
import vk_renderer;  // Renderer::FrameCapture（回读产物的载体）

// 回读字节 → RGBA8 的**映射档**（`capture_sink` 的**接口分区**；主接口不 re-export ⟹ 外部模块
// import 不到，公开面一个名字都没多。形态逐字照 `rtgi_realtime:detail` /
// `render_graph:decorate_helpers`（已随 T2 删除）：原住 `:capture` 的匿名 namespace，两个兄弟分区都要用，
// 而匿名 namespace 跨不了分区）。
//
// ## 为什么这是一条缝（判据 = 职责边界，不是文件余量）
//
// 本分区只回答一个问题：「这枚附件的原字节，画成 8-bit 该是什么样」。输入输出全是内存里的值
// （格式 / 宽高 / 行紧凑字节 → RGBA8 + 一份统计），**不认识磁盘、不认识路径、不认识 manifest**。
// `:capture` 那一半反过来：建目录、拼文件名、编码容器、写 PNG、拼 manifest——它对「这个格式为什么
// 这样画」不做任何判断。两半的改动原因也不同轴：图里多一种 RT 格式 / 多一枚数据语义 → 动这里；
// 产物形态（多一个附件档、manifest 多一段、文件名改法）→ 动那里。
//
// 触发点 = `:capture` 实测 **446/500** 代码行（本刀给 raw 回读加数据观察档之前是 331），
// 再混住就是下一个撞线的人；搬完 `:capture` 落回 250 量级，本分区 190 量级。
//
// ## 两档映射，故意不合并
//
//  - **交付外观档** `toRgba8()`：这帧交付出去长什么样（BGRA 换序 / sRGB 编码 / G-buffer 各档的
//    编码展开；`gbufRaw` = G-buffer 通道直读，无 gamma）。RPC `/shot` 与 `/readback` 的默认四项
//    PNG 全走这里，而它的输出**是判据的对拍对象**：`imgqa readback` 的 J2 在工具侧另写一份独立
//    投影逐像素比它（同式不同源）。⟹ 改这条 = 同时改判据，必须去那边同步。
//  - **数据观察档** `toRgba8Viz()`：只给 `/readback` debug 白名单里的附件（枚数不抄，唯一名单 =
//    `raw_image::kRawReadbackOptionalAttachments`）。它按**写死的 log2 尺度**把浮点辐亮度铺进
//    0..255，裁顶 / 裁底 / 非有限一律**计数**并随图落进 manifest 的 `pngViz` 段；判据只准读
//    `.bin`，这张图给人眼。
//    为什么必须有第二条而不能用第一条：第一条对 rgba16f 走 `clamp(0,1)` + sRGB，而 RTGI 那几枚
//    面的量级在 1 上下、重噪像素到几百——在那张图上「稀疏高亮噪点」与「整面糊成一片」都是纯白，
//    P0 要问的问题（`docs/denoiser_completion_plan.md` §2）结构上不可答。
//
// 🔴 **纯搬移无损**：交付外观档那批函数体逐字未动（搬移前后非注释行多重集差 0；本次改动记录里
// 附核对命令）。数据观察档是本刀新加的，不在这条断言范围内。

namespace Knodax {

export {
/** 数据观察档的映射尺度 S：`log2(1 + v/S)` 的分母（一个"格"的辐亮度）。取 1/256：半分辨率
 *  RTGI 面上暗区要还能分出台阶，同时配合 `kRawVizTop` 恰好铺满 12 个 log2 档。 */
inline constexpr double kRawVizScale = 1.0 / 256.0;
/** 数据观察档的映射顶 T：v ≥ T 落纯白（并计入 `saturated`）。取 16 = 交付档均值(~1)之上留四个
 *  数量级的余量。**写死**是刻意的：三臂并排看必须同一把尺子，逐张各自归一 = 每臂一把尺子。 */
inline constexpr double kRawVizTop = 16.0;
/** 一张 debug 图的「这张图有没有被裁」读数（逐附件写进 manifest 的 `pngViz` 段）。 */
struct RawVizStats {
	double min = std::numeric_limits<double>::max();   ///< 有限通道值的最小值（见 counted）
	double max = std::numeric_limits<double>::lowest();  ///< 有限通道值的最大值
	uint64_t counted = 0;    ///< 参与极值的像素数（0 = 整面都非有限，极值那两格没有意义）
	uint64_t negative = 0;   ///< 任一 RGB 通道 < 0 的像素数（映射按 0 画，所以必须出声）
	uint64_t saturated = 0;  ///< 任一 RGB 通道 > `kRawVizTop` 的像素数（映射后 = 纯白）
	uint64_t nonFinite = 0;  ///< 任一 RGB 通道 NaN/±Inf 的像素数（画**品红哨兵**）
};
}

namespace {

/** uint32 位模式 → float（免 std::bit_cast，memcpy 走 kdxstd 导出面）。 */
float u32ToFloat(uint32_t b) {
	float f;
	std::memcpy(&f, &b, sizeof(f));
	return f;
}

/**
 * IEEE binary16 → float（HDR 后缓冲 R16G16B16A16_SFLOAT 回读转换）。
 * denorm（exp=0）走规格化移位；exp=31 透传 ±Inf/NaN（frac 原样搬入尾数）。
 *
 * ⚠ 统一实现已收口到 `raw_image::rawHalfToFloat`（kdxbase）；本副本是既有实现，位级
 * 与统一实现一致（`tests/test_training_dataset.cppm` 全 65536 位模式对拍）。未能直接
 * 改调统一实现的原因 = 本分区的 import 闭包已贴基线 `96/96`，再加 `import raw_image`
 * 会超棘轮预算；等闭包有余量（降基线后）再删本副本改为调用。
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
void convRgba16Half(const uint8_t* src, uint8_t* out, size_t px, bool gbufRaw,
	float linearToSdrScale = 1.0f) {
	for (size_t i = 0; i < px; ++i) {
		for (int c = 0; c < 3; ++c) {
			const float v = halfToFloat(
				static_cast<uint16_t>(src[i * 8 + c * 2] | (src[i * 8 + c * 2 + 1] << 8)))
				* linearToSdrScale;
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

/** R16_SFLOAT（阶段 3 自家上采样单通道数据）→ RGBA8：half→float 后 raw8 灰度展开。 */
void convR16Sfloat(const uint8_t* src, uint8_t* out, size_t px) {
	for (size_t i = 0; i < px; ++i) {
		const uint8_t v = raw8(
			halfToFloat(static_cast<uint16_t>(src[i * 2] | (src[i * 2 + 1] << 8))));
		out[i * 4 + 0] = v;
		out[i * 4 + 1] = v;
		out[i * 4 + 2] = v;
	}
}

/** R16_SNORM（阶段 3 自家上采样 LUT 单通道）→ RGBA8：有符号归一化中点 0.5 展开。 */
void convR16Snorm(const uint8_t* src, uint8_t* out, size_t px) {
	for (size_t i = 0; i < px; ++i) {
		const auto x = static_cast<int16_t>(src[i * 2] | (src[i * 2 + 1] << 8));
		const uint8_t v = raw8(static_cast<float>(x) / 32767.0f * 0.5f + 0.5f);
		out[i * 4 + 0] = v;
		out[i * 4 + 1] = v;
		out[i * 4 + 2] = v;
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
 * `log2(1 + T/S)` 的**现算**（写成函数而不是常数：`std::log2` 在本机 libm 里不 constexpr）。
 * 由调用方每次转换算一次传进逐像素循环，别在循环里现算——白名单里的 debug 附件除交付档
 * `rtgi_diffuse_full` 外都是半分辨率，一次调用约 50 万个像素 × 3 个通道。
 */
double rawVizSpan() {
	return std::log2(1.0 + kRawVizTop / kRawVizScale);
}

/** 单通道 → 字节：`255 · log2(1 + max(v,0)/S) / rawVizSpan()`。非有限值由调用方走哨兵。 */
uint8_t rawVizByte(float v, double span) {
	const double t = std::log2(1.0 + std::max(0.0f, v) / kRawVizScale) / span;
	return static_cast<uint8_t>(std::clamp(t, 0.0, 1.0) * 255.0 + 0.5);
}

/** 逐像素把三个浮点通道画进 RGBA8（A 恒 255），并累计 `stats`（NaN/Inf → 品红，不混进白）。 */
void rawVizPixel(float r, float g, float b, double span, uint8_t* out, RawVizStats& stats) {
	if (!std::isfinite(r) || !std::isfinite(g) || !std::isfinite(b)) {
		out[0] = 255;
		out[1] = 0;
		out[2] = 255;
		++stats.nonFinite;
		return;
	}
	stats.negative += (r < 0.0f || g < 0.0f || b < 0.0f) ? 1u : 0u;
	stats.saturated += (r > kRawVizTop || g > kRawVizTop || b > kRawVizTop) ? 1u : 0u;
	stats.min = std::min(stats.min, static_cast<double>(std::min(r, std::min(g, b))));
	stats.max = std::max(stats.max, static_cast<double>(std::max(r, std::max(g, b))));
	++stats.counted;
	out[0] = rawVizByte(r, span);
	out[1] = rawVizByte(g, span);
	out[2] = rawVizByte(b, span);
}

}  // namespace

export {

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
			convRgba16Half(src, out.data(), px, gbufRaw, cap.linearToSdrScale);
			return out;
		case vk::Format::eR16G16Snorm:  // GB normal：oct 编码 (x,y)∈[-1,1] → 中点 0.5 展开
			convRg16Snorm(src, out.data(), px);
			return out;
		case vk::Format::eR16Sfloat:  // 阶段 3 自家上采样单通道数据
			convR16Sfloat(src, out.data(), px);
			return out;
		case vk::Format::eR16Snorm:  // 阶段 3 自家上采样 LUT 数据
			convR16Snorm(src, out.data(), px);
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

/**
 * debug 浮点附件（rgba16_sfloat / rgba32_sfloat / r32_sfloat）→ RGBA8 的**数据观察档**；表外格式**返回空**。
 *
 * 返回空 = 调用方报错，而不是"退化成按颜色猜一条映射"：本档只对白名单里的名字生效，而白名单的
 * 含义就是「落盘侧认识这枚附件的数据语义」（见 `raw_image.cppm`）。哪天有人往白名单里加一枚
 * `rg16_sfloat` 的附件却没补这里的分支，他会立刻撞上一条 error，而不是拿到一张看着像图的噪声。
 * alpha 通道**不进这张图**（各附件的 `.a` 各存各的：viewZ / 权重 / 恒 0 / 有效样本位），要它读 `.bin`。
 * @param cap 本帧捕获产物
 * @param stats 累计的裁顶底/极值读数（调用方原样写进 manifest，"不静默裁"靠它兑现）
 * @return RGBA8 字节序列（w×h×4）；空 = 该格式没有数据观察档
 */
std::vector<uint8_t> toRgba8Viz(const Renderer::FrameCapture& cap, RawVizStats& stats) {
	const size_t px = static_cast<size_t>(cap.width) * cap.height;
	std::vector<uint8_t> out(px * 4, 255);
	const uint8_t* src = cap.pixels.data();
	const double span = rawVizSpan();
	switch (cap.format) {
		case vk::Format::eR16G16B16A16Sfloat:  // 半分辨率辐亮度族（fixed / denoise_* / diffuse*）
			for (size_t i = 0; i < px; ++i) {
				const float r = halfToFloat(static_cast<uint16_t>(
					src[i * 8] | (src[i * 8 + 1] << 8)));
				const float g = halfToFloat(static_cast<uint16_t>(
					src[i * 8 + 2] | (src[i * 8 + 3] << 8)));
				const float b = halfToFloat(static_cast<uint16_t>(
					src[i * 8 + 4] | (src[i * 8 + 5] << 8)));
				rawVizPixel(r, g, b, span, out.data() + i * 4, stats);
			}
			return out;
		case vk::Format::eR32G32B32A32Sfloat:  // 二阶矩族（fixed2）
			for (size_t i = 0; i < px; ++i) {
				float rgb[3]{};
				std::memcpy(rgb, src + i * 16, sizeof(rgb));
				rawVizPixel(rgb[0], rgb[1], rgb[2], span, out.data() + i * 4, stats);
			}
			return out;
		case vk::Format::eD32Sfloat:  // 主深度图（阶段 1B depth 输入面）：灰度数据观察档
			for (size_t i = 0; i < px; ++i) {
				float d = 0.0f;
				std::memcpy(&d, src + i * 4, sizeof(d));
				rawVizPixel(d, d, d, span, out.data() + i * 4, stats);
			}
			return out;
		case vk::Format::eR32Sfloat:  // 数学视图阶段 2：单通道 luma 伴随（r32_sfloat）灰度 log 观察档
			for (size_t i = 0; i < px; ++i) {
				float d = 0.0f;
				std::memcpy(&d, src + i * 4, sizeof(d));
				rawVizPixel(d, d, d, span, out.data() + i * 4, stats);
			}
			return out;
		default:
			return {};
	}
}

}  // export

}  // namespace Knodax
