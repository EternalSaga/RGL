module;
// fsr_own_dump —— 阶段 3 切片 1 的 **dev-only A0 结构面对拍夹具**（零设备、不进交付路径）。
//
// 产物 = 与阶段 2 vendor `fsr-oracle-v1` 同 schema 的 manifest + 占位 raw（KDXRAW01）。
// 本夹具从 `upscale_types/upscale_params/upscale_tables` 的**数据单源**生成结构面
// （resources/actions/passes/pingPong/constantsBits/spdBits/rcasBits/dispatchBits/inputs/
// frame-phase）；内容 raw 是占位（全零），附件逐条标 `tier:"UNVERIFIED"` + `unverified:true`，
// 只供 `imgqa fsr-oracle --structure-only` 做 A0 结构面判据，**不参与 A1/B 判据**。
//
// 用法：fsr_own_dump --out DIR [--render WxH]（scenario 固定 spatial_static）
export module fsr_own_dump;

import kdxstd;
import file_io;
import upscale_types;
import upscale_params;
import upscale_tables;

using namespace Knodax;

namespace {

// ── A0 schema 名字映射（dev-only：vendor 标识符名/资源名只出现在本夹具）───────────────
const char* identifierName(int32_t id)
{
	switch (static_cast<UpscaleBinding>(id)) {
	case UpscaleBinding::inputOpaqueOnly: return "INPUT_OPAQUE_ONLY";
	case UpscaleBinding::inputColor: return "INPUT_COLOR";
	case UpscaleBinding::inputMotionVectors: return "INPUT_MOTION_VECTORS";
	case UpscaleBinding::inputDepth: return "INPUT_DEPTH";
	case UpscaleBinding::inputExposure: return "INPUT_EXPOSURE";
	case UpscaleBinding::inputReactiveMask: return "INPUT_REACTIVE_MASK";
	case UpscaleBinding::inputTransparencyAndCompositionMask:
		return "INPUT_TRANSPARENCY_AND_COMPOSITION_MASK";
	case UpscaleBinding::reconstructedPrevNearestDepth:
		return "RECONSTRUCTED_PREVIOUS_NEAREST_DEPTH";
	case UpscaleBinding::dilatedMotionVectors: return "DILATED_MOTION_VECTORS";
	case UpscaleBinding::dilatedDepth: return "DILATED_DEPTH";
	case UpscaleBinding::internalUpscaledColor: return "INTERNAL_UPSCALED_COLOR";
	case UpscaleBinding::accumulation: return "ACCUMULATION";
	case UpscaleBinding::newLocks: return "NEW_LOCKS";
	case UpscaleBinding::lumaHistory: return "LUMA_HISTORY";
	case UpscaleBinding::debugOutput: return "DEBUG_OUTPUT";
	case UpscaleBinding::lanczosLut: return "LANCZOS_LUT";
	case UpscaleBinding::spdAtomicCount: return "SPD_ATOMIC_COUNT";
	case UpscaleBinding::upscaledOutput: return "UPSCALED_OUTPUT";
	case UpscaleBinding::rcasInput: return "RCAS_INPUT";
	case UpscaleBinding::accumulation1: return "ACCUMULATION_1";
	case UpscaleBinding::accumulation2: return "ACCUMULATION_2";
	case UpscaleBinding::internalUpscaledColor1: return "INTERNAL_UPSCALED_COLOR_1";
	case UpscaleBinding::internalUpscaledColor2: return "INTERNAL_UPSCALED_COLOR_2";
	case UpscaleBinding::defaultReactivityMask: return "INTERNAL_DEFAULT_REACTIVITY";
	case UpscaleBinding::defaultTransparencyAndComposition:
		return "INTERNAL_DEFAULT_TRANSPARENCY_AND_COMPOSITION";
	case UpscaleBinding::dilatedReactiveMasks: return "DILATED_REACTIVE_MASKS";
	case UpscaleBinding::spdMipsLevel0: return "SPD_MIPS";
	case UpscaleBinding::spdMipsLevel1: return "SPD_MIPS";
	case UpscaleBinding::spdMipsLevel2: return "SPD_MIPS";
	case UpscaleBinding::spdMipsLevel3: return "SPD_MIPS";
	case UpscaleBinding::spdMipsLevel4: return "SPD_MIPS";
	case UpscaleBinding::spdMipsLevel5: return "SPD_MIPS";
	case UpscaleBinding::defaultExposure: return "INTERNAL_DEFAULT_EXPOSURE";
	case UpscaleBinding::frameInfo: return "FRAME_INFO";
	case UpscaleBinding::autoreactive: return "AUTOREACTIVE";
	case UpscaleBinding::lumaHistory1: return "LUMA_HISTORY_1";
	case UpscaleBinding::lumaHistory2: return "LUMA_HISTORY_2";
	case UpscaleBinding::luma1: return "LUMA_1";
	case UpscaleBinding::luma2: return "LUMA_2";
	case UpscaleBinding::shadingChange: return "SHADING_CHANGE";
	case UpscaleBinding::farthestDepth: return "FARTHEST_DEPTH";
	case UpscaleBinding::farthestDepthMip1: return "FARTHEST_DEPTH_MIP1";
	case UpscaleBinding::currentLuma: return "CURRENT_LUMA";
	case UpscaleBinding::previousLuma: return "PREVIOUS_LUMA";
	case UpscaleBinding::lumaInstability: return "LUMA_INSTABILITY";
	case UpscaleBinding::intermediateFp16x1: return "INTERMEDIATE_FP16x1";
	}
	return "UNKNOWN";
}

const char* resourceDisplayName(UpscaleBinding b)
{
	switch (b) {
	case UpscaleBinding::newLocks: return "FSR3UPSCALER_NewLocks";
	case UpscaleBinding::lanczosLut: return "FSR3UPSCALER_LanczosLutData";
	case UpscaleBinding::spdAtomicCount: return "FSR3UPSCALER_SpdAtomicCounter";
	case UpscaleBinding::accumulation1: return "FSR3UPSCALER_Accumulation1";
	case UpscaleBinding::accumulation2: return "FSR3UPSCALER_Accumulation2";
	case UpscaleBinding::internalUpscaledColor1: return "FSR3UPSCALER_InternalUpscaled1";
	case UpscaleBinding::internalUpscaledColor2: return "FSR3UPSCALER_InternalUpscaled2";
	case UpscaleBinding::defaultReactivityMask: return "FSR3UPSCALER_DefaultReactivityMask";
	case UpscaleBinding::dilatedReactiveMasks: return "FSR3UPSCALER_DilatedReactiveMasks";
	case UpscaleBinding::spdMips: return "FSR3UPSCALER_SpdMips";
	case UpscaleBinding::defaultExposure: return "FSR3UPSCALER_DefaultExposure";
	case UpscaleBinding::frameInfo: return "FSR3UPSCALER_FrameInfo";
	case UpscaleBinding::lumaHistory1: return "FSR3UPSCALER_LumaHistory1";
	case UpscaleBinding::lumaHistory2: return "FSR3UPSCALER_LumaHistory2";
	case UpscaleBinding::luma1: return "FSR3UPSCALER_Luma1";
	case UpscaleBinding::luma2: return "FSR3UPSCALER_Luma2";
	case UpscaleBinding::shadingChange: return "FSR3UPSCALER_ShadingChange";
	case UpscaleBinding::farthestDepthMip1: return "FSR3UPSCALER_FarthestDepthMip1";
	case UpscaleBinding::intermediateFp16x1: return "FSR3UPSCALER_IntermediateFp16x1";
	case UpscaleBinding::dilatedDepth: return "shared.dilatedDepth";
	case UpscaleBinding::dilatedMotionVectors: return "shared.dilatedMotionVectors";
	case UpscaleBinding::reconstructedPrevNearestDepth:
		return "shared.reconstructedPrevNearestDepth";
	case UpscaleBinding::upscaledOutput: return "shared.upscaling_output";
	default: return "unknown";
	}
}

const char* passLabel(UpscalePass p)
{
	switch (p) {
	case UpscalePass::prepareInputs: return "prepare_inputs";
	case UpscalePass::lumaPyramid: return "luma_pyramid";
	case UpscalePass::shadingChangePyramid: return "shading_change_pyramid";
	case UpscalePass::shadingChange: return "shading_change";
	case UpscalePass::prepareReactivity: return "prepare_reactivity";
	case UpscalePass::lumaInstability: return "luma_instability";
	case UpscalePass::accumulateSharpen: return "accumulate_sharpen";
	case UpscalePass::rcas: return "rcas";
	}
	return "unknown";
}

const char* actionClassName(UpscaleActionClass c)
{
	switch (c) {
	case UpscaleActionClass::firstExecutionClear: return "first_execution_clear";
	case UpscaleActionClass::resetClear: return "reset_clear";
	case UpscaleActionClass::clearReconstructedDepth: return "clear_reconstructed_depth";
	case UpscaleActionClass::clearSpdAtomic: return "clear_spd_atomic";
	case UpscaleActionClass::discardAliasable: return "discard_aliasable";
	case UpscaleActionClass::clearSpdMips: return "clear_spd_mips";
	}
	return "unknown";
}

/// KDXRAW01 容器（64B 头，布局逐字节同 kdx/base/core/raw_image.cppm 头注释；本夹具自持一份，
/// 因为 raw_image 的认识表不收 r16_sfloat/r32_uint 等 FSR 内部格式。
struct RawHeader {
	char magic[8];
	uint32_t width;
	uint32_t height;
	uint32_t bytesPerPixel;
	uint32_t formatTagLen;
	char formatTag[24];
	uint64_t payloadBytes;
	uint64_t reserved;
};
static_assert(sizeof(RawHeader) == 64);

std::vector<uint8_t> encodeRaw(uint32_t width, uint32_t height, std::string_view tag,
	uint32_t bpp, const std::vector<uint8_t>& payload)
{
	std::vector<uint8_t> out(64 + payload.size());
	RawHeader h{};
	std::memcpy(h.magic, "KDXRAW01", 8);
	h.width = width;
	h.height = height;
	h.bytesPerPixel = bpp;
	h.formatTagLen = static_cast<uint32_t>(tag.size());
	std::memcpy(h.formatTag, tag.data(), tag.size());
	h.payloadBytes = static_cast<uint64_t>(width) * height * bpp;
	std::memcpy(out.data(), &h, sizeof(h));
	if (!payload.empty())
		std::memcpy(out.data() + 64, payload.data(), payload.size());
	return out;
}

uint32_t formatBpp(std::string_view tag)
{
	if (tag == "r8_unorm" || tag == "r8_uint") return 1;
	if (tag == "r16_sfloat" || tag == "r16_snorm") return 2;
	if (tag == "rg16_sfloat" || tag == "r32_sfloat" || tag == "r32_uint"
		|| tag == "rgba8_unorm" || tag == "rgba8_srgb")
		return 4;
	if (tag == "rgba16_sfloat" || tag == "rg32_sfloat") return 8;
	if (tag == "rgba32_sfloat") return 16;
	return 0;
}

uint32_t fbits(float v) { return std::bit_cast<uint32_t>(v); }
uint32_t ibits(int32_t v) { return static_cast<uint32_t>(v); }

std::string hex32(uint32_t u)
{
	static const char* kHex = "0123456789abcdef";
	std::string s = "0x";
	for (int shift = 28; shift >= 0; shift -= 4)
		s.push_back(kHex[(u >> shift) & 0xfu]);
	return s;
}

std::string jsonStr(std::string_view s)
{
	std::string out = "\"";
	for (char c : s) {
		if (c == '"' || c == '\\') out.push_back('\\');
		out.push_back(c);
	}
	out.push_back('"');
	return out;
}

/// JSON 数值：结构面里只有 clearValue 是浮点数且取值 ∈ {-1, 0, 1}（vendor "%.9g" 形态）。
std::string jsonNum(float v)
{
	if (v == -1.0f) return "-1";
	if (v == 0.0f) return "0";
	if (v == 1.0f) return "1";
	return std::to_string(v);
}

struct Writer {
	std::string s;
	void add(std::string_view t) { s.append(t); }
};

// ── SHA-256（stdlib；与 oracle_format.h 同算法）────────────────────────────────────
struct Sha256 {
	uint32_t h[8];
	uint64_t len = 0;
	uint8_t buf[64] = {};
	size_t fill = 0;
	Sha256()
	{
		static constexpr uint32_t iv[8] = {0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
			0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};
		std::memcpy(h, iv, sizeof(h));
	}
	static uint32_t rotr(uint32_t v, int b) { return (v >> b) | (v << (32 - b)); }
	void block(const uint8_t* p)
	{
		static constexpr uint32_t k[64] = {0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u,
			0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u, 0xd807aa98u, 0x12835b01u,
			0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
			0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau,
			0x5cb0a9dcu, 0x76f988dau, 0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
			0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u, 0x27b70a85u, 0x2e1b2138u,
			0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
			0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u,
			0xf40e3585u, 0x106aa070u, 0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
			0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u, 0x748f82eeu, 0x78a5636fu,
			0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u};
		uint32_t w[64];
		for (int i = 0; i < 16; ++i)
			w[i] = (uint32_t(p[i * 4]) << 24) | (uint32_t(p[i * 4 + 1]) << 16)
				| (uint32_t(p[i * 4 + 2]) << 8) | uint32_t(p[i * 4 + 3]);
		for (int i = 16; i < 64; ++i) {
			const uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
			const uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
			w[i] = w[i - 16] + s0 + w[i - 7] + s1;
		}
		uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
		for (int i = 0; i < 64; ++i) {
			const uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
			const uint32_t ch = (e & f) ^ (~e & g);
			const uint32_t t1 = hh + S1 + ch + k[i] + w[i];
			const uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
			const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
			const uint32_t t2 = S0 + maj;
			hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
		}
		h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
	}
	void update(const uint8_t* p, size_t n)
	{
		len += n;
		while (n) {
			const size_t take = n < 64 - fill ? n : 64 - fill;
			std::memcpy(buf + fill, p, take);
			fill += take; p += take; n -= take;
			if (fill == 64) { block(buf); fill = 0; }
		}
	}
	std::string hex()
	{
		const uint64_t bitsv = len * 8;
		const uint8_t pad = 0x80;
		update(&pad, 1);
		const uint8_t zero = 0;
		while (fill != 56) update(&zero, 1);
		uint8_t lb[8];
		for (int i = 0; i < 8; ++i) lb[i] = uint8_t(bitsv >> (56 - 8 * i));
		update(lb, 8);
		static const char* kHexDigit = "0123456789abcdef";
		std::string out;
		for (int i = 0; i < 8; ++i)
			for (int sh = 28; sh >= 0; sh -= 4)
				out.push_back(kHexDigit[(h[i] >> sh) & 0xfu]);
		return out;
	}
};

std::string sha256Hex(const std::vector<uint8_t>& bytes)
{
	Sha256 s;
	if (!bytes.empty()) s.update(bytes.data(), bytes.size());
	return s.hex();
}

uint16_t floatToHalf(float f)
{
	const uint32_t x = fbits(f);
	const uint32_t sign = (x >> 16) & 0x8000u;
	int32_t exp = int32_t((x >> 23) & 0xFFu) - 127 + 15;
	uint32_t man = x & 0x7FFFFFu;
	if (exp <= 0) {
		if (exp < -10) return static_cast<uint16_t>(sign);
		man |= 0x800000u;
		const int shift = 14 - exp;
		uint32_t m = man >> shift;
		if ((man >> (shift - 1)) & 1u) ++m;
		return static_cast<uint16_t>(sign | m);
	}
	if (exp >= 31) return static_cast<uint16_t>(sign | 0x7C00u);
	uint32_t m = man >> 13;
	if (man & 0x1000u) ++m;
	if (m == 0x400u) { m = 0; ++exp; }
	if (exp >= 31) return static_cast<uint16_t>(sign | 0x7C00u);
	return static_cast<uint16_t>(sign | (uint32_t(exp) << 10) | m);
}

void appendHalf(std::vector<uint8_t>& out, float v)
{
	const uint16_t h = floatToHalf(v);
	out.push_back(uint8_t(h & 0xff));
	out.push_back(uint8_t(h >> 8));
}
void appendF32(std::vector<uint8_t>& out, float v)
{
	const uint32_t u = fbits(v);
	for (int i = 0; i < 4; ++i) out.push_back(uint8_t((u >> (8 * i)) & 0xff));
}

std::vector<uint8_t> makeColor(uint32_t w, uint32_t h)
{
	std::vector<uint8_t> out;
	out.reserve(size_t(w) * h * 8);
	for (uint32_t y = 0; y < h; ++y)
		for (uint32_t x = 0; x < w; ++x) {
			const uint32_t pat = (x * 7 + y * 3) % 11;
			const float r = 0.05f + 0.5f * float(pat) / 10.0f;
			const float g = 0.10f + 0.4f * float((x * 3 + y * 5) % 13) / 12.0f;
			const float b = 0.15f + 0.3f * float((x + y * 2) % 7) / 6.0f;
			appendHalf(out, r); appendHalf(out, g); appendHalf(out, b); appendHalf(out, 1.0f);
		}
	return out;
}
std::vector<uint8_t> makeDepth(uint32_t w, uint32_t h)
{
	std::vector<uint8_t> out;
	out.reserve(size_t(w) * h * 4);
	for (uint32_t y = 0; y < h; ++y)
		for (uint32_t x = 0; x < w; ++x)
			appendF32(out, 0.2f + 0.6f * float(x + y) / float(w + h));
	return out;
}
std::vector<uint8_t> makeMotion(uint32_t w, uint32_t h)
{
	std::vector<uint8_t> out;
	out.reserve(size_t(w) * h * 4);
	for (uint32_t y = 0; y < h; ++y)
		for (uint32_t x = 0; x < w; ++x) {
			appendHalf(out, 0.0f); appendHalf(out, 0.0f);
		}
	return out;
}

std::string sanitize(const std::string& s)
{
	std::string out;
	bool prev = false;
	for (char ch : s) {
		const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z')
			|| (ch >= '0' && ch <= '9');
		if (ok) { out += ch; prev = false; }
		else if (!prev) { out += '_'; prev = true; }
	}
	return out;
}

const UpscaleResourceSpec* findResource(std::span<const UpscaleResourceSpec> all, int32_t id)
{
	for (const auto& r : all)
		if (static_cast<int32_t>(r.binding) == id)
			return &r;
	return nullptr;
}

/// 一条附件（先写名单，再统一落盘）。
struct Attachment {
	std::string name, pass, resource, criterion, format;
	uint32_t width = 0, height = 0, bpp = 0;
	std::string file;
};

void emitBits(Writer& w, const char* key, const std::vector<std::pair<std::string, uint32_t>>& v)
{
	w.add("  "); w.add(jsonStr(key)); w.add(": {");
	for (size_t i = 0; i < v.size(); ++i) {
		if (i) w.add(", ");
		w.add(jsonStr(v[i].first)); w.add(": "); w.add(jsonStr(hex32(v[i].second)));
	}
	w.add("},\n");
}

}  // namespace

int main(int argc, char** argv)
{
	std::string outDir = "build/fsr_oracle_own/spatial_static";
	std::string renderArg = "320x180";
	for (int i = 1; i < argc; ++i) {
		const std::string a = argv[i];
		if (a == "--out" && i + 1 < argc) outDir = argv[++i];
		else if (a == "--render" && i + 1 < argc) renderArg = argv[++i];
		else if (a == "--help" || a == "-h") {
			std::cerr << "fsr_own_dump --out DIR [--render WxH]\n";
			return 0;
		} else {
			std::cerr << "未知参数: " << a << "\n";
			return 2;
		}
	}
	uint32_t renderW = 320, renderH = 180;
	const auto xpos = renderArg.find('x');
	if (xpos != std::string::npos) {
		renderW = static_cast<uint32_t>(std::atoi(renderArg.substr(0, xpos).c_str()));
		renderH = static_cast<uint32_t>(std::atoi(renderArg.substr(xpos + 1).c_str()));
	}
	const uint32_t upscaleW = renderW * 2, upscaleH = renderH * 2;

	UpscaleContext ctx = upscaleCreateContext(UpscaleExtent{renderW, renderH},
		UpscaleExtent{upscaleW, upscaleH});
	UpscaleDispatchDesc d{};
	d.jitterOffset[0] = 0.25f;
	d.jitterOffset[1] = -0.25f;
	d.motionVectorScale[0] = 1.0f;
	d.motionVectorScale[1] = 1.0f;
	d.frameTimeDelta = 16.6f;
	d.preExposure = 1.0f;
	d.cameraNear = 0.1f;
	d.cameraFar = 1000.0f;
	d.cameraFovAngleVertical = 1.0f;
	d.viewSpaceToMetersFactor = 0.0f;
	d.renderSize = UpscaleExtent{renderW, renderH};
	d.upscaleSize = UpscaleExtent{upscaleW, upscaleH};
	d.flags = 0u;
	d.reset = true;
	const uint32_t contextFlags = static_cast<uint32_t>(UpscaleContextFlag::highDynamicRange)
		| static_cast<uint32_t>(UpscaleContextFlag::debugChecking);
	const UpscaleFrame f = upscaleBuildFrame(ctx, d, contextFlags);

	const auto resources = upscaleResourceSpecs();
	const auto passes = upscalePassSpecs();
	const auto actions = upscaleActionSpecs();
	const UpscaleExtent maxRender{renderW, renderH};
	const UpscaleExtent maxUpscale{upscaleW, upscaleH};

	std::error_code ec;
	std::filesystem::create_directories(outDir, ec);

	// ── 附件名单 + 占位 raw（KDXRAW01；内容全零 = 未验证占位）────────────────────
	std::vector<Attachment> atts;
	std::vector<std::string> attIndexName;
	const auto addAttachment = [&](const std::string& pass, int32_t physId, uint32_t mip,
		const char* criterion) {
		const UpscaleResourceSpec* spec = findResource(resources, physId);
		if (spec == nullptr)
			throw std::runtime_error("fsr_own_dump: 未知物理资源 id " + std::to_string(physId));
		const UpscaleExtent base = upscaleResolveResourceExtent(*spec, maxRender, maxUpscale);
		const uint32_t mw = std::max(1u, base.width >> mip);
		const uint32_t mh = std::max(1u, base.height >> mip);
		const uint32_t bpp = formatBpp(spec->formatTag);
		Attachment a;
		const std::string resName = resourceDisplayName(spec->binding);
		std::string baseName = std::string(pass) + "/" + resName;
		if (mip != 0u) baseName += "@mip" + std::to_string(mip);
		std::string uniq = baseName;
		int seq = 1;
		while (std::any_of(attIndexName.begin(), attIndexName.end(),
			[&](const std::string& n) { return n == uniq; }))
			uniq = baseName + "#" + std::to_string(++seq);
		attIndexName.push_back(uniq);
		a.name = uniq;
		a.pass = pass;
		a.resource = resName;
		a.criterion = criterion;
		a.format = spec->formatTag;
		a.width = mw;
		a.height = mh;
		a.bpp = bpp;
		atts.push_back(std::move(a));
	};
	// ① clear/discard 动作快照（顺序 = 动作表；discard 无快照，同 vendor onJobEnd）
	for (const auto& act : actions) {
		if (act.discarded)
			continue;
		int32_t phys = static_cast<int32_t>(act.target);
		if (act.target == UpscaleBinding::accumulation)
			phys = upscaleResolveBindingId(act.target, true, f.parity);
		const UpscaleResourceSpec* spec = findResource(resources, phys);
		uint32_t mips = 1u;
		if (spec != nullptr) {
			const UpscaleExtent ext = upscaleResolveResourceExtent(*spec, maxRender, maxUpscale);
			mips = upscaleResolveResourceMipCount(*spec, ext);
		}
		for (uint32_t mip = 0; mip < mips; ++mip)
			addAttachment(actionClassName(act.actionClass), phys, mip, "clear-state");
	}
	// ② pass 的 UAV 内容快照（顺序 = pass 表 / uav 绑定序）
	for (const auto& p : passes) {
		for (const auto uv : p.uav) {
			int32_t phys = upscaleResolveBindingId(uv, false, f.parity);
			uint32_t mip = 0u;
			if (uv >= UpscaleBinding::spdMipsLevel0 && uv <= UpscaleBinding::spdMipsLevel5)
				mip = static_cast<uint32_t>(static_cast<int32_t>(uv)
					- static_cast<int32_t>(UpscaleBinding::spdMipsLevel0));
			addAttachment(passLabel(p.pass), phys, mip, "content");
		}
	}
	// ③ final 共享图（顺序 = shared.upscaling_output / dilatedDepth / dilatedMotionVectors / recon）
	addAttachment("final", static_cast<int32_t>(UpscaleBinding::upscaledOutput), 0u, "content");
	addAttachment("final", static_cast<int32_t>(UpscaleBinding::dilatedDepth), 0u, "content");
	addAttachment("final", static_cast<int32_t>(UpscaleBinding::dilatedMotionVectors), 0u,
		"content");
	addAttachment("final", static_cast<int32_t>(UpscaleBinding::reconstructedPrevNearestDepth),
		0u, "content");

	Writer w;
	w.add("{\n  \"schema\": \"fsr-oracle-v1\",\n");
	w.add("  \"device\": {\"name\": \"fsr-own-dump (cpu, dev-only structure fixture)\", "
		  "\"vendorId\": 0, \"deviceId\": 0, \"deviceType\": 0, \"apiVersion\": 0, "
		  "\"driverVersion\": 0, \"vendorIndex\": 0},\n");
	// 自家基准 = vendor fp32 非 LUT 参考表（useLut=false / fp16=false；dev-only 覆盖 wave=16/32）。
	w.add("  \"permutation\": {\"hdr\": true, \"lowResMotionVectors\": true, "
		  "\"jitterCancellation\": false, \"depthInverted\": false, \"depthInfinite\": false, "
		  "\"sharpen\": true, \"useLut\": false, \"fp16\": false, \"wave64\": false, "
		  "\"canForceWave64\": false, \"rawContextFlags\": 257, \"maxShaderModel\": 0, "
		  "\"waveLaneMin\": 16, \"waveLaneMax\": 32},\n");
	w.add("  \"scenario\": \"spatial_static\",\n  \"policy\": \"a0\",\n  \"tier\": \"A0\",\n");
	w.add("  \"sectionTiers\": {\"resources\": \"A0\", \"actions\": \"A0\", \"passes\": \"A0\", "
		  "\"pingPong\": \"A0\", \"constantsBits\": \"A0\", \"spdBits\": \"A0\", "
		  "\"rcasBits\": \"A0\", \"dispatchBits\": \"A0\", \"inputs\": \"A0\", "
		  "\"frame-phase\": \"A0\"},\n");
	w.add("  \"nonBitExact\": false,\n  \"frame\": 0,\n");
	w.add("  \"frameIndex\": "); w.add(jsonNum(f.constants.frameIndex));
	w.add(", \"frameIndexBits\": "); w.add(jsonStr(hex32(fbits(f.constants.frameIndex))));
	w.add(",\n  \"resourceFrameIndex\": "); w.add(std::to_string(f.resourceFrameIndex));
	w.add(",\n  \"reset\": "); w.add(d.reset ? "true" : "false");
	w.add(", \"resetAccumulation\": "); w.add(f.resetAccumulation ? "true" : "false");
	w.add(", \"enableSharpening\": "); w.add(f.tunables.enableSharpening ? "true" : "false");
	w.add(",\n  \"renderSize\": ["); w.add(std::to_string(renderW)); w.add(", ");
	w.add(std::to_string(renderH)); w.add("],\n  \"upscaleSize\": [");
	w.add(std::to_string(upscaleW)); w.add(", "); w.add(std::to_string(upscaleH)); w.add("],\n");

	// dispatchBits（字段名 = vendor manifest）
	std::vector<std::pair<std::string, uint32_t>> disp{
		{"jitterOffset.x", fbits(d.jitterOffset[0])},
		{"jitterOffset.y", fbits(d.jitterOffset[1])},
		{"motionVectorScale.x", fbits(d.motionVectorScale[0])},
		{"motionVectorScale.y", fbits(d.motionVectorScale[1])},
		{"sharpness", fbits(f.tunables.sharpness)},
		{"frameTimeDelta", fbits(d.frameTimeDelta)},
		{"preExposure", fbits(d.preExposure)},
		{"cameraNear", fbits(d.cameraNear)},
		{"cameraFar", fbits(d.cameraFar)},
		{"cameraFovAngleVertical", fbits(d.cameraFovAngleVertical)},
		{"viewSpaceToMetersFactor", fbits(d.viewSpaceToMetersFactor)},
		{"renderSize.width", renderW}, {"renderSize.height", renderH},
		{"upscaleSize.width", upscaleW}, {"upscaleSize.height", upscaleH},
		{"flags", d.flags},
		{"enableSharpening", f.tunables.enableSharpening ? 1u : 0u},
		{"reset", d.reset ? 1u : 0u}};
	emitBits(w, "dispatchBits", disp);

	const UpscaleConstants& c = f.constants;
	std::vector<std::pair<std::string, uint32_t>> cb{
		{"renderSize[0]", ibits(c.renderSize[0])}, {"renderSize[1]", ibits(c.renderSize[1])},
		{"previousFrameRenderSize[0]", ibits(c.previousFrameRenderSize[0])},
		{"previousFrameRenderSize[1]", ibits(c.previousFrameRenderSize[1])},
		{"upscaleSize[0]", ibits(c.upscaleSize[0])}, {"upscaleSize[1]", ibits(c.upscaleSize[1])},
		{"previousFrameUpscaleSize[0]", ibits(c.previousFrameUpscaleSize[0])},
		{"previousFrameUpscaleSize[1]", ibits(c.previousFrameUpscaleSize[1])},
		{"maxRenderSize[0]", ibits(c.maxRenderSize[0])},
		{"maxRenderSize[1]", ibits(c.maxRenderSize[1])},
		{"maxUpscaleSize[0]", ibits(c.maxUpscaleSize[0])},
		{"maxUpscaleSize[1]", ibits(c.maxUpscaleSize[1])},
		{"deviceToViewDepth[0]", fbits(c.deviceToViewDepth[0])},
		{"deviceToViewDepth[1]", fbits(c.deviceToViewDepth[1])},
		{"deviceToViewDepth[2]", fbits(c.deviceToViewDepth[2])},
		{"deviceToViewDepth[3]", fbits(c.deviceToViewDepth[3])},
		{"jitterOffset[0]", fbits(c.jitterOffset[0])},
		{"previousFrameJitterOffset[0]", fbits(c.previousFrameJitterOffset[0])},
		{"motionVectorScale[0]", fbits(c.motionVectorScale[0])},
		{"downscaleFactor[0]", fbits(c.downscaleFactor[0])},
		{"motionVectorJitterCancellation[0]", fbits(c.motionVectorJitterCancellation[0])},
		{"jitterOffset[1]", fbits(c.jitterOffset[1])},
		{"previousFrameJitterOffset[1]", fbits(c.previousFrameJitterOffset[1])},
		{"motionVectorScale[1]", fbits(c.motionVectorScale[1])},
		{"downscaleFactor[1]", fbits(c.downscaleFactor[1])},
		{"motionVectorJitterCancellation[1]", fbits(c.motionVectorJitterCancellation[1])},
		{"tanHalfFOV", fbits(c.tanHalfFOV)}, {"jitterPhaseCount", fbits(c.jitterPhaseCount)},
		{"deltaTime", fbits(c.deltaTime)}, {"deltaPreExposure", fbits(c.deltaPreExposure)},
		{"viewSpaceToMetersFactor", fbits(c.viewSpaceToMetersFactor)},
		{"frameIndex", fbits(c.frameIndex)}, {"velocityFactor", fbits(c.velocityFactor)},
		{"reactivenessScale", fbits(c.reactivenessScale)},
		{"shadingChangeScale", fbits(c.shadingChangeScale)},
		{"accumulationAddedPerFrame", fbits(c.accumulationAddedPerFrame)},
		{"minDisocclusionAccumulation", fbits(c.minDisocclusionAccumulation)}};
	emitBits(w, "constantsBits", cb);

	std::vector<std::pair<std::string, uint32_t>> spd{
		{"mips", f.spd.mips}, {"numworkGroups", f.spd.numworkGroups},
		{"workGroupOffset[0]", f.spd.workGroupOffset[0]},
		{"workGroupOffset[1]", f.spd.workGroupOffset[1]},
		{"renderSize[0]", f.spd.renderSize[0]}, {"renderSize[1]", f.spd.renderSize[1]}};
	emitBits(w, "spdBits", spd);
	std::vector<std::pair<std::string, uint32_t>> rcas{
		{"rcasConfig[0]", f.rcas.rcasConfig[0]}, {"rcasConfig[1]", f.rcas.rcasConfig[1]},
		{"rcasConfig[2]", f.rcas.rcasConfig[2]}, {"rcasConfig[3]", f.rcas.rcasConfig[3]}};
	emitBits(w, "rcasBits", rcas);

	// resources
	w.add("  \"resources\": [\n");
	for (size_t i = 0; i < resources.size(); ++i) {
		const auto& r = resources[i];
		const UpscaleExtent ext = upscaleResolveResourceExtent(r, maxRender, maxUpscale);
		const uint32_t mips = upscaleResolveResourceMipCount(r, ext);
		const std::string nam = r.shared ? std::string(resourceDisplayName(r.binding))
			: std::string(resourceDisplayName(r.binding));
		const std::string ident = r.shared ? nam : std::string(identifierName(static_cast<int32_t>(r.binding)));
		w.add("    {\"name\": "); w.add(jsonStr(nam));
		w.add(", \"identifierId\": "); w.add(r.shared ? "-1" : std::to_string(static_cast<int>(r.binding)));
		w.add(", \"identifier\": "); w.add(jsonStr(ident));
		w.add(", \"ffxFormat\": "); w.add(std::to_string(static_cast<int32_t>(r.surfaceFormat)));
		w.add(", \"format\": "); w.add(jsonStr(r.formatTag));
		w.add(", \"width\": "); w.add(std::to_string(ext.width));
		w.add(", \"height\": "); w.add(std::to_string(ext.height));
		w.add(", \"depth\": 1, \"mipCount\": "); w.add(std::to_string(mips));
		w.add(", \"usage\": "); w.add(std::to_string(r.usageBits));
		w.add(", \"flags\": "); w.add(std::to_string(r.flagsBits));
		w.add(", \"aliasable\": "); w.add(r.aliasable ? "true" : "false");
		w.add(", \"history\": "); w.add(r.history ? "true" : "false");
		w.add(", \"oneByOne\": "); w.add((ext.width == 1u && ext.height == 1u) ? "true" : "false");
		w.add(", \"shared\": "); w.add(r.shared ? "true" : "false");
		w.add(", \"criterion\": \"descriptor\", \"tier\": \"A0\"}");
		w.add(i + 1 == resources.size() ? "\n" : ",\n");
	}
	w.add("  ],\n");

	// actions
	w.add("  \"actions\": [\n");
	for (size_t i = 0; i < actions.size(); ++i) {
		const auto& a = actions[i];
		int32_t phys = static_cast<int32_t>(a.target);
		if (a.target == UpscaleBinding::accumulation)
			phys = upscaleResolveBindingId(a.target, true, f.parity);
		float cv[4] = {a.clearValue[0], a.clearValue[1], a.clearValue[2], a.clearValue[3]};
		if (a.actionClass == UpscaleActionClass::clearReconstructedDepth) {
			const float v = upscaleReconstructedDepthClear(false);
			cv[0] = cv[1] = cv[2] = cv[3] = v;
		}
		w.add("    {\"class\": "); w.add(std::to_string(static_cast<int>(a.actionClass)));
		w.add(", \"className\": "); w.add(jsonStr(actionClassName(a.actionClass)));
		w.add(", \"resourceId\": "); w.add(std::to_string(phys));
		w.add(", \"resource\": "); w.add(jsonStr(identifierName(phys)));
		w.add(", \"discarded\": "); w.add(a.discarded ? "true" : "false");
		w.add(", \"tier\": \"A0\", \"clearValue\": [");
		for (int k = 0; k < 4; ++k) {
			if (k) w.add(", ");
			w.add(jsonNum(cv[k]));
		}
		w.add("], \"clearValueBits\": [");
		for (int k = 0; k < 4; ++k) {
			if (k) w.add(", ");
			w.add(jsonStr(hex32(fbits(cv[k]))));
		}
		w.add("]}"); w.add(i + 1 == actions.size() ? "\n" : ",\n");
	}
	w.add("  ],\n");

	// passes
	w.add("  \"passes\": [\n");
	for (size_t i = 0; i < passes.size(); ++i) {
		const auto& p = passes[i];
		w.add("    {\"ordinal\": "); w.add(std::to_string(p.ordinal));
		w.add(", \"label\": "); w.add(jsonStr(passLabel(p.pass)));
		w.add(", \"passEnum\": "); w.add(std::to_string(p.passEnum));
		w.add(", \"dispatch\": ["); w.add(std::to_string(f.dispatch[i].x)); w.add(", ");
		w.add(std::to_string(f.dispatch[i].y)); w.add(", ");
		w.add(std::to_string(f.dispatch[i].z)); w.add("], \"srv\": [");
		for (size_t j = 0; j < p.srv.size(); ++j) {
			if (j) w.add(", ");
			const int32_t id = static_cast<int32_t>(p.srv[j]);
			w.add("{\"slot\": "); w.add(std::to_string(j)); w.add(", \"resourceId\": ");
			w.add(std::to_string(id)); w.add(", \"resource\": "); w.add(jsonStr(identifierName(id)));
			w.add("}");
		}
		w.add("], \"uav\": [");
		for (size_t j = 0; j < p.uav.size(); ++j) {
			if (j) w.add(", ");
			const int32_t id = static_cast<int32_t>(p.uav[j]);
			w.add("{\"slot\": "); w.add(std::to_string(j)); w.add(", \"resourceId\": ");
			w.add(std::to_string(id)); w.add(", \"resource\": "); w.add(jsonStr(identifierName(id)));
			w.add("}");
		}
		w.add("], \"criterion\": \"dispatch\", \"tier\": \"A0\"}");
		w.add(i + 1 == passes.size() ? "\n" : ",\n");
	}
	w.add("  ],\n");

	// pingPong
	w.add("  \"pingPong\": {\"isOddFrame\": "); w.add(f.isOddFrame ? "true" : "false");
	w.add(", \"resourceFrameIndex\": "); w.add(std::to_string(f.resourceFrameIndex));
	w.add(", \"slots\": {");
	const std::pair<const char*, std::pair<int32_t, int32_t>> slots[] = {
		{"accumulation", {f.parity.accumulationSrv, f.parity.accumulationUav}},
		{"internal_upscaled_color",
			{f.parity.internalUpscaledSrv, f.parity.internalUpscaledUav}},
		{"luma_history", {f.parity.lumaHistorySrv, f.parity.lumaHistoryUav}},
		{"current_luma", {f.parity.currentLumaSrv, f.parity.currentLumaUav}},
		{"previous_luma", {f.parity.previousLumaSrv, f.parity.previousLumaUav}},
		{"intermediate_fp16x1",
			{f.parity.intermediateFp16x1Srv, f.parity.intermediateFp16x1Uav}}};
	for (size_t i = 0; i < 6; ++i) {
		if (i) w.add(", ");
		w.add(jsonStr(slots[i].first)); w.add(": {\"srvId\": ");
		w.add(std::to_string(slots[i].second.first)); w.add(", \"uavId\": ");
		w.add(std::to_string(slots[i].second.second)); w.add("}");
	}
	w.add("}},\n");

	// inputs（与 fsr_oracle spatial_static 同合成输入；sha 现场算）
	const auto colorBytes = makeColor(renderW, renderH);
	const auto depthBytes = makeDepth(renderW, renderH);
	const auto motionBytes = makeMotion(renderW, renderH);
	w.add("  \"inputs\": [\n");
	const struct { const char* name; const char* fmt; uint32_t bpp; const std::vector<uint8_t>* bytes; } ins[] = {
		{"color", "rgba16_sfloat", 8u, &colorBytes},
		{"depth", "r32_sfloat", 4u, &depthBytes},
		{"motion", "rg16_sfloat", 4u, &motionBytes}};
	for (size_t i = 0; i < 3; ++i) {
		w.add("    {\"name\": "); w.add(jsonStr(ins[i].name));
		w.add(", \"format\": "); w.add(jsonStr(ins[i].fmt));
		w.add(", \"width\": "); w.add(std::to_string(renderW));
		w.add(", \"height\": "); w.add(std::to_string(renderH));
		w.add(", \"bytesPerPixel\": "); w.add(std::to_string(ins[i].bpp));
		w.add(", \"sha256\": "); w.add(jsonStr(sha256Hex(*ins[i].bytes)));
		w.add("}"); w.add(i + 1 == 3 ? "\n" : ",\n");
	}
	w.add("  ],\n");

	// attachments + 占位 raw 落盘
	w.add("  \"attachments\": [\n");
	for (size_t i = 0; i < atts.size(); ++i) {
		auto& a = atts[i];
		a.file = std::string("raw_") + (i < 10 ? "000" : i < 100 ? "00" : "0")
			+ std::to_string(i) + "_" + sanitize(a.name) + ".bin";
		std::vector<uint8_t> payload(size_t(a.width) * a.height * a.bpp, 0u);
		const std::vector<uint8_t> container
			= encodeRaw(a.width, a.height, a.format, a.bpp, payload);
		if (!file_io::writeBytes(std::filesystem::path(outDir) / a.file, container))
			throw std::runtime_error("fsr_own_dump: 写 raw 失败: " + a.file);
		w.add("    {\"name\": "); w.add(jsonStr(a.name));
		w.add(", \"file\": "); w.add(jsonStr(a.file));
		w.add(", \"pass\": "); w.add(jsonStr(a.pass));
		w.add(", \"resource\": "); w.add(jsonStr(a.resource));
		w.add(", \"criterion\": "); w.add(jsonStr(a.criterion));
		w.add(", \"format\": "); w.add(jsonStr(a.format));
		w.add(", \"width\": "); w.add(std::to_string(a.width));
		w.add(", \"height\": "); w.add(std::to_string(a.height));
		w.add(", \"bytesPerPixel\": "); w.add(std::to_string(a.bpp));
		w.add(", \"sha256\": "); w.add(jsonStr(sha256Hex(container)));
		w.add(", \"tier\": \"UNVERIFIED\", \"unverified\": true, \"budget\": null}");
		w.add(i + 1 == atts.size() ? "\n" : ",\n");
	}
	w.add("  ]\n}\n");

	if (!file_io::writeText(std::filesystem::path(outDir) / "manifest.json", w.s))
		throw std::runtime_error("fsr_own_dump: 写 manifest 失败");
	std::cerr << "fsr_own_dump: out=" << outDir << " attachments=" << atts.size()
		<< " (content=unverified placeholder)\n";
	return 0;
}
