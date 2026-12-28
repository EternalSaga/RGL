module;
#include <fmt/format.h>
/**
 * file_sha1 —— SHA1（FIPS 180-1）的引擎侧出口（kdxbase，纯 CPU、零设备、零 Vulkan）。
 *
 * ## 这条缝的判据（职责，不是"哪个文件有空位"）
 * 输入是一段字节或一个路径，输出是 40 字符小写 hex，没有别的：不查缓存、不认资产、
 * 不管 glb 是什么。唯一的消费者是地形导入（`mesh_terrain_io` 拿它核对 sidecar 的
 * `mesh_hash`），但"算一份字节的 SHA1"本身不认识地形，所以住 kdxbase 而不是 game 层。
 *
 * ## 为什么是**第二份** SHA1 实现（tools/meshlet_pack/sha1.cpp 是第一份）
 * 那份是构建期工具的 stdlib-only 副本（它不链 kdxbase，AGENTS「工具语言」那条把它留在
 * C++ + 手写哈希）。两份共存是**有意的**，代价由测试付：本模块的已知答案向量
 * （空串 / "abc" / 一条 64 字节跨界长输入，全取 FIPS 180-1 与 RFC 3174 的公开向量）
 * 把算法钉死 ⟹ 任何一份被改坏都会撞上"同一个输入两个 hex"这种一眼可判的矛盾，
 * 而不是靠人记得同步。**不许**为了去重去让工具链 kdxbase（那会把 vcpkg fmt 拖进 meshlet_pack），
 * 也**不许**在这里改成调用工具那份（工具不在库的链接闭包里）。
 *
 * ## 算法逐字移植，但**不是逐字节复制**
 * 状态机（init/update/finish）与压缩函数照 `tools/meshlet_pack/sha1.cpp` 的标准伪码走，
 * 改成模块内的匿名 namespace + `uint8_t`/`uint32_t` 由 kdxstd 提供；填充那段保留了
 * 「先 update(0x80) 再补零到 bufLen==56 再写 8 字节大端位长」的原样写法——它看着绕，
 * 但跨块边界（56..63 字节）时只有这一条路径是对的，简化它会静默算错长输入的哈希。
 *
 * 判据 = tests/test_mesh_terrain_io.cppm 的「file_sha1 已知答案」三条 + 文件正反各一条。
 */
export module file_sha1;

import kdxstd;
import vkerror;

namespace Knodax {

namespace {

/** 循环左移（SHA1 里唯一的位运算原语）。 */
uint32_t rotateLeft(uint32_t value, int bits) {
	return (value << bits) | (value >> (32 - bits));
}

/** 64 字节块的压缩函数：80 个扩展字 + 四段轮函数（每段 20 轮）。 */
void compressBlock(uint32_t state[5], const uint8_t block[64]) {
	uint32_t w[80];
	for (int i = 0; i < 16; ++i) {
		w[i] = (uint32_t(block[i * 4]) << 24) | (uint32_t(block[i * 4 + 1]) << 16)
			| (uint32_t(block[i * 4 + 2]) << 8) | uint32_t(block[i * 4 + 3]);
	}
	for (int i = 16; i < 80; ++i)
		w[i] = rotateLeft(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);

	uint32_t a = state[0], b = state[1], c = state[2], d = state[3], e = state[4];
	for (int i = 0; i < 80; ++i) {
		uint32_t f, k;
		if (i < 20) { f = (b & c) | (~b & d); k = 0x5A827999; }
		else if (i < 40) { f = b ^ c ^ d; k = 0x6ED9EBA1; }
		else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDC; }
		else { f = b ^ c ^ d; k = 0xCA62C1D6; }
		const uint32_t tmp = rotateLeft(a, 5) + f + e + k + w[i];
		e = d; d = c; c = rotateLeft(b, 30); b = a; a = tmp;
	}
	state[0] += a; state[1] += b; state[2] += c; state[3] += d; state[4] += e;
}

/** 流式状态：分块喂，调用方不需要常驻整份数据（mesh 可能几百 MB）。 */
struct Sha1State {
	uint32_t words[5] = {0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u, 0xC3D2E1F0u};
	uint64_t bitLength = 0;      ///< 已喂入的**总位长**（填充时按大端写进尾部）
	uint8_t buffer[64] = {};     ///< 不足一块的残留
	size_t buffered = 0;         ///< 残留字节数
};

/** 喂入一段字节：先补满上一块，再整块直通，最后留不满一块的残留给下次调用。 */
void sha1Update(Sha1State& state, const uint8_t* data, size_t length) {
	state.bitLength += uint64_t(length) * 8;
	if (state.buffered) {  // 先补满上一块（半块状态只在跨次调用时出现）
		const size_t take = std::min(length, size_t(64) - state.buffered);
		std::memcpy(state.buffer + state.buffered, data, take);
		state.buffered += take;
		data += take;
		length -= take;
		if (state.buffered == 64) {
			compressBlock(state.words, state.buffer);
			state.buffered = 0;
		}
	}
	while (length >= 64) {  // 整块直通，不复制
		compressBlock(state.words, data);
		data += 64;
		length -= 64;
	}
	if (length) {  // 留最后一块不满的部分给下一次调用（或 finish 的填充）
		std::memcpy(state.buffer, data, length);
		state.buffered = length;
	}
}

/** 填充 + 输出 20 字节摘要（顺序大端，与 FIPS 180-1 的 H0..H4 一致）。 */
void sha1Finish(Sha1State& state, uint8_t out[20]) {
	const uint64_t bits = state.bitLength;  // 位长必须在任何填充字节计入前取走
	uint8_t pad = 0x80;
	sha1Update(state, &pad, 1);
	pad = 0;
	while (state.buffered != 56)
		sha1Update(state, &pad, 1);
	uint8_t lengthBe[8];
	for (int i = 0; i < 8; ++i)
		lengthBe[i] = uint8_t(bits >> (56 - i * 8));
	sha1Update(state, lengthBe, 8);
	for (int i = 0; i < 5; ++i)
		for (int j = 0; j < 4; ++j)
			out[i * 4 + j] = uint8_t(state.words[i] >> (24 - j * 8));
}

/** 20 字节摘要 → 40 字符小写 hex（与 mesh_hash / git 风格的 hex 口径一致）。 */
std::string digestToHex(const uint8_t digest[20]) {
	static constexpr char kHex[] = "0123456789abcdef";
	std::string out(40, '\0');
	for (int i = 0; i < 20; ++i) {
		out[size_t(i) * 2] = kHex[digest[i] >> 4];
		out[size_t(i) * 2 + 1] = kHex[digest[i] & 0xF];
	}
	return out;
}

}  // namespace

/**
 * 一段内存的 SHA1（小写 hex，40 字符）。
 * 已知答案 = FIPS 180-1 / RFC 3174 的公开向量："" ⟹ da39a3ee…0709、"abc" ⟹ a9993e36…d89d。
 */
export std::string sha1Hex(std::string_view data) {
	Sha1State state;
	sha1Update(state, reinterpret_cast<const uint8_t*>(data.data()), data.size());
	uint8_t digest[20];
	sha1Finish(state, digest);
	return digestToHex(digest);
}

/**
 * 整个文件的 SHA1（小写 hex）：64KiB 分块流式读，不把整份文件常驻内存。
 * 打不开 / 中途读错 = Error(ConfigLoadFailed)，message 点名路径（调用方决定是不是致命）。
 * 空文件是合法输入（= 空串向量），不当成错误。
 */
export std::expected<std::string, Error> sha1HexOfFile(std::string_view path) {
	std::ifstream in(std::string{path}, std::ios::binary);
	if (!in)
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("file_sha1: 打不开 '{}'（SHA1 对账需要读它）", path)});
	Sha1State state;
	// 64KiB 定长缓冲；长度写成 int 字面量（read 的第二参是 streamsize，
	// 拿 size_t 会多一次有符号/无符号转换——kdxstd 不导出 std::streamsize，也不为该加名）
	static constexpr int kChunkBytes = 64 * 1024;
	std::vector<char> chunk(static_cast<size_t>(kChunkBytes));
	for (;;) {
		in.read(chunk.data(), kChunkBytes);
		const auto got = in.gcount();  // 实际读到的字节数（末块必然不满）
		if (got > 0)
			sha1Update(state, reinterpret_cast<const uint8_t*>(chunk.data()), size_t(got));
		if (got <= 0) {
			if (in.bad())
				return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
					fmt::format("file_sha1: 读 '{}' 失败（已读 {} 字节）", path, state.bitLength / 8)});
			break;  // eof（或 0 字节文件）= 正常收尾
		}
	}
	uint8_t digest[20];
	sha1Finish(state, digest);
	return digestToHex(digest);
}

}  // namespace Knodax
