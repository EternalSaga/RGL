module;
// fsr_own_oracle_common —— 阶段 3 小步 E 自家 GPU oracle 夹具的**纯工具层**（dev-only，
// 不进交付路径、零设备）：命名映射 / KDXRAW01 容器 / SHA-256 / 合成输入 / manifest schema。
//
// ## 为什么单独一条缝（判据 = 输入输出类型，不是文件余量）
//
// 本模块吃纯值（枚举/标量/字节）吐纯值（JSON 文本 / raw 容器 / 合成输入字节），
// 不碰任何 Vulkan 句柄；`fsr_own_oracle` 主模块吃这些纯值并做设备/命令录制。两者失效
// 形态不同轴：本模块错 = manifest/raw schema 漂（imgqa 结构面或 SHA 红），主模块错 =
// GPU 执行/绑定/同步错（画面或 VVL 红）。
//
// ## schema 对齐（=`fsr-oracle-v1`，与阶段 2 vendor 夹具同 schema）
//
// 资源/动作/pass/pingPong/常量位/dispatch 位/输入 SHA 的 JSON 形态逐字段对齐
// `third_party/fsr/smoke/oracle_manifest.h`（本夹具数据源 = `upscale_types/params/tables`
// 的单源，不抄第二份表）；资源显示名/标识符名/pass 标签/动作类名与 vendor manifest 逐字
// 相同，`imgqa fsr-oracle` 才能按同名附件对拍。**附件 tier 诚实标注**（镜同 vendor
// oracle policy 的资源分档：离散资源 = LUT/默认常量/1×1 原子/frame info/SPD mips 恒 A0）：
//   · clear-state（清值动作快照）= `A0`（GPU 真实清值，离散逐位）；
//   · `prepare_inputs` 内容 = `A1`；final 四张共享图（含 `shared.upscaling_output`）= `A1`
//     （同表达式 fp32 逐位目标）；
//   · `luma_pyramid` / `shading_change_pyramid` 已实现内容：离散资源（SpdAtomicCounter/
//     FrameInfo/SpdMips）按 vendor policy 标 `A0`，其余（FarthestDepthMip1）标 `A1`；
//   · `shading_change` / `prepare_reactivity` / `luma_instability` 已实现内容按 vendor 参考
//     manifest 资源分档全 `A1`；
//   · `accumulate_sharpen` / `rcas` 与 `final/shared.upscaling_output` 已实现内容按 vendor
//     参考 manifest 均标 `A1`（全链 8 pass 真实数学；不再有 SKIP 层）。
//   · UNVERIFIED 分档语义保留：未来未实现层仍标 UNVERIFIED 由 imgqa 显式 SKIP（不计 PASS）。
//
// This file is part of the Knodax upscaler contract (阶段 3 自家上采样实现).
// Schema/constant layout derives from FidelityFX SDK v1.1.4 (commit c6efa6b) FSR3-upscaler
// host/resource tables (mirrored through `upscale_types/upscale_params/upscale_tables`).
//
// Copyright (C) 2024 Advanced Micro Devices, Inc.
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in
// all copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
// THE SOFTWARE.
export module fsr_own_oracle_common;

import kdxstd;
import file_io;
import upscale_types;
import upscale_params;
import upscale_tables;
import upscale_actions;

namespace Knodax {

// ── 名字映射（dev-only：vendor 标识符名/资源名只出现在本夹具，交付模块零 oracle 名字）──
export const char* ownIdentifierName(int32_t id)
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
	case UpscaleBinding::spdMipsLevel0:
	case UpscaleBinding::spdMipsLevel1:
	case UpscaleBinding::spdMipsLevel2:
	case UpscaleBinding::spdMipsLevel3:
	case UpscaleBinding::spdMipsLevel4:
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

export const char* ownResourceDisplayName(UpscaleBinding b)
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

export const char* ownPassLabel(UpscalePass p)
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

export const char* ownActionClassName(UpscaleActionClass c)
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

// ── KDXRAW01 容器（64B 头，布局逐字节同 kdx/base/core/raw_image.cppm 的 parseRawImageHeader）───
struct OwnRawHeader {
	char magic[8];
	uint32_t width;
	uint32_t height;
	uint32_t bytesPerPixel;
	uint32_t formatTagLen;
	char formatTag[24];
	uint64_t payloadBytes;
	uint64_t reserved;
};
static_assert(sizeof(OwnRawHeader) == 64, "KDXRAW01 头必须 64 字节");

export std::vector<uint8_t> encodeOwnRaw(uint32_t width, uint32_t height, std::string_view tag,
	uint32_t bpp, const uint8_t* payload, size_t payloadBytes)
{
	std::vector<uint8_t> out(64 + payloadBytes);
	OwnRawHeader h{};
	std::memcpy(h.magic, "KDXRAW01", 8);
	h.width = width;
	h.height = height;
	h.bytesPerPixel = bpp;
	h.formatTagLen = static_cast<uint32_t>(tag.size());
	std::memcpy(h.formatTag, tag.data(), tag.size());
	h.payloadBytes = static_cast<uint64_t>(width) * height * bpp;
	std::memcpy(out.data(), &h, sizeof(h));
	if (payloadBytes != 0)
		std::memcpy(out.data() + 64, payload, payloadBytes);
	return out;
}

/**
 * 解析 KDXRAW01 容器（与 `encodeOwnRaw` 对偶；只给 dev-only 夹具读回固定边界输入用）。
 * @return 成功时 meta = 头字段、payload = 负载字节；任何错 = 抛 std::runtime_error。
 */
export struct OwnRawFile {
	uint32_t width = 0;
	uint32_t height = 0;
	uint32_t bpp = 0;
	std::string format;
	std::vector<uint8_t> payload;
};
export OwnRawFile parseOwnRaw(const uint8_t* data, size_t size, std::string_view what);

OwnRawFile parseOwnRaw(const uint8_t* data, size_t size, std::string_view what)
{
	if (size < sizeof(OwnRawHeader))
		throw std::runtime_error(std::string{"fsr_own_oracle: "} + std::string{what}
			+ ": 小于 64B KDXRAW01 头");
	OwnRawHeader h{};
	std::memcpy(&h, data, sizeof(h));
	if (std::memcmp(h.magic, "KDXRAW01", 8) != 0)
		throw std::runtime_error(std::string{"fsr_own_oracle: "} + std::string{what}
			+ ": magic 不是 KDXRAW01");
	if (h.formatTagLen >= sizeof(h.formatTag))
		throw std::runtime_error(std::string{"fsr_own_oracle: "} + std::string{what}
			+ ": formatTagLen 越界");
	if (h.payloadBytes != uint64_t(h.width) * h.height * h.bytesPerPixel
		|| size - sizeof(OwnRawHeader) != h.payloadBytes)
		throw std::runtime_error(std::string{"fsr_own_oracle: "} + std::string{what}
			+ ": payloadBytes 与尺寸/文件长度不自洽");
	OwnRawFile out;
	out.width = h.width;
	out.height = h.height;
	out.bpp = h.bytesPerPixel;
	out.format.assign(h.formatTag, h.formatTagLen);
	out.payload.assign(data + sizeof(OwnRawHeader), data + size);
	return out;
}

export uint32_t ownFormatBpp(std::string_view tag)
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

uint32_t ownFloatBits(float v) { return std::bit_cast<uint32_t>(v); }
uint32_t ownIntBits(int32_t v) { return static_cast<uint32_t>(v); }

std::string ownHex32(uint32_t u)
{
	static const char* kHex = "0123456789abcdef";
	std::string s = "0x";
	for (int shift = 28; shift >= 0; shift -= 4)
		s.push_back(kHex[(u >> shift) & 0xfu]);
	return s;
}

export std::string ownJsonStr(std::string_view s)
{
	std::string out = "\"";
	for (char c : s) {
		if (c == '"' || c == '\\') out.push_back('\\');
		out.push_back(c);
	}
	out.push_back('"');
	return out;
}

std::string ownJsonNum(float v)
{
	if (v == -1.0f) return "-1";
	if (v == 0.0f) return "0";
	if (v == 1.0f) return "1";
	return std::to_string(v);
}

struct OwnWriter {
	std::string s;
	void add(std::string_view t) { s.append(t); }
};

// ── SHA-256（stdlib；与 oracle_format.h / kdx/base/core/raw_image.cppm 同算法）──────────────
struct OwnSha256 {
	uint32_t h[8];
	uint64_t len = 0;
	uint8_t buf[64] = {};
	size_t fill = 0;
	OwnSha256()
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

export std::string ownSha256Hex(const uint8_t* data, size_t size)
{
	OwnSha256 s;
	if (size != 0) s.update(data, size);
	return s.hex();
}
export std::string ownSha256Hex(const std::vector<uint8_t>& bytes)
{
	return ownSha256Hex(bytes.data(), bytes.size());
}

// ── 确定性合成输入（与 vendor smoke/fsr_oracle.cpp 同字节；输入 SHA 是 A0 判据）──────
export uint16_t ownFloatToHalf(float f)
{
	const uint32_t x = ownFloatBits(f);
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

void ownAppendHalf(std::vector<uint8_t>& out, float v)
{
	const uint16_t h = ownFloatToHalf(v);
	out.push_back(uint8_t(h & 0xff));
	out.push_back(uint8_t(h >> 8));
}
void ownAppendF32(std::vector<uint8_t>& out, float v)
{
	const uint32_t u = ownFloatBits(v);
	for (int i = 0; i < 4; ++i) out.push_back(uint8_t((u >> (8 * i)) & 0xff));
}

export enum class OwnInputMode { ContractProbe, Static, Moving, Temporal };

export std::vector<uint8_t> ownMakeColor(uint32_t w, uint32_t h, OwnInputMode mode)
{
	std::vector<uint8_t> out;
	out.reserve(size_t(w) * h * 8);
	for (uint32_t y = 0; y < h; ++y)
		for (uint32_t x = 0; x < w; ++x) {
			float r, g, b;
			if (mode == OwnInputMode::ContractProbe) {
				r = 0.25f; g = 0.5f; b = 0.75f;
			} else {
				const uint32_t pat = (x * 7 + y * 3) % 11;
				r = 0.05f + 0.5f * float(pat) / 10.0f;
				g = 0.10f + 0.4f * float((x * 3 + y * 5) % 13) / 12.0f;
				b = 0.15f + 0.3f * float((x + y * 2) % 7) / 6.0f;
			}
			ownAppendHalf(out, r); ownAppendHalf(out, g); ownAppendHalf(out, b);
			ownAppendHalf(out, 1.0f);
		}
	return out;
}

export std::vector<uint8_t> ownMakeDepth(uint32_t w, uint32_t h, OwnInputMode mode)
{
	std::vector<uint8_t> out;
	out.reserve(size_t(w) * h * 4);
	for (uint32_t y = 0; y < h; ++y)
		for (uint32_t x = 0; x < w; ++x) {
			const float d = (mode == OwnInputMode::ContractProbe)
				? 0.5f : 0.2f + 0.6f * float(x + y) / float(w + h);
			ownAppendF32(out, d);
		}
	return out;
}

export std::vector<uint8_t> ownMakeMotion(uint32_t w, uint32_t h, OwnInputMode mode)
{
	std::vector<uint8_t> out;
	out.reserve(size_t(w) * h * 4);
	for (uint32_t y = 0; y < h; ++y)
		for (uint32_t x = 0; x < w; ++x) {
			float mx = 0.0f, my = 0.0f;
			if (mode == OwnInputMode::ContractProbe) {
				mx = 8.0f; my = 0.0f;
			} else if (mode == OwnInputMode::Moving || mode == OwnInputMode::Temporal) {
				mx = 0.5f + 0.25f * float(x) / float(w);
				my = 0.25f + 0.125f * float(y) / float(h);
			}
			ownAppendHalf(out, mx);
			ownAppendHalf(out, my);
		}
	return out;
}

export std::string ownSanitize(const std::string& s)
{
	std::string out;
	bool prev = false;
	for (char ch : s) {
		const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z')
			|| (ch >= '0' && ch <= '9');
		if (ok) { out += ch; prev = false; }
		else if (!prev) { out += '_'; prev = true; }
	}
	while (!out.empty() && out.back() == '_') out.pop_back();
	return out;
}

std::string ownPad4(uint32_t v)
{
	static const char* kD = "0123456789";
	std::string s = "0000";
	for (int i = 3; i >= 0; --i) {
		s[static_cast<size_t>(i)] = kD[v % 10u];
		v /= 10u;
	}
	return s;
}

const UpscaleResourceSpec* ownFindResource(std::span<const UpscaleResourceSpec> all, int32_t id)
{
	for (const auto& r : all)
		if (static_cast<int32_t>(r.binding) == id)
			return &r;
	return nullptr;
}

// ── 附件元数据 + 名单（顺序 = vendor manifest `attachments` 数组序）───────────────────
export struct OwnAttachmentMeta {
	std::string name;
	std::string pass;
	std::string resource;
	std::string criterion;
	std::string format;
	uint32_t width = 0, height = 0, bpp = 0;
	int32_t physBinding = 0;
	uint32_t mip = 0;
	const char* tier = "UNVERIFIED";
};

export std::vector<OwnAttachmentMeta> ownBuildAttachmentMetas(const UpscaleFrame& f, uint32_t renderW,
	uint32_t renderH, uint32_t upscaleW, uint32_t upscaleH, bool firstExecution)
{
	const auto resources = upscaleResourceSpecs();
	const auto passes = upscalePassSpecs();
	const auto actions = upscaleActionSpecs();
	const UpscaleExtent maxRender{renderW, renderH};
	const UpscaleExtent maxUpscale{upscaleW, upscaleH};
	std::vector<OwnAttachmentMeta> atts;
	std::vector<std::string> seen;
	const auto add = [&](const std::string& pass, int32_t physId, uint32_t mip, const char* criterion,
						 const char* tier) {
		const UpscaleResourceSpec* spec = ownFindResource(resources, physId);
		if (spec == nullptr)
			throw std::runtime_error("fsr_own_oracle: 未知物理资源 id " + std::to_string(physId));
		const UpscaleExtent base = upscaleResolveResourceExtent(*spec, maxRender, maxUpscale);
		const std::string resName = ownResourceDisplayName(spec->binding);
		std::string baseName = pass + "/" + resName;
		if (mip != 0u) baseName += "@mip" + std::to_string(mip);
		std::string uniq = baseName;
		int seq = 1;
		while (std::any_of(seen.begin(), seen.end(), [&](const std::string& n) { return n == uniq; }))
			uniq = baseName + "#" + std::to_string(++seq);
		seen.push_back(uniq);
		OwnAttachmentMeta m;
		m.name = uniq;
		m.pass = pass;
		m.resource = resName;
		m.criterion = criterion;
		m.format = spec->formatTag;
		m.width = std::max(1u, base.width >> mip);
		m.height = std::max(1u, base.height >> mip);
		m.bpp = ownFormatBpp(spec->formatTag);
		m.physBinding = physId;
		m.mip = mip;
		m.tier = tier;
		atts.push_back(std::move(m));
	};
	// ① 清值动作快照（顺序 = 动作表；discard 无快照，同 vendor onJobEnd；只收本帧触发的动作）
	for (const auto& act : actions) {
		if (!upscaleActionTriggeredForFrame(act.actionClass, firstExecution,
				f.resetAccumulation))
			continue;
		if (act.discarded)
			continue;
		int32_t phys = static_cast<int32_t>(act.target);
		if (act.target == UpscaleBinding::accumulation)
			phys = upscaleResolveBindingId(act.target, true, f.parity);
		const UpscaleResourceSpec* spec = ownFindResource(resources, phys);
		uint32_t mips = 1u;
		if (spec != nullptr) {
			const UpscaleExtent ext = upscaleResolveResourceExtent(*spec, maxRender, maxUpscale);
			mips = upscaleResolveResourceMipCount(*spec, ext);
		}
		for (uint32_t mip = 0; mip < mips; ++mip)
			add(ownActionClassName(act.actionClass), phys, mip, "clear-state", "A0");
	}
	// ② 各 pass 的 UAV 内容快照（顺序 = pass 表 / uav 绑定序）
	// vendor policy 的离散资源分档（SpdAtomicCounter/FrameInfo/SpdMips 恒 A0）照抄到
	// 夹具侧：tier 不一致会直接被 imgqa fsr-oracle 判 FAIL，不能把它们一律标 A1。
	const auto isDiscreteResource = [](UpscaleBinding b) {
		switch (b) {
		case UpscaleBinding::spdAtomicCount:
		case UpscaleBinding::frameInfo:
		case UpscaleBinding::spdMipsLevel0:
		case UpscaleBinding::spdMipsLevel1:
		case UpscaleBinding::spdMipsLevel2:
		case UpscaleBinding::spdMipsLevel3:
		case UpscaleBinding::spdMipsLevel4:
		case UpscaleBinding::spdMipsLevel5: return true;
		default: return false;
		}
	};
	const auto passImplemented = [](UpscalePass p) {
		return p == UpscalePass::prepareInputs || p == UpscalePass::lumaPyramid
			|| p == UpscalePass::shadingChangePyramid || p == UpscalePass::shadingChange
			|| p == UpscalePass::prepareReactivity || p == UpscalePass::lumaInstability
			|| p == UpscalePass::accumulateSharpen || p == UpscalePass::rcas;
	};
	for (const auto& p : passes) {
		for (const auto uv : p.uav) {
			int32_t phys = upscaleResolveBindingId(uv, false, f.parity);
			uint32_t mip = 0u;
			if (uv >= UpscaleBinding::spdMipsLevel0 && uv <= UpscaleBinding::spdMipsLevel5)
				mip = static_cast<uint32_t>(static_cast<int32_t>(uv)
					- static_cast<int32_t>(UpscaleBinding::spdMipsLevel0));
			const bool implemented = passImplemented(p.pass);
			const char* tier = !implemented ? "UNVERIFIED"
				: (isDiscreteResource(uv) ? "A0" : "A1");
			add(ownPassLabel(p.pass), phys, mip, "content", tier);
		}
	}
	// ③ final 共享图（顺序 = shared.upscaling_output / dilatedDepth / dilatedMotionVectors / recon）
	add("final", static_cast<int32_t>(UpscaleBinding::upscaledOutput), 0u, "content", "A1");
	add("final", static_cast<int32_t>(UpscaleBinding::dilatedDepth), 0u, "content", "A1");
	add("final", static_cast<int32_t>(UpscaleBinding::dilatedMotionVectors), 0u, "content", "A1");
	add("final", static_cast<int32_t>(UpscaleBinding::reconstructedPrevNearestDepth), 0u, "content",
		"A1");
	return atts;
}

// ── manifest 写出（同 schema `fsr-oracle-v1`）───────────────────────────────────────────
export struct OwnDeviceFacts {
	std::string name;
	uint32_t vendorId = 0, deviceId = 0, deviceType = 0, apiVersion = 0, driverVersion = 0;
	uint32_t vendorIndex = 0;
};

export struct OwnInputRec {
	std::string name, format;
	uint32_t width = 0, height = 0, bpp = 0;
	std::string sha256;
};

export struct OwnAttachmentRaw {
	std::string name;  ///< 对应 OwnAttachmentMeta::name
	std::vector<uint8_t> payload;  ///< 紧排 payload（width*height*bpp）
};

export struct OwnManifestParams {
	OwnDeviceFacts device;
	std::string scenario;
	bool nonBitExact = false;
	/// 阶段 3 小步 L：fp16 部署排列（`-DKDX_UPSCALE_FP16` 编出的 8 枚 SPV）manifest 元数据。
	/// fp32 默认（false）保持原字符串逐字节不变。
	bool fp16 = false;
	uint32_t dumpFrame = 0;  ///< 被 dump 的帧号（同 vendor manifest `frame`）
	bool firstExecution = false;  ///< dump 帧是否上下文首帧（动作过滤）
	uint32_t renderW = 0, renderH = 0, upscaleW = 0, upscaleH = 0;
	UpscaleDispatchDesc dispatch;
	UpscaleFrame frame;
	std::vector<OwnInputRec> inputs;
	std::vector<OwnAttachmentMeta> attachments;
	std::vector<OwnAttachmentRaw> raws;
};

void ownEmitBits(OwnWriter& w, const char* key,
	const std::vector<std::pair<std::string, uint32_t>>& v)
{
	w.add("  "); w.add(ownJsonStr(key)); w.add(": {");
	for (size_t i = 0; i < v.size(); ++i) {
		if (i) w.add(", ");
		w.add(ownJsonStr(v[i].first)); w.add(": "); w.add(ownJsonStr(ownHex32(v[i].second)));
	}
	w.add("},\n");
}

export bool ownWriteRunDir(const std::string& outDir, const OwnManifestParams& m)
{
	std::error_code ec;
	std::filesystem::remove_all(outDir, ec);
	std::filesystem::create_directories(outDir, ec);
	OwnWriter w;
	w.add("{\n  \"schema\": \"fsr-oracle-v1\",\n");
	if (m.fp16) {
		w.add("  \"capsOverride\": \"own-fp16-nonlut\",\n");
		w.add("  \"implementation\": \"fsr-own (fp16 deployment permutation: local half "
			  "history sampling, non-LUT; dev-only GPU oracle fixture)\",\n");
	} else {
		w.add("  \"capsOverride\": \"own-fp32-nonlut\",\n");
		w.add("  \"implementation\": \"fsr-own (fp32 analytic, non-LUT; dev-only GPU oracle "
			  "fixture)\",\n");
	}
	w.add("  \"device\": {\"name\": "); w.add(ownJsonStr(m.device.name));
	w.add(", \"vendorId\": "); w.add(std::to_string(m.device.vendorId));
	w.add(", \"deviceId\": "); w.add(std::to_string(m.device.deviceId));
	w.add(", \"deviceType\": "); w.add(std::to_string(m.device.deviceType));
	w.add(", \"apiVersion\": "); w.add(std::to_string(m.device.apiVersion));
	w.add(", \"driverVersion\": "); w.add(std::to_string(m.device.driverVersion));
	w.add(", \"vendorIndex\": "); w.add(std::to_string(m.device.vendorIndex));
	w.add("},\n");
	// permutation 与 vendor fp32 非 LUT 参考表同值（imgqa 同排列前置；本实现无 wave 分支，
	// waveLaneMin/Max=16/32 是该参考表的排列声明）。
	w.add("  \"permutation\": {\"hdr\": true, \"lowResMotionVectors\": true, "
		  "\"jitterCancellation\": false, \"depthInverted\": false, \"depthInfinite\": false, "
		  "\"sharpen\": true, \"useLut\": false, \"fp16\": ");
	w.add(m.fp16 ? "true" : "false");
	w.add(", \"wave64\": false, \"canForceWave64\": false, \"rawContextFlags\": 257, "
		  "\"maxShaderModel\": 0, \"waveLaneMin\": 16, \"waveLaneMax\": 32},\n");
	w.add("  \"scenario\": "); w.add(ownJsonStr(m.scenario));
	w.add(",\n  \"policy\": \"own\",\n  \"tier\": \"MIXED\",\n");
	w.add("  \"sectionTiers\": {\"resources\": \"A0\", \"actions\": \"A0\", \"passes\": \"A0\", "
		  "\"pingPong\": \"A0\", \"constantsBits\": \"A0\", \"spdBits\": \"A0\", "
		  "\"rcasBits\": \"A0\", \"dispatchBits\": \"A0\", \"inputs\": \"A0\", "
		  "\"frame-phase\": \"A0\"},\n");
	w.add("  \"nonBitExact\": "); w.add(m.nonBitExact ? "true" : "false");
	w.add(",\n  \"frame\": "); w.add(std::to_string(m.dumpFrame)); w.add(",\n");
	const UpscaleConstants& c = m.frame.constants;
	w.add("  \"frameIndex\": "); w.add(ownJsonNum(c.frameIndex));
	w.add(", \"frameIndexBits\": "); w.add(ownJsonStr(ownHex32(ownFloatBits(c.frameIndex))));
	w.add(",\n  \"resourceFrameIndex\": "); w.add(std::to_string(m.frame.resourceFrameIndex));
	w.add(",\n  \"reset\": "); w.add(m.dispatch.reset ? "true" : "false");
	w.add(", \"resetAccumulation\": "); w.add(m.frame.resetAccumulation ? "true" : "false");
	w.add(", \"enableSharpening\": "); w.add(m.frame.tunables.enableSharpening ? "true" : "false");
	w.add(",\n  \"renderSize\": ["); w.add(std::to_string(m.renderW)); w.add(", ");
	w.add(std::to_string(m.renderH)); w.add("],\n  \"upscaleSize\": [");
	w.add(std::to_string(m.upscaleW)); w.add(", "); w.add(std::to_string(m.upscaleH));
	w.add("],\n");

	std::vector<std::pair<std::string, uint32_t>> disp{
		{"jitterOffset.x", ownFloatBits(m.dispatch.jitterOffset[0])},
		{"jitterOffset.y", ownFloatBits(m.dispatch.jitterOffset[1])},
		{"motionVectorScale.x", ownFloatBits(m.dispatch.motionVectorScale[0])},
		{"motionVectorScale.y", ownFloatBits(m.dispatch.motionVectorScale[1])},
		{"sharpness", ownFloatBits(m.frame.tunables.sharpness)},
		{"frameTimeDelta", ownFloatBits(m.dispatch.frameTimeDelta)},
		{"preExposure", ownFloatBits(m.dispatch.preExposure)},
		{"cameraNear", ownFloatBits(m.dispatch.cameraNear)},
		{"cameraFar", ownFloatBits(m.dispatch.cameraFar)},
		{"cameraFovAngleVertical", ownFloatBits(m.dispatch.cameraFovAngleVertical)},
		{"viewSpaceToMetersFactor", ownFloatBits(m.dispatch.viewSpaceToMetersFactor)},
		{"renderSize.width", m.renderW},
		{"renderSize.height", m.renderH},
		{"upscaleSize.width", m.upscaleW},
		{"upscaleSize.height", m.upscaleH},
		{"flags", m.dispatch.flags},
		{"enableSharpening", m.frame.tunables.enableSharpening ? 1u : 0u},
		{"reset", m.dispatch.reset ? 1u : 0u}};
	ownEmitBits(w, "dispatchBits", disp);

	std::vector<std::pair<std::string, uint32_t>> cb{
		{"renderSize[0]", ownIntBits(c.renderSize[0])},
		{"renderSize[1]", ownIntBits(c.renderSize[1])},
		{"previousFrameRenderSize[0]", ownIntBits(c.previousFrameRenderSize[0])},
		{"previousFrameRenderSize[1]", ownIntBits(c.previousFrameRenderSize[1])},
		{"upscaleSize[0]", ownIntBits(c.upscaleSize[0])},
		{"upscaleSize[1]", ownIntBits(c.upscaleSize[1])},
		{"previousFrameUpscaleSize[0]", ownIntBits(c.previousFrameUpscaleSize[0])},
		{"previousFrameUpscaleSize[1]", ownIntBits(c.previousFrameUpscaleSize[1])},
		{"maxRenderSize[0]", ownIntBits(c.maxRenderSize[0])},
		{"maxRenderSize[1]", ownIntBits(c.maxRenderSize[1])},
		{"maxUpscaleSize[0]", ownIntBits(c.maxUpscaleSize[0])},
		{"maxUpscaleSize[1]", ownIntBits(c.maxUpscaleSize[1])},
		{"deviceToViewDepth[0]", ownFloatBits(c.deviceToViewDepth[0])},
		{"deviceToViewDepth[1]", ownFloatBits(c.deviceToViewDepth[1])},
		{"deviceToViewDepth[2]", ownFloatBits(c.deviceToViewDepth[2])},
		{"deviceToViewDepth[3]", ownFloatBits(c.deviceToViewDepth[3])},
		{"jitterOffset[0]", ownFloatBits(c.jitterOffset[0])},
		{"previousFrameJitterOffset[0]", ownFloatBits(c.previousFrameJitterOffset[0])},
		{"motionVectorScale[0]", ownFloatBits(c.motionVectorScale[0])},
		{"downscaleFactor[0]", ownFloatBits(c.downscaleFactor[0])},
		{"motionVectorJitterCancellation[0]", ownFloatBits(c.motionVectorJitterCancellation[0])},
		{"jitterOffset[1]", ownFloatBits(c.jitterOffset[1])},
		{"previousFrameJitterOffset[1]", ownFloatBits(c.previousFrameJitterOffset[1])},
		{"motionVectorScale[1]", ownFloatBits(c.motionVectorScale[1])},
		{"downscaleFactor[1]", ownFloatBits(c.downscaleFactor[1])},
		{"motionVectorJitterCancellation[1]", ownFloatBits(c.motionVectorJitterCancellation[1])},
		{"tanHalfFOV", ownFloatBits(c.tanHalfFOV)},
		{"jitterPhaseCount", ownFloatBits(c.jitterPhaseCount)},
		{"deltaTime", ownFloatBits(c.deltaTime)},
		{"deltaPreExposure", ownFloatBits(c.deltaPreExposure)},
		{"viewSpaceToMetersFactor", ownFloatBits(c.viewSpaceToMetersFactor)},
		{"frameIndex", ownFloatBits(c.frameIndex)},
		{"velocityFactor", ownFloatBits(c.velocityFactor)},
		{"reactivenessScale", ownFloatBits(c.reactivenessScale)},
		{"shadingChangeScale", ownFloatBits(c.shadingChangeScale)},
		{"accumulationAddedPerFrame", ownFloatBits(c.accumulationAddedPerFrame)},
		{"minDisocclusionAccumulation", ownFloatBits(c.minDisocclusionAccumulation)}};
	ownEmitBits(w, "constantsBits", cb);

	std::vector<std::pair<std::string, uint32_t>> spd{
		{"mips", m.frame.spd.mips},
		{"numworkGroups", m.frame.spd.numworkGroups},
		{"workGroupOffset[0]", m.frame.spd.workGroupOffset[0]},
		{"workGroupOffset[1]", m.frame.spd.workGroupOffset[1]},
		{"renderSize[0]", m.frame.spd.renderSize[0]},
		{"renderSize[1]", m.frame.spd.renderSize[1]}};
	ownEmitBits(w, "spdBits", spd);
	std::vector<std::pair<std::string, uint32_t>> rcas{
		{"rcasConfig[0]", m.frame.rcas.rcasConfig[0]},
		{"rcasConfig[1]", m.frame.rcas.rcasConfig[1]},
		{"rcasConfig[2]", m.frame.rcas.rcasConfig[2]},
		{"rcasConfig[3]", m.frame.rcas.rcasConfig[3]}};
	ownEmitBits(w, "rcasBits", rcas);

	const auto resources = upscaleResourceSpecs();
	const auto passes = upscalePassSpecs();
	const auto actions = upscaleActionSpecs();
	const UpscaleExtent maxRender{m.renderW, m.renderH};
	const UpscaleExtent maxUpscale{m.upscaleW, m.upscaleH};

	// resources
	w.add("  \"resources\": [\n");
	for (size_t i = 0; i < resources.size(); ++i) {
		const auto& r = resources[i];
		const UpscaleExtent ext = upscaleResolveResourceExtent(r, maxRender, maxUpscale);
		const uint32_t mips = upscaleResolveResourceMipCount(r, ext);
		const std::string nam = ownResourceDisplayName(r.binding);
		const std::string ident = r.shared ? nam
			: std::string(ownIdentifierName(static_cast<int32_t>(r.binding)));
		w.add("    {\"name\": "); w.add(ownJsonStr(nam));
		w.add(", \"identifierId\": "); w.add(r.shared ? "-1"
			: std::to_string(static_cast<int>(r.binding)));
		w.add(", \"identifier\": "); w.add(ownJsonStr(ident));
		w.add(", \"ffxFormat\": "); w.add(std::to_string(static_cast<int32_t>(r.surfaceFormat)));
		w.add(", \"format\": "); w.add(ownJsonStr(r.formatTag));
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

	// actions（只发本帧触发的动作，顺序 = 动作表序 = vendor 调度序）
	std::vector<const UpscaleActionSpec*> triggeredActions;
	for (const auto& a : actions)
		if (upscaleActionTriggeredForFrame(a.actionClass, m.firstExecution,
				m.frame.resetAccumulation))
			triggeredActions.push_back(&a);
	w.add("  \"actions\": [\n");
	for (size_t i = 0; i < triggeredActions.size(); ++i) {
		const auto& a = *triggeredActions[i];
		int32_t phys = static_cast<int32_t>(a.target);
		if (a.target == UpscaleBinding::accumulation)
			phys = upscaleResolveBindingId(a.target, true, m.frame.parity);
		float cv[4] = {a.clearValue[0], a.clearValue[1], a.clearValue[2], a.clearValue[3]};
		if (a.actionClass == UpscaleActionClass::clearReconstructedDepth) {
			const float v = upscaleReconstructedDepthClear(false);
			cv[0] = cv[1] = cv[2] = cv[3] = v;
		}
		w.add("    {\"class\": "); w.add(std::to_string(static_cast<int>(a.actionClass)));
		w.add(", \"className\": "); w.add(ownJsonStr(ownActionClassName(a.actionClass)));
		w.add(", \"resourceId\": "); w.add(std::to_string(phys));
		w.add(", \"resource\": "); w.add(ownJsonStr(ownIdentifierName(phys)));
		w.add(", \"discarded\": "); w.add(a.discarded ? "true" : "false");
		w.add(", \"tier\": \"A0\", \"clearValue\": [");
		for (int k = 0; k < 4; ++k) {
			if (k) w.add(", ");
			w.add(ownJsonNum(cv[k]));
		}
		w.add("], \"clearValueBits\": [");
		for (int k = 0; k < 4; ++k) {
			if (k) w.add(", ");
			w.add(ownJsonStr(ownHex32(ownFloatBits(cv[k]))));
		}
		w.add("]}");
		w.add(i + 1 == triggeredActions.size() ? "\n" : ",\n");
	}
	w.add("  ],\n");

	// passes
	w.add("  \"passes\": [\n");
	for (size_t i = 0; i < passes.size(); ++i) {
		const auto& p = passes[i];
		w.add("    {\"ordinal\": "); w.add(std::to_string(p.ordinal));
		w.add(", \"label\": "); w.add(ownJsonStr(ownPassLabel(p.pass)));
		w.add(", \"passEnum\": "); w.add(std::to_string(p.passEnum));
		w.add(", \"dispatch\": ["); w.add(std::to_string(m.frame.dispatch[i].x)); w.add(", ");
		w.add(std::to_string(m.frame.dispatch[i].y)); w.add(", ");
		w.add(std::to_string(m.frame.dispatch[i].z)); w.add("], \"srv\": [");
		for (size_t j = 0; j < p.srv.size(); ++j) {
			if (j) w.add(", ");
			const int32_t id = static_cast<int32_t>(p.srv[j]);
			w.add("{\"slot\": "); w.add(std::to_string(j));
			w.add(", \"resourceId\": "); w.add(std::to_string(id));
			w.add(", \"resource\": "); w.add(ownJsonStr(ownIdentifierName(id))); w.add("}");
		}
		w.add("], \"uav\": [");
		for (size_t j = 0; j < p.uav.size(); ++j) {
			if (j) w.add(", ");
			const int32_t id = static_cast<int32_t>(p.uav[j]);
			w.add("{\"slot\": "); w.add(std::to_string(j));
			w.add(", \"resourceId\": "); w.add(std::to_string(id));
			w.add(", \"resource\": "); w.add(ownJsonStr(ownIdentifierName(id))); w.add("}");
		}
		w.add("], \"criterion\": \"dispatch\", \"tier\": \"A0\"}");
		w.add(i + 1 == passes.size() ? "\n" : ",\n");
	}
	w.add("  ],\n");

	// pingPong
	w.add("  \"pingPong\": {\"isOddFrame\": ");
	w.add(m.frame.isOddFrame ? "true" : "false");
	w.add(", \"resourceFrameIndex\": "); w.add(std::to_string(m.frame.resourceFrameIndex));
	w.add(", \"slots\": {");
	const std::pair<const char*, std::pair<int32_t, int32_t>> slots[] = {
		{"accumulation", {m.frame.parity.accumulationSrv, m.frame.parity.accumulationUav}},
		{"internal_upscaled_color",
			{m.frame.parity.internalUpscaledSrv, m.frame.parity.internalUpscaledUav}},
		{"luma_history", {m.frame.parity.lumaHistorySrv, m.frame.parity.lumaHistoryUav}},
		{"current_luma", {m.frame.parity.currentLumaSrv, m.frame.parity.currentLumaUav}},
		{"previous_luma", {m.frame.parity.previousLumaSrv, m.frame.parity.previousLumaUav}},
		{"intermediate_fp16x1",
			{m.frame.parity.intermediateFp16x1Srv, m.frame.parity.intermediateFp16x1Uav}}};
	for (size_t i = 0; i < 6; ++i) {
		if (i) w.add(", ");
		w.add(ownJsonStr(slots[i].first)); w.add(": {\"srvId\": ");
		w.add(std::to_string(slots[i].second.first)); w.add(", \"uavId\": ");
		w.add(std::to_string(slots[i].second.second)); w.add("}");
	}
	w.add("}},\n");

	// inputs
	w.add("  \"inputs\": [\n");
	for (size_t i = 0; i < m.inputs.size(); ++i) {
		const auto& in = m.inputs[i];
		w.add("    {\"name\": "); w.add(ownJsonStr(in.name));
		w.add(", \"format\": "); w.add(ownJsonStr(in.format));
		w.add(", \"width\": "); w.add(std::to_string(in.width));
		w.add(", \"height\": "); w.add(std::to_string(in.height));
		w.add(", \"bytesPerPixel\": "); w.add(std::to_string(in.bpp));
		w.add(", \"sha256\": "); w.add(ownJsonStr(in.sha256));
		w.add("}"); w.add(i + 1 == m.inputs.size() ? "\n" : ",\n");
	}
	w.add("  ],\n");

	// attachments（raw 落盘：容器 + manifest sha）
	w.add("  \"attachments\": [\n");
	for (size_t i = 0; i < m.attachments.size(); ++i) {
		const auto& meta = m.attachments[i];
		const OwnAttachmentRaw* raw = nullptr;
		for (const auto& r : m.raws)
			if (r.name == meta.name) {
				raw = &r;
				break;
			}
		std::vector<uint8_t> payload;
		if (raw != nullptr)
			payload = raw->payload;
		else
			payload.assign(size_t(meta.width) * meta.height * meta.bpp, 0u);
		const std::vector<uint8_t> container = encodeOwnRaw(meta.width, meta.height, meta.format,
			meta.bpp, payload.data(), payload.size());
		const std::string file = std::string("raw_") + ownPad4(static_cast<uint32_t>(i)) + "_"
			+ ownSanitize(meta.name) + ".bin";
		if (!file_io::writeBytes(std::filesystem::path(outDir) / file, container))
			return false;
		w.add("    {\"name\": "); w.add(ownJsonStr(meta.name));
		w.add(", \"file\": "); w.add(ownJsonStr(file));
		w.add(", \"pass\": "); w.add(ownJsonStr(meta.pass));
		w.add(", \"resource\": "); w.add(ownJsonStr(meta.resource));
		w.add(", \"criterion\": "); w.add(ownJsonStr(meta.criterion));
		w.add(", \"format\": "); w.add(ownJsonStr(meta.format));
		w.add(", \"width\": "); w.add(std::to_string(meta.width));
		w.add(", \"height\": "); w.add(std::to_string(meta.height));
		w.add(", \"bytesPerPixel\": "); w.add(std::to_string(meta.bpp));
		w.add(", \"sha256\": "); w.add(ownJsonStr(ownSha256Hex(container)));
		w.add(", \"tier\": "); w.add(ownJsonStr(meta.tier));
		if (std::string_view(meta.tier) == "UNVERIFIED")
			w.add(", \"unverified\": true");
		w.add(", \"budget\": null}");
		w.add(i + 1 == m.attachments.size() ? "\n" : ",\n");
	}
	w.add("  ]\n}\n");
	if (!file_io::writeText(std::filesystem::path(outDir) / "manifest.json", w.s))
		return false;
	return true;
}

}  // namespace Knodax
