module;
#include <doctest/doctest.h>
#include <initializer_list>  // 花括号 for / {a,b} 实参：initializer_list 不经 import 传递（modules 坑）
/**
 * test_file_io —— 全仓唯一文件 IO 出口（`kdx/base/core/file_io.cppm`）的判据。
 *
 * ## 判据（每条都对着一处真实错法，不是"接口存在"）
 * 1. **"打不开"与"存在但为空"必须分开**：前者 nullopt、后者空 Bytes。读成一样 = "上次写崩
 *    的现场"被当成首次运行 ⟹ 缓存 / 判据产物静默重建，"没产出"与"没读到"再也分不开。
 * 2. **`writeIfChanged` 一正一反成对**："永远跳过"的假实现能骗过"内容相同不重写"，只有
 *    "内容变了必须重刷"那半拦得住；同长度不同内容（换机位时 bin 尺寸不变、内容全变）单列。
 * 3. **原子写不留半份**：`writeBytesAtomic` / `AtomicWriter::commit` 之后目标可读、目录里
 *    没有 `.tmp` 残留；失败（父目录不存在）返回 false 且同样不留残留。
 * 4. **Reader/Writer 的口径**：`readSome` 分块拼回来 = 原文（哈希类消费者的前提）；
 *    `readExact` 短读必须 false（不能把截断当读满）。Writer 的 Append 真的追加。
 *
 * ## 变异红线（改哪一行会让我红）
 *  M1 `readBytes` 把空文件也返回 nullopt → 「存在但为空」用例红。
 *  M2 `writeIfChanged` 恒 `changed=false / return true`（不写）→ ①③④⑤ 全红。
 *  M3 `writeIfChanged` 只比长度不比字节 → ④（同长度不同内容）红。
 *  M4 `writeBytesAtomic` 直接写目标（不走 tmp+rename）→ ③ 的「无 .tmp 残留」与
 *     「失败不留残留」在"写一半"的形态上看不出差异，但 ③ 用"目录不存在 → false"配合
 *     「目标不会被创建」两半钉住；把 tmp 名改成固定名 → 同名的两次并发写不可测，
 *     由 `file_io_home_checks` 的源码判据 + 这里的「无残留」共同兜底。
 *  M5 `Reader::readExact` 改成"读到多少算多少" → ③ 的短读用例红。
 */
export module test_file_io;

import kdxstd;
import file_io;

namespace Knodax::testing {

using namespace Knodax;

namespace {

namespace fs = std::filesystem;

/** 本进程唯一的一次性工作目录（静态地址 = 逐进程不同，和 file_io 的 tmp 盐同款；不用 random_device）。 */
fs::path makeWorkDir() {
	static const int anchor = 0;
	const fs::path dir = fs::temp_directory_path()
		/ ("kdx_file_io_" + std::to_string(reinterpret_cast<std::size_t>(&anchor)));
	std::error_code ec;
	fs::remove_all(dir, ec);
	REQUIRE_MESSAGE(fs::create_directories(dir, ec), "建临时目录失败: " << dir.string());
	return dir;
}

/** 目录里是否还有 `.tmp` 残留（原子写的"不留半份"读数）。 */
bool hasTmpResidue(const fs::path& dir) {
	std::error_code ec;
	for (const auto& e : fs::directory_iterator(dir, ec))
		if (e.path().extension() == ".tmp")
			return true;
	return false;
}

std::vector<std::uint8_t> bytesOf(std::initializer_list<int> values) {
	std::vector<std::uint8_t> out;
	for (const int v : values)
		out.push_back(static_cast<std::uint8_t>(v));
	return out;
}

}  // namespace

TEST_CASE("file_io：打不开 ≠ 存在但为空（整读 / 文本 / 可读探测）") {
	const fs::path dir = makeWorkDir();
	const fs::path missing = dir / "missing.bin";
	const fs::path empty = dir / "empty.bin";
	const fs::path text = dir / "note.lua";

	// 阴性半：不存在的文件必须 nullopt（调用方据此走"没有这份配置"）。
	CHECK_FALSE(file_io::readBytes(missing).has_value());
	CHECK_FALSE(file_io::readText(missing).has_value());
	CHECK_FALSE(file_io::readable(missing));

	// 阳性半：存在但为空 → **engaged 的空**（这半是 M1 的靶子）。
	REQUIRE(file_io::writeBytes(empty, std::span<const std::uint8_t>{}));
	const auto emptyBytes = file_io::readBytes(empty);
	REQUIRE(emptyBytes.has_value());
	CHECK(emptyBytes->empty());
	const auto emptyText = file_io::readText(empty);
	REQUIRE(emptyText.has_value());
	CHECK(emptyText->empty());
	CHECK(file_io::readable(empty));

	// 内容往返（含 0 字节 / 255 两端，别只测可打印 ASCII）。
	const auto payload = bytesOf({ 0, 1, 2, 127, 128, 255 });
	REQUIRE(file_io::writeBytes(empty, std::span<const std::uint8_t>(payload)));
	const auto back = file_io::readBytes(empty);
	REQUIRE(back.has_value());
	CHECK(*back == payload);

	// 文本口径：整写 → 整读逐字节相同（不做换行转换）。
	const std::string source = "return { a = 1 }\n-- 注释\n";
	REQUIRE(file_io::writeText(text, source));
	const auto readText = file_io::readText(text);
	REQUIRE(readText.has_value());
	CHECK(*readText == source);

	// 覆盖写要真的截断（旧尾巴残留 = "文件比内容长"，缓存头部核对必炸）。
	REQUIRE(file_io::writeText(text, "short"));
	const auto shortened = file_io::readText(text);
	REQUIRE(shortened.has_value());
	CHECK(*shortened == "short");

	std::error_code ec;
	fs::remove_all(dir, ec);
}

TEST_CASE("file_io：writeIfChanged 内容变了才换文件（一正一反成对 + 四种边界）") {
	// 🔴 成对的必要性：**"相同就跳过"这类判据单独一条必假**——"永远跳过、什么都不写"的假
	// 实现能骗过"第二次不重写"，只有"内容变了必须重刷"那半拦得住。两条都在本用例里。
	const fs::path dir = makeWorkDir();
	const fs::path blob = dir / "blob.bin";
	bool changed = false;

	// ① 目标不存在 → 必须写（"没有可比对象"不能读成"相同"）。
	CHECK_FALSE(file_io::readBytes(blob).has_value());
	REQUIRE(file_io::writeIfChanged(blob, std::span<const std::uint8_t>(bytesOf({ 1, 2, 3 })),
		changed));
	CHECK(changed);
	REQUIRE(file_io::readBytes(blob).has_value());
	CHECK(file_io::readBytes(blob)->size() == 3u);
	std::error_code ec;
	const auto t1 = fs::last_write_time(blob, ec);

	// ② 反半之一：同内容再写 → 不重写、mtime 逐位不动（唯一能机器验证"确实没碰磁盘"的读数）。
	REQUIRE(file_io::writeIfChanged(blob, std::span<const std::uint8_t>(bytesOf({ 1, 2, 3 })),
		changed));
	CHECK_FALSE(changed);
	CHECK(fs::last_write_time(blob, ec) == t1);

	// ③ 反半之二：内容变了必须重刷（"永远跳过"的假实现在 ② 上全绿，只有这条拦得住）。
	REQUIRE(file_io::writeIfChanged(blob, std::span<const std::uint8_t>(bytesOf({ 9, 9 })),
		changed));
	CHECK(changed);
	const auto afterChange = file_io::readBytes(blob);
	REQUIRE(afterChange.has_value());
	CHECK(afterChange->size() == 2u);

	// ④ 长度相同、内容不同 → 也必须重刷（换机位时 rays/hits 字节数不变、内容全变）。
	REQUIRE(file_io::writeIfChanged(blob, std::span<const std::uint8_t>(bytesOf({ 1, 1 })),
		changed));
	CHECK(changed);
	const auto sameLength = file_io::readBytes(blob);
	REQUIRE(sameLength.has_value());
	REQUIRE(sameLength->size() == 2u);
	CHECK((*sameLength)[0] == 1);
	CHECK((*sameLength)[1] == 1);

	// ⑤ "存在但为空" ≠ "不存在"：空文件是上次写崩的现场，必须当成"要重刷"。
	const fs::path empty = dir / "empty.bin";
	REQUIRE(file_io::writeBytes(empty, std::span<const std::uint8_t>{}));
	REQUIRE(file_io::readBytes(empty).has_value());
	CHECK(file_io::readBytes(empty)->empty());
	REQUIRE(file_io::writeIfChanged(empty, std::span<const std::uint8_t>(bytesOf({ 7 })),
		changed));
	CHECK(changed);
	CHECK(file_io::readBytes(empty)->size() == 1u);

	// ⑥ 写空内容：首次产出空文件，第二次判"相同"跳过（别让空数组走特殊路径）。
	const fs::path zero = dir / "zero.bin";
	REQUIRE(file_io::writeIfChanged(zero, std::span<const std::uint8_t>{}, changed));
	CHECK(changed);
	REQUIRE(file_io::readBytes(zero).has_value());
	REQUIRE(file_io::writeIfChanged(zero, std::span<const std::uint8_t>{}, changed));
	CHECK_FALSE(changed);

	// ⑦ 不留垃圾：任何一次调用之后都不能有 `.tmp` 残留。
	CHECK_FALSE(hasTmpResidue(dir));

	fs::remove_all(dir, ec);
}

TEST_CASE("file_io：原子写（整写 + 流式）落到目标、失败不留残留") {
	const fs::path dir = makeWorkDir();
	const fs::path blob = dir / "atomic.bin";

	// 整写：目标先有旧内容 → 原子替换成新内容。
	REQUIRE(file_io::writeText(blob, "old-and-longer"));
	REQUIRE(file_io::writeTextAtomic(blob, "new"));
	REQUIRE(file_io::readText(blob).has_value());
	CHECK(*file_io::readText(blob) == "new");
	CHECK_FALSE(hasTmpResidue(dir));

	// 流式原子写：头 + 载荷两段（资产缓存 / rtgi 缓存的真实形态）。
	const auto head = bytesOf({ 1, 2 });
	const auto payload = bytesOf({ 3, 4, 5, 6 });
	{
		file_io::AtomicWriter out{blob};
		REQUIRE(out.good());
		REQUIRE(out.write(std::span<const std::uint8_t>(head)));
		REQUIRE(out.write(std::span<const std::uint8_t>(payload)));
		REQUIRE(out.commit());
	}
	const auto twoPart = file_io::readBytes(blob);
	REQUIRE(twoPart.has_value());
	CHECK(*twoPart == bytesOf({ 1, 2, 3, 4, 5, 6 }));
	CHECK_FALSE(hasTmpResidue(dir));

	// 未 commit 就析构 = 删 tmp、目标原样（"进程中途退出不留半份成品"）。
	{
		file_io::AtomicWriter out{blob};
		REQUIRE(out.good());
		REQUIRE(out.write(std::span<const std::uint8_t>(bytesOf({ 9, 9, 9 }))));
	}  // 故意不 commit
	REQUIRE(file_io::readBytes(blob).has_value());
	CHECK(*file_io::readBytes(blob) == bytesOf({ 1, 2, 3, 4, 5, 6 }));
	CHECK_FALSE(hasTmpResidue(dir));

	// 失败路径：父目录不存在 → false，且不得凭空建出目标 / 残留 tmp。
	const fs::path orphan = dir / "no_such_dir" / "x.bin";
	CHECK_FALSE(file_io::writeBytesAtomic(orphan, std::span<const std::uint8_t>(bytesOf({ 1 }))));
	CHECK_FALSE(file_io::writeBytes(orphan, std::span<const std::uint8_t>(bytesOf({ 1 }))));
	CHECK_FALSE(fs::exists(orphan));
	CHECK_FALSE(fs::exists(orphan.parent_path()));
	CHECK_FALSE(hasTmpResidue(dir));

	std::error_code ec;
	fs::remove_all(dir, ec);
}

TEST_CASE("file_io：Reader 分块拼回原文、readExact 短读拒绝；Writer 追加") {
	const fs::path dir = makeWorkDir();
	const fs::path blob = dir / "stream.bin";
	std::vector<std::uint8_t> source;
	for (int i = 0; i < 100; ++i)
		source.push_back(static_cast<std::uint8_t>(i));
	REQUIRE(file_io::writeBytes(blob, std::span<const std::uint8_t>(source)));

	// ① 分块读（SHA1 / 内容哈希的形态）：小 chunk 也能一比一拼回。
	{
		file_io::Reader in{blob};
		REQUIRE(in.good());
		std::vector<std::uint8_t> chunk(7);
		std::vector<std::uint8_t> assembled;
		for (;;) {
			const std::size_t got = in.readSome(chunk);
			if (got == 0)
				break;
			assembled.insert(assembled.end(), chunk.begin(), chunk.begin() + got);
		}
		CHECK_FALSE(in.bad());
		CHECK(assembled == source);
	}

	// ② readExact：够 → true；多要一字节 → false（截断不能被当读满）。
	{
		file_io::Reader in{blob};
		std::vector<std::uint8_t> exact(source.size());
		REQUIRE(in.readExact(exact));
		CHECK(exact == source);
	}
	{
		file_io::Reader in{blob};
		std::vector<std::uint8_t> tooLong(source.size() + 1);
		CHECK_FALSE(in.readExact(tooLong));
	}

	// ③ 不存在的文件：good() 立即 false（不能"读到 0 字节"就算正常收尾）。
	{
		file_io::Reader in{dir / "nope.bin"};
		CHECK_FALSE(in.good());
	}

	// ④ Writer：Truncate 覆盖、Append 追加。
	{
		file_io::Writer out{blob};
		REQUIRE(out.good());
		REQUIRE(out.write(std::string_view{"abc"}));
		REQUIRE(out.flush());
	}
	{
		file_io::Writer out{blob, file_io::Writer::Mode::Append};
		REQUIRE(out.good());
		REQUIRE(out.write(std::string_view{"de"}));
		REQUIRE(out.flush());
	}
	const auto appended = file_io::readText(blob);
	REQUIRE(appended.has_value());
	CHECK(*appended == "abcde");
	CHECK_FALSE(hasTmpResidue(dir));

	std::error_code ec;
	fs::remove_all(dir, ec);
}

}  // namespace Knodax::testing
