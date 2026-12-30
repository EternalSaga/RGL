// fsr_own_contract_num —— 自家输入契约探针的**纯数值编码工具**（dev-only，零 Vulkan 句柄）。
//
// 判据边界：只做 IEEE half/f32 位编解码与字节追加（与 vendor fsr_smoke 的 halfToFloat 同
// 口径，stdlib-only），不持有设备/图像。拆出本模块的缝 = 输入输出类型（纯字节 ↔ 数值）。

export module fsr_own_contract_num;

import kdxstd;

namespace Knodax {

export float halfToFloat(uint16_t h)
{
	const uint32_t sign = uint32_t(h & 0x8000u) << 16;
	const uint32_t exp = (h >> 10) & 0x1Fu;
	const uint32_t man = h & 0x3FFu;
	uint32_t bits = 0;
	if (exp == 0) {
		if (man == 0)
			bits = sign;
		else {
			uint32_t e = 0;
			uint32_t m = man;
			while ((m & 0x400u) == 0u) {
				m <<= 1;
				++e;
			}
			m &= 0x3FFu;
			bits = sign | ((127u - 15u - e) << 23) | (m << 13);
		}
	} else if (exp == 0x1F) {
		bits = sign | 0x7F800000u | (man << 13);
	} else {
		bits = sign | ((exp + 112u) << 23) | (man << 13);
	}
	float f = 0.0f;
	std::memcpy(&f, &bits, sizeof(f));
	return f;
}

export uint16_t floatToHalf(float f)
{
	uint32_t bits = 0;
	std::memcpy(&bits, &f, sizeof(bits));
	const uint32_t sign = (bits >> 16) & 0x8000u;
	int32_t exp = static_cast<int32_t>((bits >> 23) & 0xFFu) - 127 + 15;
	uint32_t man = bits & 0x7FFFFFu;
	if (exp <= 0) {
		if (exp < -10)
			return static_cast<uint16_t>(sign);
		man |= 0x800000u;
		const int shift = 14 - exp;
		uint32_t m = man >> shift;
		if (((man >> (shift - 1)) & 1u) != 0u)
			++m;
		return static_cast<uint16_t>(sign | m);
	}
	if (exp >= 31)
		return static_cast<uint16_t>(sign | 0x7C00u);
	uint32_t m = man >> 13;
	if ((man & 0x1000u) != 0u)
		++m;
	if (m == 0x400u) {
		m = 0;
		++exp;
	}
	if (exp >= 31)
		return static_cast<uint16_t>(sign | 0x7C00u);
	return static_cast<uint16_t>(sign | (static_cast<uint32_t>(exp) << 10) | m);
}

export void appendHalf(std::vector<uint8_t>& out, float v)
{
	const uint16_t h = floatToHalf(v);
	out.push_back(static_cast<uint8_t>(h & 0xffu));
	out.push_back(static_cast<uint8_t>(h >> 8));
}

export void appendF32(std::vector<uint8_t>& out, float v)
{
	uint32_t u = 0;
	std::memcpy(&u, &v, sizeof(u));
	for (int i = 0; i < 4; ++i)
		out.push_back(static_cast<uint8_t>((u >> (8 * i)) & 0xffu));
}

export float f32BitsToFloat(uint32_t u)
{
	float f = 0.0f;
	std::memcpy(&f, &u, sizeof(f));
	return f;
}

/** 固定 6 位小数的确定性格式化（std::to_string(float) 即 6 位定点，负零归一为 0）。 */
export std::string fmt6(float v)
{
	if (std::fabs(v) < 0.0000005f)
		v = 0.0f;
	return std::to_string(v);
}

}  // namespace Knodax
