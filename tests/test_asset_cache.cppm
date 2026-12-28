module;
#include <doctest/doctest.h>  // doctest 宏声明（实现见 test_main.cppm）
#include <cstdint>
#include <filesystem>         // 判据要真的截断/改头/删文件（GMF 例外清单成员）
#include <glm/glm.hpp>        // EnvCacheData::sh（std::array<glm::vec4, 9>，主接口 GMF 不随 import 传播）
#include <initializer_list>   // modules 环境坑：花括号初始化需要真 STL 头，只 include doctest 不够
#include <cstring>              // memcpy（判据侧自己拼 BC 头部字节）

/**
 * test_asset_cache —— 资产衍生产物磁盘缓存（kdx/asset_cache.cppm，kdxbase：纹理解码 RGBA8 +
 * 环境重投影 SH9+6 面）的**拒绝面**
 *
 * ## 这条通路真正会错在哪
 *
 * 缓存的"正常路径"（写下去读得回来）几乎不会错，出错的是**该拒绝的时候没拒绝**：
 * 文件截断 / 版本不符 / 被改名 / 64 位哈希碰撞，任何一种只要被当成命中，引擎就拿着**另一张图
 * 的像素**去上传，画面照样满、`just shot` 照样出一张图——只有锚哈希对不上才知道坏了，而那时
 * 排查起点已经是"渲染链"而不是"缓存"。所以本文件的判据重心在**坏文件必须被拒、且拒了要消失**
 * （删除重建），而不是在往返一致。
 *
 * ## 期望值出处（独立于被测实现）
 *  - 头部偏移 8=版本 / 12=宽 / 16=高 / 20=bpp / 24=源长度 / 32=源哈希 / 40=像素长度 /
 *    **48=payload 校验和**，与 64 字节头长 = `asset_cache.cppm` 文件头声明的**磁盘契约**（不是读实现抄的；实现漂了
 *    本文件要红，因为磁盘格式是跨版本承诺）。
 *  - 判据侧的小端读写是**另写一份**（不 import 被测的 getU32/pokeU64——那会让"偏移漂了"
 *    两侧同时漂，断言退化成同义反复）。
 *  - 键 = 内容纯函数 + `srcSize` 参与 = 任务书口径（"键里必须同时含 size"）。
 *  - 像素/源字节 = 逐字节闭式 `f(i, salt)`，无随机源（失败可原样重跑）。
 *
 * ## env 一节（P2b 环境重投影缓存）的期望值出处
 *  - env 头部偏移 8=版本 / 12=faceSize / 16=重投影版本 / 20=bytesPerTexel / 24=源长度 /
 *    32=源哈希 / 40=载荷长度 / 48=校验和 / 56=源图宽 / 60=reserved，64 字节头 + SH9(144 B)
 *    + 6×faceSize²×8 B = `asset_cache.cppm` 文件头「环境缓存格式」声明的**磁盘契约**。
 *  - 校验和判据侧**整段一次扫**（SH 字节 ++ 6 面拼接），实现侧是分块链式——两侧同值本身就是
 *    「链式 = 整段」那条断言的互验（成立条件：每块 8 的倍数 → `asset_cache_env.cppm` 判断 2）。
 *  - SH 的 float 位模式取**闭式特殊值**（−0.0 / 次正规 / NaN 载荷 / 大负数），往返按
 *    `bit_cast<uint32_t>` 逐位比——钉"按位存"而不是"算一遍近似"（四则运算会把 −0.0 并成 0.0）。
 *
 * ## 变异红线（哪个变异让我红；答不出 = 摆设）
 *  - `parseHeader` 不查 magic → 「magic 不符」用例红
 *  - `parseHeader` 不查 version → 「版本不符」用例红
 *  - `parseHeader` 不查 srcHash → 「文件身份与键不符（同长度）」红
 *  - `parseHeader` 不查 srcSize → 「头部源长度与键不符（哈希完好）」红
 *    （🔴 这条用例的构造方式是判据成立的前提：首轮写的是"整份文件搬错路径"，实测变异读 GREEN
 *     ——那份文件的 srcHash 也不符，被上一条判据先兜住，本条退化成上一条的复述。改成**只改
 *     srcSize、srcHash 逐位保持正确**之后才真的独立可红。）
 *  - 长度核对写错（拿文件总长比 pixelBytes）→ 「store → load 往返」的阳性半边红
 *    （🔴 「**完全去掉**长度核对」不是可安全表达的变异：紧随其后的 payload 读用的就是
 *     `h->pixelBytes`，去掉核对 ⟹ 越界读（UB），拿到的是崩溃而不是"判据红"。所以这条核对的
 *     变异只能写成"错写成另一个表达式"，而"短文件必须被拒 + 必须消失"由「截断」用例直接断言。）
 *  - 拒绝分支不删文件 → 「坏文件必须消失」断言红（不删 = 下次还是坏的，永远重建不干净）
 *  - store 不校验 w×h×4 == payload → 「自相矛盾的解码结果拒写」红
 *  - load 的"文件不存在就早退"被删（未命中也去读盘 + 误记 corrupt）→
 *    「未命中不创建文件」的 `corrupt == 0` 断言红
 *  - 写盘不走 tmp+rename（直接写正式文件）→ 「重复 store」里的无 .tmp 残留断言红
 *  - **load 不核 payload 校验和** → 「payload 翻一个字节」+「校验和被改坏」两条红
 *  - **payload 校验和退化成恒真**（拿头部存的值自己跟自己比）→ 同上两条红
 *    （两条各打一半：只留"翻像素"那条，则"恒不核对"的实现照样绿——它证的是"像素变了要红"，
 *     证不了"校验和变了也要红"。反向半边缺位正是本项目记过的「半边已验被读成整条已验」。）
 *  - **store 不写 payload 校验和**（写回 reserved 0）→ 「往返」的 offset 48 断言 + 两条
 *    校验和用例全红
 *
 * ### env 一节的变异红线（与纹理侧同族的不再重述，只列 env 特有的）
 *  - `envCacheKey` 不吃 faceSize（同图两个 faceSize 并成一个条目）→ 「键含 faceSize」红
 *  - load/store 的**校验和链序分家**（一侧 seed→SH→faces、另一侧 seed→faces→SH，FNV 吃
 *    顺序 ⟹ 永远判"不符"）→ 「env 往返」的命中断言红（这条红得**响**：写完立刻读不回）
 *  - 校验和**只扫面不扫 SH**（SH 被排除出 payload 覆盖范围）→ 「SH 区翻一字节」红
 *  - `parseHeader`(env) 不查 faceSize → 「faceSize 与键不符」红（🔴 该用例的构造方式是判据
 *    成立的前提：文件必须对**另一个 faceSize** 完全自洽——头部 payloadBytes、文件长度、校验和
 *    全按新 faceSize 摆好，只留"faceSize ≠ 键"一条不符。若只 poke faceSize 字段，头部自洽
 *    核对会先兜住，本条退化成复述——纹理侧 srcSize/srcHash 两支的教训同款）
 *  - `parseHeader`(env) 不查 reprojectVersion → 「重投影版本不符」红（poke offset 16，
 *    其余字段全部不动，无别条判据吃得到它）
 *  - `envCacheStore` 不拒空面指针 → 「空面指针拒写」红（写出去的文件下次必被长度/校验和拒掉，
 *    变成"每次重建 + 每次 warn"的静默失效）
 *
 * ### 🔴 一条**测不出来**的变异（实测记录，别当成已验）
 * 「`assetCacheKey` 不把 size 混进哈希」——**测不出来**：FNV 的乘法链本身就让"多一个字节"
 * 必然改变哈希（连多一个 0 字节的字都会 `h = h * prime ≠ h`），所以把 size 从混合里删掉，
 * 上面每条断言照样绿。首轮变异验红实测读到的就是这个 GREEN。
 * ⟹ 「键含 size」这条红线的**承重实现不是哈希混合，而是 `srcSize` 作为键字段被逐位核对**
 *（上一条那支测的就是它）；哈希里的 size 只是冗余保险。别把这条删掉就当"碰撞面判据失效"，
 * 也别反过来把它当成已被判据守着。
 *
 * ## 落盘位置
 * 判据跑在**真实目录** `.cache/textures/` 与 `.cache/env/`（相对测试进程 CWD = 仓库根），不注入假路径：
 * 注入路径要在生产接口上开一个"只给测试用"的形参，而本模块的契约恰恰包含"引擎 CWD 下的
 * .cache/textures"这一条。每条用例自己建、自己删（见作用域守卫）——留一个坏文件在目录里，
 * 下一条用例的"未命中"就变成"命中一个坏东西"，用例之间会互相掩护。
 */
export module test_asset_cache;

import kdxstd;
import image_codec;    // DecodedImage —— 缓存的载荷类型
import asset_cache;

namespace {

using Knodax::DecodedImage;
using Knodax::AssetCacheKey;

constexpr uint32_t kW = 4;
constexpr uint32_t kH = 3;
constexpr size_t kHeaderBytes = 64;
constexpr uint32_t kVersion = 2;

/** 闭式像素内容（无随机源）。 */
DecodedImage makeImage(uint32_t w, uint32_t h, uint8_t salt) {
	DecodedImage img;
	img.width = w;
	img.height = h;
	img.rgba.resize(static_cast<size_t>(w) * h * 4);
	for (size_t i = 0; i < img.rgba.size(); ++i)
		img.rgba[i] = static_cast<uint8_t>((i * 37u + salt) & 0xFFu);
	return img;
}

/** 闭式源字节（模拟"一张压缩图"的内容，只用于算键）。 */
std::vector<uint8_t> makeBytes(size_t n, uint8_t salt) {
	std::vector<uint8_t> b(n);
	for (size_t i = 0; i < n; ++i)
		b[i] = static_cast<uint8_t>((i * 13u + salt) & 0xFFu);
	return b;
}

/** 小端读头字段（判据侧独立实现，出处 = 文件头的磁盘契约）。 */
uint32_t headU32(const std::vector<uint8_t>& b, size_t off) {
	uint32_t v = 0;
	for (size_t i = 0; i < 4; ++i)
		v |= static_cast<uint32_t>(b[off + i]) << (8 * i);
	return v;
}
/** 小端读头字段（8 字节）。 */
uint64_t headU64(const std::vector<uint8_t>& b, size_t off) {
	uint64_t v = 0;
	for (size_t i = 0; i < 8; ++i)
		v |= static_cast<uint64_t>(b[off + i]) << (8 * i);
	return v;
}
/** 小端写头字段（4 字节）。 */
void pokeU32(std::vector<uint8_t>& b, size_t off, uint32_t v) {
	for (size_t i = 0; i < 4; ++i)
		b[off + i] = static_cast<uint8_t>(v >> (8 * i));
}
/** 小端写头字段（8 字节）。 */
void pokeU64(std::vector<uint8_t>& b, size_t off, uint64_t v) {
	for (size_t i = 0; i < 8; ++i)
		b[off + i] = static_cast<uint8_t>(v >> (8 * i));
}

/**
 * FNV-1a 64、按 8 字节字折叠（**判据侧独立实现**，出处 = FNV 规范 + 接口文件头声明的口径，
 * 不 import 被测的 fnvWords——否则"折叠核心漂了"两侧同时漂，断言退化成同义反复）。
 */
uint64_t fnvWords(const std::vector<uint8_t>& data, uint64_t seed) {
	constexpr uint64_t prime = 0x100000001b3ull;
	uint64_t h = seed;
	size_t i = 0;
	for (; data.size() - i >= 8; i += 8) {
		uint64_t w = 0;
		for (size_t k = 0; k < 8; ++k)
			w |= static_cast<uint64_t>(data[i + k]) << (8 * k);
		h = (h ^ w) * prime;
	}
	for (; i < data.size(); ++i)
		h = (h ^ data[i]) * prime;
	return h;
}

/** payload 校验和的初始状态（接口文件头声明的磁盘契约之一）。 */
constexpr uint64_t kPayloadSeed = 0x9ddfea08eb382d69ull;

std::vector<uint8_t> readAll(const std::string& p) {
	std::ifstream in{p, std::ios::binary | std::ios::ate};
	if (!in.is_open())
		return {};
	const auto size = static_cast<size_t>(in.tellg());
	std::vector<uint8_t> out(size);
	if (size > 0) {
		in.seekg(0);
		in.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(size));
		if (!in)
			return {};
	}
	return out;
}

/** 覆盖写一个文件（先确保父目录在——有的用例要在 store 之前自己造坏文件）。 */
void writeAll(const std::string& p, const std::vector<uint8_t>& bytes) {
	std::error_code ec;
	std::filesystem::create_directories(std::filesystem::path(p).parent_path(), ec);
	std::ofstream f{p, std::ios::binary | std::ios::trunc};
	REQUIRE(f.is_open());
	f.write(reinterpret_cast<const char*>(bytes.data()),
		static_cast<std::streamsize>(bytes.size()));
	f.flush();
	REQUIRE(f.good());
}

/** 作用域守卫：析构时删掉缓存文件（用例中途红也要清场）。 */
struct ScopedCacheFile {
	explicit ScopedCacheFile(const AssetCacheKey& key) : path(Knodax::assetCachePath(key)) {}
	~ScopedCacheFile() {
		std::error_code ec;
		std::filesystem::remove(path, ec);
	}
	ScopedCacheFile(const ScopedCacheFile&) = delete;
	ScopedCacheFile& operator=(const ScopedCacheFile&) = delete;
	[[nodiscard]] bool exists() const { return std::filesystem::exists(path); }
	std::string path;
};

/** 计数增量（计数是进程内全局的，只能断言差值，不能断言绝对值）。 */
struct Delta {
	uint64_t hits = 0;
	uint64_t misses = 0;
	uint64_t corrupt = 0;
	uint64_t writes = 0;
};
bool operator==(const Delta& a, const Delta& b) {
	return a.hits == b.hits && a.misses == b.misses && a.corrupt == b.corrupt &&
		a.writes == b.writes;
}
Delta snap() {
	const auto& c = Knodax::assetCacheCounters();
	return {c.hits, c.misses, c.corrupt, c.writes};
}
Delta operator-(const Knodax::AssetCacheCounters& now, const Delta& before) {
	return {now.hits - before.hits, now.misses - before.misses,
		now.corrupt - before.corrupt, now.writes - before.writes};
}

/** 目录里是否还留着临时文件（写崩或没 rename 的证据）。目录读不到时返回 false（不拿"读不到"当"没有"）。 */
bool anyTmpLeftover(const std::string& file, bool& readable) {
	readable = false;
	std::error_code ec;
	const auto dir = std::filesystem::path(file).parent_path();
	for (const auto& e : std::filesystem::directory_iterator(dir, ec)) {
		readable = true;
		if (e.path().extension() == ".tmp")
			return true;
	}
	return false;
}

}  // namespace

TEST_SUITE_BEGIN("asset_cache");

TEST_CASE("键是源字节的纯函数，且源长度参与") {
	const auto a = makeBytes(4096, 7);
	const auto k1 = Knodax::assetCacheKey(a.data(), a.size());
	const auto k2 = Knodax::assetCacheKey(a.data(), a.size());
	// 阳性锚点：命中路径全靠"同一份字节两次算出同一个键"。这条不成立 ⟹ 缓存永远不命中，
	// 而除了汇总行以外没有任何症状（正是"看起来已完工"那种形态）。
	CHECK(k1.hash == k2.hash);
	CHECK(k1.srcSize == a.size());  // 任务书红线：键里必须同时含 size

	auto flipped = a;
	flipped[a.size() / 2] ^= 0xFF;  // 改一个字节
	CHECK(Knodax::assetCacheKey(flipped.data(), flipped.size()).hash != k1.hash);

	// 同前缀、不同长度 ⟹ 不同键。⚠ 这条**不是**"size 参与了哈希混合"的判据（FNV 的乘法链
	// 本身就使长度可见，把 size 从混合里删掉这条照样绿——实测变异读的就是 GREEN）。
	// 它验的是更弱但确实需要的一条：截短输入不会被算成同一个键。
	const std::vector<uint8_t> shorter(a.begin(), a.begin() + 4095);
	const auto ks = Knodax::assetCacheKey(shorter.data(), shorter.size());
	CHECK(ks.hash != k1.hash);
	CHECK(ks.srcSize == 4095);  // 键里必须含 size（任务书红线；承重核实在 parseHeader，见下）

	// 空输入也要有确定值，且与"一个 0 字节"区分开（否则空图与单字节图会并成同一个键）
	const auto empty = Knodax::assetCacheKey(nullptr, 0);
	const std::vector<uint8_t> one(1, 0);
	CHECK(empty.hash != Knodax::assetCacheKey(one.data(), one.size()).hash);
	CHECK(empty.srcSize == 0);
}

TEST_CASE("store → load 逐字节往返，且头部就是磁盘契约声明的布局") {
	const auto src = makeBytes(1234, 3);
	const auto key = Knodax::assetCacheKey(src.data(), src.size());
	const ScopedCacheFile guard{key};
	const auto img = makeImage(kW, kH, 0x5A);

	const Delta before = snap();
	Knodax::assetCacheStore(key, img, "test.roundtrip");
	CHECK(guard.exists());

	const auto back = Knodax::assetCacheLoad(key, "test.roundtrip");
	REQUIRE(back.has_value());
	CHECK(back->width == kW);
	CHECK(back->height == kH);
	CHECK(back->rgba == img.rgba);  // 逐字节，不是"大小相同"

	const Delta d = Knodax::assetCacheCounters() - before;
	CHECK(d.writes == 1);
	CHECK(d.hits == 1);
	CHECK(d.misses == 0);
	CHECK(d.corrupt == 0);  // 正常往返不该被记成"坏文件"

	// 头部逐字段核对（期望值出处 = 文件头声明的磁盘契约，不读实现）
	const auto raw = readAll(guard.path);
	REQUIRE(raw.size() == kHeaderBytes + kW * kH * 4);
	CHECK(std::string_view(reinterpret_cast<const char*>(raw.data()), 8) == "KDXTEX01");
	CHECK(headU32(raw, 8) == kVersion);
	CHECK(headU32(raw, 12) == kW);
	CHECK(headU32(raw, 16) == kH);
	CHECK(headU32(raw, 20) == 4);
	CHECK(headU64(raw, 24) == key.srcSize);
	CHECK(headU64(raw, 32) == key.hash);
	CHECK(headU64(raw, 40) == static_cast<uint64_t>(kW) * kH * 4);
	CHECK(headU64(raw, 48) == fnvWords(img.rgba, kPayloadSeed));  // payload 校验和（v2 新增）
	CHECK(headU64(raw, 56) == 0);  // 仍是 reserved
	const std::vector<uint8_t> payload(raw.begin() + kHeaderBytes, raw.end());
	CHECK(payload == img.rgba);
}

TEST_CASE("截断的文件被拒、并删除") {
	const auto src = makeBytes(777, 11);
	const auto key = Knodax::assetCacheKey(src.data(), src.size());
	ScopedCacheFile guard{key};
	Knodax::assetCacheStore(key, makeImage(kW, kH, 1), "test.truncate");
	REQUIRE(guard.exists());

	// 截掉最后 8 个像素字节：头部完好 ⟹ 只有"文件长度 vs 头部声明"这条判据拦得住
	auto raw = readAll(guard.path);
	raw.resize(raw.size() - 8);
	writeAll(guard.path, raw);

	const Delta before = snap();
	CHECK_FALSE(Knodax::assetCacheLoad(key, "test.truncate").has_value());
	CHECK(Knodax::assetCacheCounters() - before == Delta{0, 1, 1, 0});
	// 🔴 拒了还必须**消失**：不删的话下次跑还是同一个坏文件，"重建"永远不会发生
	CHECK_FALSE(guard.exists());
}

TEST_CASE("payload 翻一个字节（头部逐位不动）必须被拒并删除") {
	// 🔴 这条就是 v1→v2 那一刀的存在理由，也是**阳性锚点**：v1 的头部（magic/版本/长度/身份/
	// 尺寸自洽）全部通过，只有 payload 校验和能发现"像素被改过"。首轮实测在 v1 上跑同样的改动
	// = 零 warn、汇总报「命中 405」、静默用错像素；本条断言当时根本写不出来。
	// 构造要点：**只改 payload 区，头部一个字节都不动**——否则退化成上一条（改头）的复述。
	const auto src = makeBytes(888, 53);
	const auto key = Knodax::assetCacheKey(src.data(), src.size());
	ScopedCacheFile guard{key};
	const auto img = makeImage(kW, kH, 9);
	Knodax::assetCacheStore(key, img, "test.bitflip");
	REQUIRE(guard.exists());

	auto raw = readAll(guard.path);
	const auto headerBefore = std::vector<uint8_t>(raw.begin(), raw.begin() + kHeaderBytes);
	raw[kHeaderBytes + 5] ^= 0xFF;  // 只翻 payload 第 6 个字节
	CHECK(std::vector<uint8_t>(raw.begin(), raw.begin() + kHeaderBytes) == headerBefore);
	REQUIRE(raw.size() == headerBefore.size() + img.rgba.size());
	writeAll(guard.path, raw);

	const Delta before = snap();
	CHECK_FALSE(Knodax::assetCacheLoad(key, "test.bitflip").has_value());
	CHECK(Knodax::assetCacheCounters() - before == Delta{0, 1, 1, 0});
	CHECK_FALSE(guard.exists());  // 拒了必须消失，否则"重建"永远不会发生
}

TEST_CASE("payload 校验和被改坏（像素完好）也被拒并删除") {
	// 反向半边：上一条证"像素变了、校验和没变"被拒，这条证"像素没变、校验和变了"同样被拒。
	// 只留上一条的话，"校验和恒不核对"这种实现（例如把比较写成 `!= 0`）照样全绿。
	const auto src = makeBytes(444, 59);
	const auto key = Knodax::assetCacheKey(src.data(), src.size());
	ScopedCacheFile guard{key};
	Knodax::assetCacheStore(key, makeImage(kW, kH, 10), "test.chksum");

	auto raw = readAll(guard.path);
	pokeU64(raw, 48, headU64(raw, 48) ^ 0x1ull);  // 只动校验和，payload 一个字节没碰
	writeAll(guard.path, raw);

	const Delta before = snap();
	CHECK_FALSE(Knodax::assetCacheLoad(key, "test.chksum").has_value());
	CHECK(Knodax::assetCacheCounters() - before == Delta{0, 1, 1, 0});
	CHECK_FALSE(guard.exists());
}

TEST_CASE("版本不符的文件被拒并删除") {
	const auto src = makeBytes(512, 13);
	const auto key = Knodax::assetCacheKey(src.data(), src.size());
	ScopedCacheFile guard{key};
	Knodax::assetCacheStore(key, makeImage(kW, kH, 2), "test.version");

	auto raw = readAll(guard.path);
	pokeU32(raw, 8, kVersion + 99);
	writeAll(guard.path, raw);

	const Delta before = snap();
	CHECK_FALSE(Knodax::assetCacheLoad(key, "test.version").has_value());
	CHECK(Knodax::assetCacheCounters() - before == Delta{0, 1, 1, 0});
	CHECK_FALSE(guard.exists());
}

TEST_CASE("头部自相矛盾（pixelBytes ≠ w×h×4）的文件被拒并删除") {
	const auto src = makeBytes(300, 17);
	const auto key = Knodax::assetCacheKey(src.data(), src.size());
	ScopedCacheFile guard{key};
	Knodax::assetCacheStore(key, makeImage(kW, kH, 3), "test.selfconsistent");

	auto raw = readAll(guard.path);
	pokeU64(raw, 40, static_cast<uint64_t>(kW) * kH * 4 + 4);
	writeAll(guard.path, raw);

	CHECK_FALSE(Knodax::assetCacheLoad(key, "test.selfconsistent").has_value());
	CHECK_FALSE(guard.exists());
}

TEST_CASE("文件身份与键不符（改名 / 拷错 / 64 位哈希碰撞）被拒并删除") {
	// 把 A 的文件原样放到 B 的路径上：文件名、长度、magic、版本、尺寸**全部合法**，唯一不符的
	// 是头部记的源哈希/源长度属于 A。这就是碰撞面与"运维手抖拷错文件"的现场，也是本模块唯一
	// 一处"格式读对了、图读错了"的失效形态。
	const auto srcA = makeBytes(640, 19);
	const auto srcB = makeBytes(640, 23);  // 同长度，逼判据去认哈希而不是长度
	const auto keyA = Knodax::assetCacheKey(srcA.data(), srcA.size());
	const auto keyB = Knodax::assetCacheKey(srcB.data(), srcB.size());
	REQUIRE(keyA.hash != keyB.hash);

	ScopedCacheFile guardA{keyA};
	ScopedCacheFile guardB{keyB};
	Knodax::assetCacheStore(keyA, makeImage(kW, kH, 4), "test.collision");
	REQUIRE(guardA.exists());
	writeAll(guardB.path, readAll(guardA.path));

	const Delta before = snap();
	CHECK_FALSE(Knodax::assetCacheLoad(keyB, "test.collision").has_value());
	CHECK(Knodax::assetCacheCounters() - before == Delta{0, 1, 1, 0});
	CHECK_FALSE(guardB.exists());
	CHECK(guardA.exists());  // 反向半边：别人的文件不许被误删
}

TEST_CASE("头部源长度与键不符（哈希完好）被拒并删除") {
	// 「键里必须同时含 size」（任务书红线）的**可观测后果**只在这条上。
	// 🔴 构造要点：只改头部的 srcSize，**srcHash 保持正确**——否则 srcHash 那条判据会先兜住，
	// 本条就退化成上一条的复述（首轮变异验红实测读到的就是这个 GREEN：把 srcSize 核对删掉，
	// 用"整份文件搬错路径"的写法照样全绿）。
	// 两支各要一条独立用例：srcHash 支 = 上一条（同长度、身份不符），srcSize 支 = 本条。
	const auto src = makeBytes(640, 43);
	const auto key = Knodax::assetCacheKey(src.data(), src.size());
	ScopedCacheFile guard{key};
	Knodax::assetCacheStore(key, makeImage(kW, kH, 7), "test.size");
	REQUIRE(guard.exists());

	auto raw = readAll(guard.path);
	pokeU64(raw, 24, key.srcSize + 1);  // 只有源长度被改坏，哈希逐位不动
	REQUIRE(headU64(raw, 32) == key.hash);
	writeAll(guard.path, raw);

	const Delta before = snap();
	CHECK_FALSE(Knodax::assetCacheLoad(key, "test.size").has_value());
	CHECK(Knodax::assetCacheCounters() - before == Delta{0, 1, 1, 0});
	CHECK_FALSE(guard.exists());
}

TEST_CASE("magic 不符的文件被拒并删除") {
	const auto src = makeBytes(200, 29);
	const auto key = Knodax::assetCacheKey(src.data(), src.size());
	ScopedCacheFile guard{key};
	writeAll(guard.path, std::vector<uint8_t>(kHeaderBytes + kW * kH * 4, 0x42));

	const Delta before = snap();
	CHECK_FALSE(Knodax::assetCacheLoad(key, "test.magic").has_value());
	CHECK(Knodax::assetCacheCounters() - before == Delta{0, 1, 1, 0});
	CHECK_FALSE(guard.exists());
}

TEST_CASE("自相矛盾的解码结果拒写——不产出下次必被自己拒掉的文件") {
	const auto src = makeBytes(96, 31);
	const auto key = Knodax::assetCacheKey(src.data(), src.size());
	ScopedCacheFile guard{key};
	auto bad = makeImage(kW, kH, 5);
	bad.rgba.pop_back();  // w×h×4 与 payload 差一个字节

	const Delta before = snap();
	Knodax::assetCacheStore(key, bad, "test.rejectstore");
	CHECK_FALSE(guard.exists());
	CHECK(Knodax::assetCacheCounters() - before == Delta{0, 0, 0, 0});
}

TEST_CASE("未命中不创建文件（反向半边：早退分支真的在）") {
	const auto src = makeBytes(128, 37);
	const auto key = Knodax::assetCacheKey(src.data(), src.size());
	const ScopedCacheFile guard{key};  // 析构顺手清场，即使用例中途红

	const Delta before = snap();
	CHECK_FALSE(Knodax::assetCacheLoad(key, "test.miss").has_value());
	CHECK(Knodax::assetCacheCounters() - before == Delta{0, 1, 0, 0});
	CHECK_FALSE(guard.exists());
}

TEST_CASE("重复 store 是覆盖不是追加，且不留下临时文件") {
	const auto src = makeBytes(256, 41);
	const auto key = Knodax::assetCacheKey(src.data(), src.size());
	ScopedCacheFile guard{key};
	const auto img = makeImage(kW, kH, 6);
	Knodax::assetCacheStore(key, img, "test.idempotent");
	const auto first = readAll(guard.path);
	Knodax::assetCacheStore(key, img, "test.idempotent");
	const auto second = readAll(guard.path);
	CHECK(first == second);  // 逐字节相同 = 覆盖而非追加/半写
	CHECK(first.size() == kHeaderBytes + kW * kH * 4);
	// 临时文件必须已被 rename 走（留在目录里 = 上次写崩的现场，也是"原子"没做到的证据）
	bool readable = false;
	const bool tmpLeft = anyTmpLeftover(guard.path, readable);
	REQUIRE(readable);  // 读不到目录就不许把"没残留"当成通过（对空集合断言的同族假绿）
	CHECK_FALSE(tmpLeft);
}

// ————————————————————————————————————————————————————————————
// env 一节（P2b 环境重投影缓存）——判据口径见文件头「env 一节」两段
// ————————————————————————————————————————————————————————————

namespace {

constexpr uint32_t kEnvFace = 4;                       // 小面边长（payload = 144 + 6×4²×8 = 912 B）
constexpr uint64_t kEnvShBytes = 144;
constexpr uint32_t kEnvVersion = 1;
constexpr uint32_t kEnvReprojectVersion = 1;           // 磁盘契约（asset_cache.cppm env 一节）
constexpr size_t kEnvFaceBytes = static_cast<size_t>(kEnvFace) * kEnvFace * 8;

/** 闭式 SH9：位模式取**特殊值**（−0.0 / 次正规 / NaN 载荷 / 大负数 / 正常值），钉"按位存"。 */
std::array<glm::vec4, 9> makeSh(uint32_t salt) {
	// 位模式闭式表（出处 = IEEE-754 语义本身，不读实现）：同一张表往返两侧共用。
	static constexpr uint32_t kBits[5] = {0x80000000u, 0x00000001u, 0x7FC00123u, 0xC2F00000u,
		0x3F800000u};
	std::array<glm::vec4, 9> sh;
	for (uint32_t i = 0; i < 9; ++i)
		for (uint32_t c = 0; c < 4; ++c)
			sh[i][c] = std::bit_cast<float>(kBits[(i * 4 + c + salt) % 5]);
	return sh;
}

/** 闭式 6 面字节（模拟 packHalf2x16 产物，内容无随机源）。 */
std::array<std::vector<uint8_t>, 6> makeFaces(uint8_t salt) {
	std::array<std::vector<uint8_t>, 6> faces;
	for (uint32_t f = 0; f < 6; ++f) {
		faces[f].resize(kEnvFaceBytes);
		for (size_t i = 0; i < kEnvFaceBytes; ++i)
			faces[f][i] = static_cast<uint8_t>((i * 41u + f * 7u + salt) & 0xFFu);
	}
	return faces;
}

/** SH9 → 判据侧独立小端缓冲（不 import 被测的 shToBytes——偏移/位序漂了两侧要能分开红）。 */
std::vector<uint8_t> shBytesForCheck(const std::array<glm::vec4, 9>& sh) {
	std::vector<uint8_t> out(kEnvShBytes);
	for (uint32_t i = 0; i < 9; ++i)
		for (uint32_t c = 0; c < 4; ++c)
			pokeU32(out, (i * 4 + c) * 4, std::bit_cast<uint32_t>(sh[i][c]));
	return out;
}

/** 环境缓存键（源字节 + 面边长）。 */
Knodax::EnvCacheKey makeEnvKey(const std::vector<uint8_t>& src, uint32_t faceSize) {
	return Knodax::envCacheKey(src.data(), src.size(), faceSize);
}

/** 作用域守卫（env 目录版）：析构删掉缓存文件（用例中途红也要清场）。 */
struct ScopedEnvCacheFile {
	explicit ScopedEnvCacheFile(const Knodax::EnvCacheKey& key) : path(Knodax::envCachePath(key)) {}
	~ScopedEnvCacheFile() {
		std::error_code ec;
		std::filesystem::remove(path, ec);
	}
	ScopedEnvCacheFile(const ScopedEnvCacheFile&) = delete;
	ScopedEnvCacheFile& operator=(const ScopedEnvCacheFile&) = delete;
	[[nodiscard]] bool exists() const { return std::filesystem::exists(path); }
	std::string path;
};

/** 把 6 面拼成一个缓冲（判据侧算整段校验和 / 断言 payload 用）。 */
std::vector<uint8_t> concatFaces(const std::array<std::vector<uint8_t>, 6>& faces) {
	std::vector<uint8_t> all;
	for (const auto& f : faces)
		all.insert(all.end(), f.begin(), f.end());
	return all;
}

/** store 的便捷包装（指针数组形态与 texture_pool 喂 uploadCubeMap16F 的同构）。 */
void storeEnv(const Knodax::EnvCacheKey& key, const std::array<glm::vec4, 9>& sh,
	const std::array<std::vector<uint8_t>, 6>& faces, uint32_t srcWidth, const char* name) {
	std::array<const uint8_t*, 6> ptrs;
	for (uint32_t f = 0; f < 6; ++f) ptrs[f] = faces[f].data();
	Knodax::envCacheStore(key, sh, ptrs, srcWidth, name);
}

/** 逐 float 位模式比较 SH9（"逐字节往返"在 vec4 上的形态；−0.0 与 0.0 必须可分）。 */
bool shBitEqual(const std::array<glm::vec4, 9>& a, const std::array<glm::vec4, 9>& b) {
	for (uint32_t i = 0; i < 9; ++i)
		for (uint32_t c = 0; c < 4; ++c)
			if (std::bit_cast<uint32_t>(a[i][c]) != std::bit_cast<uint32_t>(b[i][c]))
				return false;
	return true;
}

}  // namespace

TEST_CASE("env 键是源字节 + faceSize 的纯函数") {
	const auto a = makeBytes(2048, 5);
	const auto k1 = makeEnvKey(a, 2048);
	const auto k2 = makeEnvKey(a, 2048);
	// 阳性锚点：命中路径全靠"同一份 HDR 字节 + 同一个 faceSize 两次算出同一个键"。
	CHECK(k1.src.hash == k2.src.hash);
	CHECK(k1.src.srcSize == a.size());
	CHECK(Knodax::envCachePath(k1) == Knodax::envCachePath(k2));

	auto flipped = a;
	flipped[a.size() / 2] ^= 0xFF;
	CHECK(makeEnvKey(flipped, 2048).src.hash != k1.src.hash);

	// faceSize 参与**身份**（文件名不同 ⟹ 同图两个 faceSize 是两个条目，互不冒充）。
	// ⚠ 这条断言的是"路径分开"而不是"哈希分开"——faceSize 刻意不混进哈希（实现注释写明理由），
	// 分开靠文件名 + 头部逐位核对（下面「faceSize 与键不符」那条测的就是核对）。
	const auto k512 = makeEnvKey(a, 512);
	CHECK(k512.src.hash == k1.src.hash);  // 同图：哈希同（口径明写，不是 bug）
	CHECK(Knodax::envCachePath(k512) != Knodax::envCachePath(k1));
	CHECK(Knodax::envCachePath(k1).find("-2048-v1.rgba16f") != std::string::npos);  // 名字含 faceSize + 重投影版本
	CHECK(Knodax::envCachePath(k1).starts_with(".cache/env/"));
}

TEST_CASE("env store → load：SH9 逐 float 位模式 + 6 面逐字节往返，头部就是磁盘契约") {
	const auto src = makeBytes(1000, 11);
	const auto key = makeEnvKey(src, kEnvFace);
	const ScopedEnvCacheFile guard{key};
	const auto sh = makeSh(3);
	const auto faces = makeFaces(0x2A);

	const Delta before = snap();
	storeEnv(key, sh, faces, 4096, "env.roundtrip");
	CHECK(guard.exists());

	const auto back = Knodax::envCacheLoad(key, "env.roundtrip");
	REQUIRE(back.has_value());
	CHECK(back->faceSize == kEnvFace);
	CHECK(back->srcWidth == 4096);
	CHECK(shBitEqual(back->sh, sh));  // −0.0/次正规/NaN 载荷全部逐位可分
	const auto want = concatFaces(faces);
	CHECK(back->faces == want);  // 逐字节，不是"大小相同"
	// facePointers 指回拼接缓冲的 6 段（uploadCubeMap16F 吃的就是这 6 个指针）
	const auto ptrs = back->facePointers();
	for (uint32_t f = 0; f < 6; ++f)
		CHECK(std::vector<uint8_t>(ptrs[f], ptrs[f] + kEnvFaceBytes) == faces[f]);

	const Delta d = Knodax::assetCacheCounters() - before;
	CHECK(d.writes == 1);
	CHECK(d.hits == 1);
	CHECK(d.misses == 0);
	CHECK(d.corrupt == 0);

	// 头部逐字段核对（期望值出处 = 文件头「环境缓存格式」的磁盘契约，不读实现）
	const auto raw = readAll(guard.path);
	REQUIRE(raw.size() == 64 + kEnvShBytes + 6 * kEnvFaceBytes);
	CHECK(std::string_view(reinterpret_cast<const char*>(raw.data()), 8) == "KDXENV01");
	CHECK(headU32(raw, 8) == kEnvVersion);
	CHECK(headU32(raw, 12) == kEnvFace);
	CHECK(headU32(raw, 16) == kEnvReprojectVersion);
	CHECK(headU32(raw, 20) == 8);
	CHECK(headU64(raw, 24) == key.src.srcSize);
	CHECK(headU64(raw, 32) == key.src.hash);
	CHECK(headU64(raw, 40) == kEnvShBytes + 6 * kEnvFaceBytes);
	// 判据侧**整段一次扫**；实现侧分块链式（seed→SH→面）——两侧同值 = 「链式 = 整段」互验
	// ⚠ shBytesForCheck 的结果**必须先落进具名变量**再取 begin/end：写成
	//   `insert(end, f().begin(), f().end())` 是两个临时量各活各的（迭代器跨容器 = UB，
	//   实测症状 = 只有这一条校验和红、payload 区逐字节断言全过——测试 bug 伪装成实现 bug）。
	const auto shB = shBytesForCheck(sh);
	std::vector<uint8_t> payload;
	payload.insert(payload.end(), shB.begin(), shB.end());
	payload.insert(payload.end(), want.begin(), want.end());
	CHECK(headU64(raw, 48) == fnvWords(payload, kPayloadSeed));
	CHECK(headU32(raw, 56) == 4096);
	CHECK(headU32(raw, 60) == 0);  // reserved
	CHECK(std::vector<uint8_t>(raw.begin() + 64, raw.begin() + 64 + kEnvShBytes) ==
		shBytesForCheck(sh));
	CHECK(std::vector<uint8_t>(raw.begin() + 64 + kEnvShBytes, raw.end()) == want);
}

TEST_CASE("env 截断的文件被拒、并删除") {
	const auto src = makeBytes(900, 13);
	const auto key = makeEnvKey(src, kEnvFace);
	ScopedEnvCacheFile guard{key};
	storeEnv(key, makeSh(1), makeFaces(1), 2048, "env.truncate");
	REQUIRE(guard.exists());

	auto raw = readAll(guard.path);
	raw.resize(raw.size() - 8);  // 截掉尾部 8 字节：头部完好 ⟹ 只有总长核对拦得住
	writeAll(guard.path, raw);

	const Delta before = snap();
	CHECK_FALSE(Knodax::envCacheLoad(key, "env.truncate").has_value());
	CHECK(Knodax::assetCacheCounters() - before == Delta{0, 1, 1, 0});
	CHECK_FALSE(guard.exists());
}

TEST_CASE("env 版本不符的文件被拒并删除") {
	const auto src = makeBytes(800, 17);
	const auto key = makeEnvKey(src, kEnvFace);
	ScopedEnvCacheFile guard{key};
	storeEnv(key, makeSh(2), makeFaces(2), 2048, "env.version");

	auto raw = readAll(guard.path);
	pokeU32(raw, 8, kEnvVersion + 99);
	writeAll(guard.path, raw);

	const Delta before = snap();
	CHECK_FALSE(Knodax::envCacheLoad(key, "env.version").has_value());
	CHECK(Knodax::assetCacheCounters() - before == Delta{0, 1, 1, 0});
	CHECK_FALSE(guard.exists());
}

TEST_CASE("env 重投影版本不符的文件被拒并删除") {
	// 只 poke offset 16：没有任何别的判据吃得到这个字段（faceSize/payloadBytes/校验和全不动），
	// 本条就是「parseHeader(env) 不查 reprojectVersion」变异的独立可红用例。
	const auto src = makeBytes(700, 19);
	const auto key = makeEnvKey(src, kEnvFace);
	ScopedEnvCacheFile guard{key};
	storeEnv(key, makeSh(3), makeFaces(3), 2048, "env.reproject");

	auto raw = readAll(guard.path);
	pokeU32(raw, 16, kEnvReprojectVersion + 7);
	writeAll(guard.path, raw);

	const Delta before = snap();
	CHECK_FALSE(Knodax::envCacheLoad(key, "env.reproject").has_value());
	CHECK(Knodax::assetCacheCounters() - before == Delta{0, 1, 1, 0});
	CHECK_FALSE(guard.exists());
}

TEST_CASE("env faceSize 与键不符（文件对另一 faceSize 完全自洽）被拒并删除") {
	// 🔴 构造方式 = 判据成立的前提（变异红线写明）：拿**同一份源字节、另一个 faceSize** 的
	// 完整合法文件搬到本键路径上——头部 payloadBytes、文件长度、校验和全按那个 faceSize 自洽，
	// 唯一不符的是 faceSize ≠ 键。若这里改成"只 poke faceSize 字段"，头部自洽核对会先兜住，
	// 本条退化成「载荷长度与 faceSize 自相矛盾」的复述（纹理侧 srcSize/srcHash 两支的教训同款）。
	const auto src = makeBytes(600, 23);
	const auto key8 = makeEnvKey(src, 8);
	const auto key4 = makeEnvKey(src, 4);
	REQUIRE(Knodax::envCachePath(key8) != Knodax::envCachePath(key4));

	ScopedEnvCacheFile guard8{key8};
	ScopedEnvCacheFile guard4{key4};
	storeEnv(key4, makeSh(4), makeFaces(4), 2048, "env.facesize");  // 对 fs=4 完全合法
	REQUIRE(guard4.exists());
	writeAll(guard8.path, readAll(guard4.path));  // 搬到 fs=8 的键路径上

	const Delta before = snap();
	CHECK_FALSE(Knodax::envCacheLoad(key8, "env.facesize").has_value());
	CHECK(Knodax::assetCacheCounters() - before == Delta{0, 1, 1, 0});
	CHECK_FALSE(guard8.exists());
	CHECK(guard4.exists());  // 反向半边：别人的文件不许被误删
	std::error_code ec;
	std::filesystem::remove(guard4.path, ec);  // 手动清场（guard 析构还会删一次，无害）
}

TEST_CASE("env 文件身份与键不符（改名 / 拷错 / 64 位哈希碰撞）被拒并删除") {
	const auto srcA = makeBytes(640, 29);
	const auto srcB = makeBytes(640, 31);  // 同长度，逼判据去认哈希而不是长度
	const auto keyA = makeEnvKey(srcA, kEnvFace);
	const auto keyB = makeEnvKey(srcB, kEnvFace);
	REQUIRE(keyA.src.hash != keyB.src.hash);

	ScopedEnvCacheFile guardA{keyA};
	ScopedEnvCacheFile guardB{keyB};
	storeEnv(keyA, makeSh(5), makeFaces(5), 2048, "env.collision");
	REQUIRE(guardA.exists());
	writeAll(guardB.path, readAll(guardA.path));

	const Delta before = snap();
	CHECK_FALSE(Knodax::envCacheLoad(keyB, "env.collision").has_value());
	CHECK(Knodax::assetCacheCounters() - before == Delta{0, 1, 1, 0});
	CHECK_FALSE(guardB.exists());
	CHECK(guardA.exists());  // 反向半边
}

TEST_CASE("env 头部源长度与键不符（哈希完好）被拒并删除") {
	// 只改 offset 24，srcHash 逐位不动（构造理由同纹理侧的同名用例）。
	const auto src = makeBytes(640, 37);
	const auto key = makeEnvKey(src, kEnvFace);
	ScopedEnvCacheFile guard{key};
	storeEnv(key, makeSh(6), makeFaces(6), 2048, "env.size");

	auto raw = readAll(guard.path);
	pokeU64(raw, 24, key.src.srcSize + 1);
	REQUIRE(headU64(raw, 32) == key.src.hash);
	writeAll(guard.path, raw);

	const Delta before = snap();
	CHECK_FALSE(Knodax::envCacheLoad(key, "env.size").has_value());
	CHECK(Knodax::assetCacheCounters() - before == Delta{0, 1, 1, 0});
	CHECK_FALSE(guard.exists());
}

TEST_CASE("env payload 翻一个字节（SH 区与面区各翻一处，头部逐位不动）必须被拒并删除") {
	// SH 区那半边钉的是「校验和覆盖 SH」——若实现只扫 6 面不扫 SH，翻 SH 字节会被静默命中。
	const auto src = makeBytes(560, 41);
	const auto key = makeEnvKey(src, kEnvFace);
	ScopedEnvCacheFile guard{key};
	const auto sh = makeSh(7);
	const auto faces = makeFaces(7);

	for (size_t flipAt : {size_t{64 + 3}, size_t{64 + kEnvShBytes + 5}}) {
		storeEnv(key, sh, faces, 2048, "env.bitflip");
		REQUIRE(guard.exists());
		auto raw = readAll(guard.path);
		const auto headerBefore = std::vector<uint8_t>(raw.begin(), raw.begin() + 64);
		raw[flipAt] ^= 0xFF;  // 第一个点 = SH 区第 4 个字节；第二个点 = 面区第 6 个字节
		CHECK(std::vector<uint8_t>(raw.begin(), raw.begin() + 64) == headerBefore);
		writeAll(guard.path, raw);

		const Delta before = snap();
		CHECK_FALSE(Knodax::envCacheLoad(key, "env.bitflip").has_value());
		CHECK(Knodax::assetCacheCounters() - before == Delta{0, 1, 1, 0});
		CHECK_FALSE(guard.exists());  // 拒了必须消失
	}
}

TEST_CASE("env payload 校验和被改坏（产物完好）也被拒并删除") {
	// 反向半边（同纹理侧）：只动 offset 48，产物一个字节没碰——"校验和恒不核对"的实现
	// 在上一条会红，在"恒等于头部值"的实现上只有这条能红。
	const auto src = makeBytes(520, 43);
	const auto key = makeEnvKey(src, kEnvFace);
	ScopedEnvCacheFile guard{key};
	storeEnv(key, makeSh(8), makeFaces(8), 2048, "env.chksum");

	auto raw = readAll(guard.path);
	pokeU64(raw, 48, headU64(raw, 48) ^ 0x1ull);
	writeAll(guard.path, raw);

	const Delta before = snap();
	CHECK_FALSE(Knodax::envCacheLoad(key, "env.chksum").has_value());
	CHECK(Knodax::assetCacheCounters() - before == Delta{0, 1, 1, 0});
	CHECK_FALSE(guard.exists());
}

TEST_CASE("env magic 不符的文件被拒并删除") {
	const auto src = makeBytes(480, 47);
	const auto key = makeEnvKey(src, kEnvFace);
	ScopedEnvCacheFile guard{key};
	writeAll(guard.path, std::vector<uint8_t>(64 + kEnvShBytes + 6 * kEnvFaceBytes, 0x42));

	const Delta before = snap();
	CHECK_FALSE(Knodax::envCacheLoad(key, "env.magic").has_value());
	CHECK(Knodax::assetCacheCounters() - before == Delta{0, 1, 1, 0});
	CHECK_FALSE(guard.exists());
}

TEST_CASE("env 空面指针拒写——不产出下次必被自己拒掉的文件") {
	const auto src = makeBytes(440, 53);
	const auto key = makeEnvKey(src, kEnvFace);
	ScopedEnvCacheFile guard{key};
	auto faces = makeFaces(9);
	std::array<const uint8_t*, 6> ptrs;
	for (uint32_t f = 0; f < 6; ++f) ptrs[f] = faces[f].data();
	ptrs[3] = nullptr;  // 缺一个面

	const Delta before = snap();
	Knodax::envCacheStore(key, makeSh(9), ptrs, 2048, "env.nullface");
	CHECK_FALSE(guard.exists());
	CHECK(Knodax::assetCacheCounters() - before == Delta{0, 0, 0, 0});
}

TEST_CASE("env 未命中不创建文件（反向半边：早退分支真的在）") {
	const auto src = makeBytes(400, 59);
	const auto key = makeEnvKey(src, kEnvFace);
	const ScopedEnvCacheFile guard{key};

	const Delta before = snap();
	CHECK_FALSE(Knodax::envCacheLoad(key, "env.miss").has_value());
	CHECK(Knodax::assetCacheCounters() - before == Delta{0, 1, 0, 0});
	CHECK_FALSE(guard.exists());
}

TEST_CASE("env 重复 store 是覆盖不是追加，且不留下临时文件") {
	const auto src = makeBytes(360, 61);
	const auto key = makeEnvKey(src, kEnvFace);
	ScopedEnvCacheFile guard{key};
	const auto sh = makeSh(10);
	const auto faces = makeFaces(10);
	storeEnv(key, sh, faces, 2048, "env.idempotent");
	const auto first = readAll(guard.path);
	storeEnv(key, sh, faces, 2048, "env.idempotent");
	const auto second = readAll(guard.path);
	CHECK(first == second);  // 逐字节相同 = 覆盖而非追加/半写
	CHECK(first.size() == 64 + kEnvShBytes + 6 * kEnvFaceBytes);
	bool readable = false;
	const bool tmpLeft = anyTmpLeftover(guard.path, readable);
	REQUIRE(readable);
	CHECK_FALSE(tmpLeft);
}

// ─────────────────────────────────────────────────────────────────────────────
// BC 压缩缓存（P2c，asset_cache:bc）—— 第三种载荷，判据重心同样是**拒绝面**
//
// 【期望值出处】头部偏移 8=载荷版本 / 12=宽 / 16=高 / 20=级数 / 24=format / 28=role /
//   32=编码版本 / 36=bytesPerBlock / 40=源长度 / 48=源哈希 / 56=载荷长度 / 64=载荷校验和 /
//   72=alphaHist 桶数和 / 96=levelOffset[16] / 224=levelBlocks[16] / 296=alphaHist[256]，
//   头长 1328 = `asset_cache.cppm` 文件头「块压缩缓存格式」声明的**磁盘契约**（不是读实现抄的）。
// 【本节的三条独有判据】前两类载荷没有、也只有 BC 这一层会遇到的：
//   ① **format 与 role 都参与键与文件名**。同一张图被 baseColor 与 orm 共用时
//      (hash, srcSize, format) 三者全同（都是 BC7）——首跑实测就是这两个条目抢同一个文件、
//      每轮启动互相顶替（6 对纹理各报一次「头部角色 0 ≠ 键角色 2」再删再建，缓存对它们永久
//      不命中）。所以"同 format 不同 role = 不同文件"不是洁癖，是实测回来的判据。
//   ② **级偏移的头部内部自洽**。上传侧把 `levelOffset` 直接当 `vkBufferImageCopy::bufferOffset`
//      用，一个写歪的偏移 = 把拷贝指到 payload 外（越界读，VVL 才炸）。
//   ③ **alphaHist 桶数和 == 像素数**。它是头里唯一一段"与 payload 无关的派生数据"，
//      payload 校验和盖不到它，只能靠头部内部这条求和对账。
// 【变异红线（哪个变异让我红；答不出 = 摆设）】
//   - parseHeader 不查 role → 「role 与键不符」红；不查 format → 「format 与键不符」红
//   - 文件名不含 role → 「同图不同 role 是两个条目」红（实测：改回只含 format 的拼法，
//     第二条 store 覆盖第一条，随后第一条 load 直接被判 corrupt）
//   - 不查级偏移连续性 → 「级偏移写歪」红；不查 payloadBytes == 各级之和 → 「payloadBytes
//     与级和不符」红
//   - 不查 alphaHistSum → 「alphaHist 桶数和与头部字段不符」红
//   - 其余（magic / 两个版本 / 身份 / 截断 / payload 翻字节 / 校验和被改 / 未命中不建文件 /
//     重复 store 覆盖）与两类既有载荷同构，逐条各一条用例
// ─────────────────────────────────────────────────────────────────────────────
namespace {

constexpr size_t kBcHeaderBytes = 1328;
constexpr uint32_t kBcFormatVersion = 1;
constexpr uint32_t kBcBytesPerBlock = 16;
constexpr uint64_t kBcLevelOffsetBase = 96, kBcLevelBlocksBase = 224, kBcAlphaHistBase = 296;

/** 闭式 BC 块载荷（无随机源）：`levels` 级、每级 1 个 block 的极简自洽链。 */
struct BcFixture {
	Knodax::BcCacheInfo info;
	std::vector<uint8_t> blocks;
};

BcFixture makeBc(uint8_t salt, uint32_t levels = 2) {
	BcFixture f;
	// 4×4 源图：level0 = 1 block（16B），level1 = 1 block（16B）…每级都 1 block，
	// 偏移就是 0 / 16 / 32…（闭式，不依赖被测实现算）
	f.info.width = 4;
	f.info.height = 4;
	f.info.levels = levels;
	f.info.format = 0;  // BC7
	f.info.role = 0;    // baseColor
	uint64_t off = 0;
	for (uint32_t l = 0; l < levels; ++l) {
		f.info.levelOffset[l] = off;
		f.info.levelBlocks[l] = 1;
		off += kBcBytesPerBlock;
	}
	f.blocks.resize(static_cast<size_t>(off));
	for (size_t i = 0; i < f.blocks.size(); ++i)
		f.blocks[i] = static_cast<uint8_t>((i * 29u + salt) & 0xFFu);
	// alphaHist：桶数总和必须 == width*height == 16（头部内部自洽判据）
	f.info.alphaHist.fill(0);
	f.info.alphaHist[200] = 12;
	f.info.alphaHist[3] = 4;
	return f;
}

Knodax::BcCacheKey makeBcKey(const std::vector<uint8_t>& src, uint32_t format, uint32_t role) {
	return Knodax::bcCacheKey(src.data(), src.size(), format, role);
}

/** 作用域守卫：析构时删掉 BC 缓存文件（用例中途红也要清场）。 */
struct ScopedBcCacheFile {
	explicit ScopedBcCacheFile(const Knodax::BcCacheKey& key) : path(Knodax::bcCachePath(key)) {}
	~ScopedBcCacheFile() {
		std::error_code ec;
		std::filesystem::remove(path, ec);
	}
	ScopedBcCacheFile(const ScopedBcCacheFile&) = delete;
	ScopedBcCacheFile& operator=(const ScopedBcCacheFile&) = delete;
	[[nodiscard]] bool exists() const { return std::filesystem::exists(path); }
	std::string path;
};

/** BC 计数增量（进程内全局，只能断言差值）。 */
struct BcDelta {
	uint64_t hits = 0, misses = 0, corrupt = 0, writes = 0;
};
bool operator==(const BcDelta& a, const BcDelta& b) {
	return a.hits == b.hits && a.misses == b.misses && a.corrupt == b.corrupt
		&& a.writes == b.writes;
}
BcDelta bcSnap() {
	const auto& c = Knodax::bcCacheCounters();
	return {c.hits, c.misses, c.corrupt, c.writes};
}
BcDelta operator-(const Knodax::BcCacheCounters& now, const BcDelta& before) {
	return {now.hits - before.hits, now.misses - before.misses, now.corrupt - before.corrupt,
		now.writes - before.writes};
}

/** 造一个"在磁盘上完全自洽"的 BC 文件（头 + payload），用于逐条打坏某一个判据。 */
std::vector<uint8_t> buildBcFile(const Knodax::BcCacheKey& key, const BcFixture& f) {
	std::vector<uint8_t> out(kBcHeaderBytes + f.blocks.size(), 0);
	auto put32 = [&](size_t off, uint32_t v) { pokeU32(out, off, v); };
	auto put64 = [&](size_t off, uint64_t v) { pokeU64(out, off, v); };
	std::memcpy(out.data(), "KDXBCX01", 8);
	put32(8, kBcFormatVersion);
	put32(12, f.info.width);
	put32(16, f.info.height);
	put32(20, f.info.levels);
	put32(24, f.info.format);
	put32(28, f.info.role);
	put32(32, Knodax::kBcEncoderVersion);
	put32(36, kBcBytesPerBlock);
	put64(40, key.src.srcSize);
	put64(48, key.src.hash);
	put64(56, f.blocks.size());
	put64(64, fnvWords(f.blocks, kPayloadSeed));  // 判据侧独立实现的校验和口径
	uint64_t histSum = 0;
	for (uint32_t i = 0; i < 256; ++i) {
		histSum += f.info.alphaHist[i];
		put32(kBcAlphaHistBase + 4 * i, f.info.alphaHist[i]);
	}
	put64(72, histSum);
	for (uint32_t l = 0; l < f.info.levels; ++l) {
		put64(kBcLevelOffsetBase + 8 * l, f.info.levelOffset[l]);
		put32(kBcLevelBlocksBase + 4 * l, f.info.levelBlocks[l]);
	}
	std::memcpy(out.data() + kBcHeaderBytes, f.blocks.data(), f.blocks.size());
	return out;
}

}  // namespace

TEST_CASE("bc 键是（源字节 + format + role）的纯函数，三者都参与") {
	const auto src = makeBytes(2048, 5);
	const auto a = makeBcKey(src, 0, 0);
	CHECK(a.src.hash == Knodax::assetCacheKey(src.data(), src.size()).hash);  // 同一族哈希不另造
	CHECK(a.src.srcSize == src.size());
	// 只换 format / 只换 role 都必须得到不同的**文件**（键相同就分不开，判据在路径上）
	const auto b = makeBcKey(src, 1, 0);
	const auto c = makeBcKey(src, 0, 2);
	CHECK(Knodax::bcCachePath(a) != Knodax::bcCachePath(b));
	CHECK(Knodax::bcCachePath(a) != Knodax::bcCachePath(c));
	// 源字节不同 ⟹ 键不同（纯函数那一半）
	const auto other = makeBytes(2048, 6);
	CHECK(Knodax::bcCachePath(makeBcKey(other, 0, 0)) != Knodax::bcCachePath(a));
	// 同输入同输出（确定性，否则缓存每次启动都重建）
	CHECK(Knodax::bcCachePath(makeBcKey(src, 0, 0)) == Knodax::bcCachePath(a));
}

TEST_CASE("bc 同图不同 role 是两个条目——baseColor 与 orm 不许互相顶替（实测回来的判据）") {
	const auto src = makeBytes(1500, 11);
	const auto base = makeBcKey(src, 0, 0);   // baseColor → BC7
	const auto orm = makeBcKey(src, 0, 2);    // orm      → BC7（format 相同！）
	ScopedBcCacheFile g1{base}, g2{orm};
	auto f1 = makeBc(1), f2 = makeBc(2);
	f1.info.role = 0;  // 载荷描述里的 role 必须与键一致（不一致就是上面那条顶替判据该拒的）
	f2.info.role = 2;
	Knodax::bcCacheStore(base, f1.info, f1.blocks, "t.base");
	Knodax::bcCacheStore(orm, f2.info, f2.blocks, "t.orm");
	// 两份都在（若文件名不含 role，第二条 store 会**覆盖**第一条）
	CHECK(std::filesystem::exists(Knodax::bcCachePath(base)));
	CHECK(std::filesystem::exists(Knodax::bcCachePath(orm)));
	const auto l1 = Knodax::bcCacheLoad(base, "t.base");
	const auto l2 = Knodax::bcCacheLoad(orm, "t.orm");
	REQUIRE(l1.has_value());
	REQUIRE(l2.has_value());
	CHECK(l1->info.role == 0u);
	CHECK(l2->info.role == 2u);
	CHECK(l1->blocks == f1.blocks);
	CHECK(l2->blocks == f2.blocks);
}

TEST_CASE("bc store → load：头部就是磁盘契约，payload 逐字节往返") {
	const auto src = makeBytes(1000, 3);
	const auto key = makeBcKey(src, 0, 0);
	ScopedBcCacheFile guard{key};
	const auto f = makeBc(9);
	const auto before = bcSnap();
	Knodax::bcCacheStore(key, f.info, f.blocks, "t");
	CHECK(Knodax::bcCacheCounters() - before == BcDelta{0, 0, 0, 1});
	const auto bytes = readAll(Knodax::bcCachePath(key));
	REQUIRE(bytes.size() == kBcHeaderBytes + f.blocks.size());
	CHECK(std::string_view(reinterpret_cast<const char*>(bytes.data()), 8) == "KDXBCX01");
	CHECK(headU32(bytes, 8) == kBcFormatVersion);
	CHECK(headU32(bytes, 12) == f.info.width);
	CHECK(headU32(bytes, 16) == f.info.height);
	CHECK(headU32(bytes, 20) == f.info.levels);
	CHECK(headU32(bytes, 24) == f.info.format);
	CHECK(headU32(bytes, 28) == f.info.role);
	CHECK(headU32(bytes, 32) == Knodax::kBcEncoderVersion);
	CHECK(headU32(bytes, 36) == kBcBytesPerBlock);
	CHECK(headU64(bytes, 40) == key.src.srcSize);
	CHECK(headU64(bytes, 48) == key.src.hash);
	CHECK(headU64(bytes, 56) == f.blocks.size());
	CHECK(headU64(bytes, 64) == fnvWords(f.blocks, kPayloadSeed));
	CHECK(headU64(bytes, 72) == 16);  // == width*height（闭式，不读被测实现）
	CHECK(headU64(bytes, 80) == 0);   // reserved 必须是 0（下一版才有位置加字段）
	CHECK(headU64(bytes, 88) == 0);
	CHECK(headU32(bytes, 288) == 0);  // reserved
	CHECK(headU32(bytes, 292) == 0);  // reserved
	CHECK(headU64(bytes, 1320) == 0);
	for (uint32_t l = 0; l < f.info.levels; ++l) {
		CHECK(headU64(bytes, kBcLevelOffsetBase + 8 * l) == f.info.levelOffset[l]);
		CHECK(headU32(bytes, kBcLevelBlocksBase + 4 * l) == f.info.levelBlocks[l]);
	}
	// 未用的级槽写 0（不是"没写"）：让同一份产物两次写盘的字节逐位相同
	CHECK(headU64(bytes, kBcLevelOffsetBase + 8 * f.info.levels) == 0);
	CHECK(std::equal(f.blocks.begin(), f.blocks.end(),
		bytes.begin() + static_cast<ptrdiff_t>(kBcHeaderBytes)));

	const auto hit = Knodax::bcCacheLoad(key, "t");
	REQUIRE(hit.has_value());
	CHECK(hit->blocks == f.blocks);
	CHECK(hit->info.levelOffset == f.info.levelOffset);
	CHECK(hit->info.alphaHist == f.info.alphaHist);
	CHECK(Knodax::bcCacheCounters() - before == BcDelta{1, 0, 0, 1});
}

TEST_CASE("bc 截断的文件被拒、并删除") {
	const auto src = makeBytes(900, 13);
	const auto key = makeBcKey(src, 0, 0);
	ScopedBcCacheFile guard{key};
	const auto f = makeBc(4);
	auto bytes = buildBcFile(key, f);
	bytes.resize(bytes.size() - 8);  // 砍掉最后 8 个 payload 字节（头部逐位不动）
	writeAll(Knodax::bcCachePath(key), bytes);
	const auto before = bcSnap();
	CHECK_FALSE(Knodax::bcCacheLoad(key, "t").has_value());
	CHECK(Knodax::bcCacheCounters() - before == BcDelta{0, 1, 1, 0});
	CHECK_FALSE(guard.exists());
}

TEST_CASE("bc 不足头部长度的文件被拒并删除（1328 字节头是硬判据）") {
	const auto src = makeBytes(900, 14);
	const auto key = makeBcKey(src, 0, 0);
	ScopedBcCacheFile guard{key};
	writeAll(Knodax::bcCachePath(key), std::vector<uint8_t>(kBcHeaderBytes - 1, 0xAB));
	const auto before = bcSnap();
	CHECK_FALSE(Knodax::bcCacheLoad(key, "t").has_value());
	CHECK(Knodax::bcCacheCounters() - before == BcDelta{0, 1, 1, 0});
	CHECK_FALSE(guard.exists());
}

TEST_CASE("bc 载荷版本不符的文件被拒并删除") {
	const auto src = makeBytes(900, 15);
	const auto key = makeBcKey(src, 0, 0);
	ScopedBcCacheFile guard{key};
	auto bytes = buildBcFile(key, makeBc(6));
	pokeU32(bytes, 8, kBcFormatVersion + 1);
	writeAll(Knodax::bcCachePath(key), bytes);
	const auto before = bcSnap();
	CHECK_FALSE(Knodax::bcCacheLoad(key, "t").has_value());
	CHECK(Knodax::bcCacheCounters() - before == BcDelta{0, 1, 1, 0});
	CHECK_FALSE(guard.exists());
}

TEST_CASE("bc magic 不符的文件被拒并删除") {
	const auto src = makeBytes(900, 16);
	const auto key = makeBcKey(src, 0, 0);
	ScopedBcCacheFile guard{key};
	auto bytes = buildBcFile(key, makeBc(7));
	std::memcpy(bytes.data(), "KDXBCX99", 8);
	writeAll(Knodax::bcCachePath(key), bytes);
	const auto before = bcSnap();
	CHECK_FALSE(Knodax::bcCacheLoad(key, "t").has_value());
	CHECK(Knodax::bcCacheCounters() - before == BcDelta{0, 1, 1, 0});
	CHECK_FALSE(guard.exists());
}

TEST_CASE("bc format 与键不符（同图不同格式互相顶替）被拒并删除") {
	const auto src = makeBytes(900, 17);
	const auto key = makeBcKey(src, /*format=*/1, 1);  // 键要 BC5/normal
	ScopedBcCacheFile guard{key};
	auto f = makeBc(8);
	f.info.format = 0;  // 文件里写的是 BC7 —— 其余全部自洽
	auto bytes = buildBcFile(key, f);
	writeAll(Knodax::bcCachePath(key), bytes);
	const auto before = bcSnap();
	CHECK_FALSE(Knodax::bcCacheLoad(key, "t").has_value());
	CHECK(Knodax::bcCacheCounters() - before == BcDelta{0, 1, 1, 0});
	CHECK_FALSE(guard.exists());
}

TEST_CASE("bc role 与键不符（同图同格式、不同语义槽互相顶替）被拒并删除") {
	const auto src = makeBytes(900, 18);
	const auto key = makeBcKey(src, 0, /*role=*/2);  // 键要 orm
	ScopedBcCacheFile guard{key};
	auto f = makeBc(8);
	f.info.role = 0;  // 文件里写的是 baseColor，format 与键相同 ⟹ 只有 role 这条拦得住
	auto bytes = buildBcFile(key, f);
	writeAll(Knodax::bcCachePath(key), bytes);
	const auto before = bcSnap();
	CHECK_FALSE(Knodax::bcCacheLoad(key, "t").has_value());
	CHECK(Knodax::bcCacheCounters() - before == BcDelta{0, 1, 1, 0});
	CHECK_FALSE(guard.exists());
}

TEST_CASE("bc 文件身份与键不符（改名 / 拷错 / 64 位哈希碰撞）被拒并删除") {
	const auto src = makeBytes(900, 19);
	const auto key = makeBcKey(src, 0, 0);
	ScopedBcCacheFile guard{key};
	auto bytes = buildBcFile(key, makeBc(10));
	pokeU64(bytes, 48, headU64(bytes, 48) ^ 0x1ull);  // 只动 srcHash，srcSize 保持正确
	writeAll(Knodax::bcCachePath(key), bytes);
	const auto before = bcSnap();
	CHECK_FALSE(Knodax::bcCacheLoad(key, "t").has_value());
	CHECK(Knodax::bcCacheCounters() - before == BcDelta{0, 1, 1, 0});
	CHECK_FALSE(guard.exists());
}

TEST_CASE("bc 头部源长度与键不符（哈希完好）被拒并删除") {
	const auto src = makeBytes(900, 20);
	const auto key = makeBcKey(src, 0, 0);
	ScopedBcCacheFile guard{key};
	auto bytes = buildBcFile(key, makeBc(11));
	pokeU64(bytes, 40, key.src.srcSize + 1);  // 只动 srcSize，srcHash 逐位保持正确
	writeAll(Knodax::bcCachePath(key), bytes);
	const auto before = bcSnap();
	CHECK_FALSE(Knodax::bcCacheLoad(key, "t").has_value());
	CHECK(Knodax::bcCacheCounters() - before == BcDelta{0, 1, 1, 0});
	CHECK_FALSE(guard.exists());
}

TEST_CASE("bc payload 翻一个字节（头部逐位不动）必须被拒并删除") {
	const auto src = makeBytes(900, 21);
	const auto key = makeBcKey(src, 0, 0);
	ScopedBcCacheFile guard{key};
	const auto f = makeBc(12);
	auto bytes = buildBcFile(key, f);
	bytes[kBcHeaderBytes + 3] ^= 0xFF;  // 只翻 BC 块里一个字节
	writeAll(Knodax::bcCachePath(key), bytes);
	const auto before = bcSnap();
	CHECK_FALSE(Knodax::bcCacheLoad(key, "t").has_value());
	CHECK(Knodax::bcCacheCounters() - before == BcDelta{0, 1, 1, 0});
	CHECK_FALSE(guard.exists());
}

TEST_CASE("bc payload 校验和被改坏（产物完好）也被拒并删除") {
	const auto src = makeBytes(900, 22);
	const auto key = makeBcKey(src, 0, 0);
	ScopedBcCacheFile guard{key};
	auto bytes = buildBcFile(key, makeBc(12));
	pokeU64(bytes, 64, headU64(bytes, 64) ^ 0x2ull);
	writeAll(Knodax::bcCachePath(key), bytes);
	const auto before = bcSnap();
	CHECK_FALSE(Knodax::bcCacheLoad(key, "t").has_value());
	CHECK(Knodax::bcCacheCounters() - before == BcDelta{0, 1, 1, 0});
	CHECK_FALSE(guard.exists());
}

TEST_CASE("bc 级偏移写歪（头部内部不自洽）必须被拒——上传侧拿它当 bufferOffset") {
	const auto src = makeBytes(900, 23);
	const auto key = makeBcKey(src, 0, 0);
	ScopedBcCacheFile guard{key};
	auto bytes = buildBcFile(key, makeBc(13));
	// 把 level1 的偏移从 16 改成 24：payloadBytes 与 alphaHistSum 都逐位不动，
	// 只有"级偏移必须从前级末尾续上"这一条内部判据能拦住它。
	pokeU64(bytes, kBcLevelOffsetBase + 8, 24);
	writeAll(Knodax::bcCachePath(key), bytes);
	const auto before = bcSnap();
	CHECK_FALSE(Knodax::bcCacheLoad(key, "t").has_value());
	CHECK(Knodax::bcCacheCounters() - before == BcDelta{0, 1, 1, 0});
	CHECK_FALSE(guard.exists());
}

TEST_CASE("bc payloadBytes 与各级 block 数之和不符被拒并删除") {
	const auto src = makeBytes(900, 24);
	const auto key = makeBcKey(src, 0, 0);
	ScopedBcCacheFile guard{key};
	auto bytes = buildBcFile(key, makeBc(14));
	pokeU64(bytes, 56, kBcBytesPerBlock * 2 + 16);  // 声明得比级和多
	writeAll(Knodax::bcCachePath(key), bytes);
	const auto before = bcSnap();
	CHECK_FALSE(Knodax::bcCacheLoad(key, "t").has_value());
	CHECK(Knodax::bcCacheCounters() - before == BcDelta{0, 1, 1, 0});
	CHECK_FALSE(guard.exists());
}

TEST_CASE("bc alphaHist 桶数和与头部字段不符被拒并删除（payload 校验和盖不到这一段）") {
	const auto src = makeBytes(900, 25);
	const auto key = makeBcKey(src, 0, 0);
	ScopedBcCacheFile guard{key};
	auto bytes = buildBcFile(key, makeBc(15));
	pokeU32(bytes, kBcAlphaHistBase + 4 * 77, 5);  // 往一个空桶里加 5，sum 字段不动
	writeAll(Knodax::bcCachePath(key), bytes);
	const auto before = bcSnap();
	CHECK_FALSE(Knodax::bcCacheLoad(key, "t").has_value());
	CHECK(Knodax::bcCacheCounters() - before == BcDelta{0, 1, 1, 0});
	CHECK_FALSE(guard.exists());
}

TEST_CASE("bc 未命中不创建文件（反向半边：早退分支真的在，且不误记 corrupt）") {
	const auto src = makeBytes(64, 26);
	const auto key = makeBcKey(src, 0, 0);
	const auto before = bcSnap();
	CHECK_FALSE(Knodax::bcCacheLoad(key, "t").has_value());
	CHECK(Knodax::bcCacheCounters() - before == BcDelta{0, 1, 0, 0});
	CHECK_FALSE(std::filesystem::exists(Knodax::bcCachePath(key)));
}

TEST_CASE("bc 不自洽的载荷拒写——不产出下次必被自己拒掉的文件") {
	const auto src = makeBytes(64, 27);
	const auto key = makeBcKey(src, 0, 0);
	ScopedBcCacheFile guard{key};
	const uint64_t beforeWrites = Knodax::bcCacheCounters().writes;
	// ① levels = 0（级链为空，payloadBytes 恒 0，与真实 blocks 长度矛盾）
	auto empty = makeBc(16);
	empty.info.levels = 0;
	Knodax::bcCacheStore(key, empty.info, empty.blocks, "t");
	CHECK_FALSE(guard.exists());
	// ② 偏移不连续（level1 指到 999）
	auto crooked = makeBc(17);
	crooked.info.levelOffset[1] = 999;
	Knodax::bcCacheStore(key, crooked.info, crooked.blocks, "t");
	CHECK_FALSE(guard.exists());
	// ③ blocks 长度与级和不符
	auto shorty = makeBc(18);
	shorty.blocks.resize(kBcBytesPerBlock);  // 两级要 32B，只给 16B
	Knodax::bcCacheStore(key, shorty.info, shorty.blocks, "t");
	CHECK_FALSE(guard.exists());
	// 三条都没计 writes：写盘失败不计数（与「写成功才 +1」是同一条判据的两半）
	CHECK(Knodax::bcCacheCounters().writes - beforeWrites == 0u);
}

TEST_CASE("bc 重复 store 是覆盖不是追加，且不留下临时文件") {
	const auto src = makeBytes(64, 28);
	const auto key = makeBcKey(src, 0, 0);
	ScopedBcCacheFile guard{key};
	Knodax::bcCacheStore(key, makeBc(19).info, makeBc(19).blocks, "t");
	const auto second = makeBc(20);
	Knodax::bcCacheStore(key, second.info, second.blocks, "t");
	const auto bytes = readAll(Knodax::bcCachePath(key));
	CHECK(bytes.size() == kBcHeaderBytes + second.blocks.size());  // 覆盖，不是两份拼起来
	bool readable = false;
	CHECK_FALSE(anyTmpLeftover(Knodax::bcCachePath(key), readable));
	CHECK(readable);
}

TEST_SUITE_END();
