module;
/**
 * file_io —— 全仓**唯一**的文件流出口（kdxbase，纯 CPU、零设备、零 Vulkan）。
 *
 * ## 为什么有这条缝（收口，不是新功能）
 * 2026-12-29 收口前，仓库里有四十多处各写各的 `std::ifstream` / `std::ofstream` /
 * `std::fopen`：整读有四种写法（ate+tellg / istreambuf_iterator / 4096 缓冲循环 /
 * fseek+ftell），原子写有四种（各自拼 `.tmp` 名，有的干脆直接截断），"文件在不在"
 * 用 `ifstream probe` 探了八遍，`char*` / `uint8_t*` / `std::byte*` 的
 * reinterpret_cast 散在十几个调用点。这些副本单看没有一份是错的，但它们**会各自漂**：
 * 原子写（同目录 tmp + rename）恰恰是"半张图被读成命中变少"那类静默错的唯一防线，
 * 而"写失败只出声一次"的抑制口径也只该有一份。
 *
 * 所以本模块的**行为契约只有下面每个函数/类注释里那一份**，散落的流一律收进来。
 * 判据 = 源码检查 `file_io_home_checks`（本文件之外出现 ifstream/ofstream/fstream/
 * fopen/fwrite 即 error）+ `tests/test_file_io.cppm` 的正反用例。
 *
 * ## 为什么住 kdxbase（而不是 app）
 * 它只认识 `<filesystem>` 与 `<fstream>`，不认识 Vulkan / ECS / 渲染图；消费者从
 * app（截图 sidecar）一直到 gfx（rtgi 判据落盘）、scene / game（脚本装载）全层都有。
 * 下游库谁都能 import 它，上游不动 —— 这正是"收口到 base 比收口到 app 好"的那条判据：
 * app 是最上层，收在那里等于让 gfx 反向 import。
 *
 * ## 两类字节货币（`std::byte` / `std::uint8_t`）为什么都给重载
 * 存量两族各占一半（gfx 判据落盘用 `std::byte`，base 缓存/图像解码用 `std::uint8_t`），
 * 而 `std::span` 的范围构造是**元素类型精确**的（`uint8_t* → const std::byte*` 不是隐式
 * 转换）⟹ 只收一种货币就得在几十个调用点写 reinterpret_cast。重载留在本文件 = 那两个
 * `reinterpret_cast` 是**全仓仅有的两份**，且它们各自只出现一次。
 * 同一组重载不构成歧义：实参元素类型决定唯一可行的那一条。
 *
 * ## 两层，不是一个门槛（"读哪些数据种类"的准入面 → 债-232）
 * 本模块只落**字节层**：打开、读/写、原子替换、流式游标。它**不认识** JSON / Lua / glTF /
 * PNG / 自有二进制 —— 格式解码仍住各自的模块（`lua_config` / `gltf_loader` /
 * `image_codec` / `asset_cache` …），它们今天仍可直接吃一个路径。
 * 「允许从磁盘读哪些数据种类」是**数据层**的准入问题（未来大概率收敛成一套自有格式），
 * 题面、现状绕过面与候选判据写进 `docs/还债总账.md` 债-232；本批只保证字节层只有一个门，
 * 让那层将来是**加法**（新 loader 都落在本模块的分区上），而不是又一次全仓改签名。
 *
 * ## 口径（每条都有测试，改这里先改 tests/test_file_io.cppm）
 * 1. **"打不开"与"存在但为空"是两件事**：前者 = `std::nullopt`，后者 = 空 Bytes。
 *    把空文件读成"没有文件"会让"上次写崩的现场"被当成首次运行，于是静默重建。
 * 2. **原子 = 同目录唯一 tmp + `rename`**：读者要么看到旧的完整版本，要么看到新的完整
 *    版本，永远看不到半份。tmp 名逐次唯一（静态地址盐 + 进程内序号），理由与"为什么不用
 *    `unique_path`/`getpid()`" → `asset_cache_disk.cppm` 文件头判断 1（实现已搬到这里）。
 * 3. **不做 fsync**：原子性由 rename 给，不承诺掉电持久（读者见到半份才是要防的错）。
 * 4. **写失败只返回 false，不在这里出声**：日志归 kdxlogger、抑制计数归各子系统自己的
 *    口径（资产缓存"405 张图各报一次会淹日志"的抑制在 `asset_cache`，不在通用 IO 层）。
 */

export module file_io;
import kdxstd;

namespace Knodax {
export {
namespace file_io {

/** 整读的字节容器（`uint8_t` 族；`std::byte` 族由 `std::byte` 重载吃）。 */
using Bytes = std::vector<std::uint8_t>;

/**
 * 整读一个文件（一次分配 + 一次 read；不要拿逐段循环搬）。
 * @param path 文件路径
 * @return 打不开 / 取不到长度 / 短读 → `std::nullopt`；**存在但为空 → 空 Bytes**（口径 1）
 */
[[nodiscard]] std::optional<Bytes> readBytes(const std::filesystem::path& path) {
	Bytes bytes;
	std::ifstream in{path, std::ios::binary | std::ios::ate};
	if (!in.is_open())
		return std::nullopt;
	const std::streamoff size = in.tellg();
	if (size < 0)
		return std::nullopt;
	bytes.resize(static_cast<std::size_t>(size));
	if (size > 0) {
		in.seekg(0);
		in.read(reinterpret_cast<char*>(bytes.data()), size);
		if (!in)
			return std::nullopt;
	}
	return bytes;
}

/**
 * 整读一个文本文件（Lua 配置 / 脚本 / 清单）。
 * @param path 文件路径
 * @return 口径同 readBytes（打不开 → `std::nullopt`，空文件 → 空串）
 */
[[nodiscard]] std::optional<std::string> readText(const std::filesystem::path& path) {
	auto bytes = readBytes(path);
	if (!bytes)
		return std::nullopt;
	return std::string(reinterpret_cast<const char*>(bytes->data()), bytes->size());
}

/**
 * 文件存在且能打开读（取代散落的 `std::ifstream probe{path}; probe.is_open()`）。
 *
 * 语义刻意与那个 probe **逐位相同**：问的是"能不能打开读"，不是"存在"——配置装载器
 * 拿它分「没有这份配置 → 用默认值」与「有但读不了 → 报错」。两条路不能合并。
 * @param path 文件路径
 * @return true = 能打开读
 */
[[nodiscard]] bool readable(const std::filesystem::path& path) {
	std::ifstream probe{path};
	return probe.is_open();
}

namespace detail {

/** `<final>.<seq>.<salt>.tmp`：同目录 + 逐次唯一（口径 2）。 */
[[nodiscard]] inline std::filesystem::path tmpPathFor(const std::filesystem::path& finalPath) {
	static const std::size_t anchor = 0;  // 静态地址 = PIE + ASLR ⟹ 逐进程不同
	// 序号是原子：本模块现在是**全仓共用**的落盘入口，多线程写各自文件时共用这一个计数器，
	// 非原子 `++` 的数据竞争会让两个写者拿到同一个临时名（= 互相覆盖半份文件）。
	static std::atomic<std::size_t> seq = 0;
	return std::filesystem::path(finalPath.string() + "." + std::to_string(++seq) + "."
		+ std::to_string(reinterpret_cast<std::size_t>(&anchor)) + ".tmp");
}

}  // namespace detail

/**
 * 原子流式写：写进同目录唯一 tmp，`commit()` 才 rename 到目标（口径 2）。
 *
 * 用于**分几段写、又不允许读者看到半份**的载荷（资产缓存：头 + 载荷；rtgi 网格缓存）。
 * 一次性整写别用它 —— 那是 `writeBytesAtomic`。
 * 未 `commit()` 就析构 = 删掉 tmp（进程中途退出也不会留下半份成品）。
 */
class AtomicWriter {
public:
	/**
	 * 打开目标路径对应的临时文件。
	 * @param target 最终目标路径（父目录必须已存在）
	 */
	explicit AtomicWriter(const std::filesystem::path& target)
		: target{target}, tmp{detail::tmpPathFor(target)},
		  out{tmp, std::ios::binary | std::ios::trunc} {}
	/** 不可拷贝：一份 tmp 文件对应一个写者（拷贝 = 两个写者争同一个临时名）。 */
	AtomicWriter(const AtomicWriter&) = delete;
	/** 不可拷贝赋值（同上）。 */
	AtomicWriter& operator=(const AtomicWriter&) = delete;
	/** 未 commit 则删 tmp（半份成品不留）。 */
	~AtomicWriter() {
		if (committed)
			return;
		out.close();
		std::error_code ec;
		std::filesystem::remove(tmp, ec);
	}

	/** 临时文件打开成功？ */
	[[nodiscard]] bool good() const noexcept { return out.is_open() && out.good(); }
	/**
	 * 写一段字节。
	 * @param bytes 内容（`std::byte` / `std::uint8_t` 两族都直接给）
	 * @return true = 写进去了（落盘要看 `commit`）
	 */
	[[nodiscard]] bool write(std::span<const std::byte> bytes) {
		return writeRaw(reinterpret_cast<const char*>(bytes.data()), bytes.size());
	}
	/** `write`（`std::uint8_t` 货币）。 */
	[[nodiscard]] bool write(std::span<const std::uint8_t> bytes) {
		return writeRaw(reinterpret_cast<const char*>(bytes.data()), bytes.size());
	}
	/** `write`（文本货币）。 */
	[[nodiscard]] bool write(std::string_view text) {
		return writeRaw(text.data(), text.size());
	}
	/**
	 * flush + 关文件 + `rename` 覆盖目标（幂等：重复 commit 返回首次结果）。
	 * @return true = 目标已是新内容；false = 失败且已删 tmp
	 */
	[[nodiscard]] bool commit() {
		if (committed)
			return commitOk;
		committed = true;
		out.flush();
		const bool wrote = out.good();
		out.close();
		if (!wrote) {
			std::error_code ec;
			std::filesystem::remove(tmp, ec);
			commitOk = false;
			return false;
		}
		std::error_code ec;
		std::filesystem::rename(tmp, target, ec);  // 同目录 rename = 覆盖式原子替换
		if (ec) {
			std::error_code ignored;
			std::filesystem::remove(tmp, ignored);
			commitOk = false;
			return false;
		}
		commitOk = true;
		return true;
	}

private:
	/** 落字节的唯一点（三个公开 write 重载都到这里）；@return 流仍良好。 */
	[[nodiscard]] bool writeRaw(const char* data, std::size_t size) {
		if (size > 0)
			out.write(data, static_cast<std::streamsize>(size));
		return out.good();
	}

	std::filesystem::path target;
	std::filesystem::path tmp;
	std::ofstream out;
	bool committed = false;
	bool commitOk = false;
};

/**
 * 流式写（边跑边写：黑盒轨迹这类长生命周期的追加面；写完由调用方 `flush`）。
 *
 * 一次性整写**不要**用它 —— 那是 `writeBytes` / `writeText`；要原子性用 `AtomicWriter`。
 */
class Writer {
public:
	/** 打开模式：覆盖截断 / 追加到尾部。 */
	enum class Mode { Truncate, Append };

	/**
	 * 打开一个文件供流式写。
	 * @param path 目标路径（父目录必须已存在）
	 * @param mode 覆盖截断 / 追加
	 */
	explicit Writer(const std::filesystem::path& path, Mode mode = Mode::Truncate)
		: out{path, std::ios::out | std::ios::binary
			| (mode == Mode::Append ? std::ios::app : std::ios::trunc)} {}
	/** 打开且当前流状态良好？ */
	[[nodiscard]] bool good() const noexcept { return out.is_open() && out.good(); }
	/**
	 * 写一段字节。
	 * @param bytes 内容（`std::byte` / `std::uint8_t` 两族都直接给）
	 * @return true = 写进去了（是否真的落盘还看 `flush`）
	 */
	[[nodiscard]] bool write(std::span<const std::byte> bytes) {
		return writeRaw(reinterpret_cast<const char*>(bytes.data()), bytes.size());
	}
	/** `write`（`std::uint8_t` 货币）。 */
	[[nodiscard]] bool write(std::span<const std::uint8_t> bytes) {
		return writeRaw(reinterpret_cast<const char*>(bytes.data()), bytes.size());
	}
	/** `write`（文本货币）。 */
	[[nodiscard]] bool write(std::string_view text) {
		return writeRaw(text.data(), text.size());
	}
	/** 把缓冲刷到内核；@return true = 流仍良好且 flush 无错。 */
	[[nodiscard]] bool flush() {
		out.flush();
		return out.good();
	}
	/** 关文件（幂等；析构也会关）。 */
	void close() { out.close(); }

private:
	/** 落字节的唯一点（三个公开 write 重载都到这里）；@return 流仍良好。 */
	[[nodiscard]] bool writeRaw(const char* data, std::size_t size) {
		if (size > 0)
			out.write(data, static_cast<std::streamsize>(size));
		return out.good();
	}

	std::ofstream out;
};

/**
 * 流式读（大文件分块消费：SHA1 / 内容哈希 / "头 + 分块载荷"的缓存核对）。
 *
 * 整读一份文件**不要**用它 —— 那是 `readBytes`（一次分配一次 read）。
 */
class Reader {
public:
	/**
	 * 打开一个文件供分块读。
	 * @param path 文件路径
	 */
	explicit Reader(const std::filesystem::path& path)
		: in{path, std::ios::binary} {}
	/** 打开成功？ */
	[[nodiscard]] bool good() const noexcept { return in.is_open() && in.good(); }
	/**
	 * 读出错（不是 EOF）？
	 *
	 * `readSome` 在 EOF 与读错两种情况下都返回 0；"读到一半硬盘掉了"必须能与正常收尾分开
	 * ——否则哈希 / 校验和对一个被截断的流算出一个**看着正常**的值（静默错）。
	 */
	[[nodiscard]] bool bad() const noexcept { return in.bad(); }
	/**
	 * 读最多 `buf.size()` 字节。
	 * @param buf 目标缓冲
	 * @return 实际读到的字节数（0 = EOF 或读错；读错用 `bad()` 区分）
	 */
	[[nodiscard]] std::size_t readSome(std::span<std::byte> buf) {
		return readRaw(reinterpret_cast<char*>(buf.data()), buf.size());
	}
	/** `readSome`（`std::uint8_t` 货币）。 */
	[[nodiscard]] std::size_t readSome(std::span<std::uint8_t> buf) {
		return readRaw(reinterpret_cast<char*>(buf.data()), buf.size());
	}
	/**
	 * 读满 `buf`。
	 * @param buf 目标缓冲
	 * @return true = 读满；false = 短读（EOF）或读错
	 */
	[[nodiscard]] bool readExact(std::span<std::byte> buf) {
		return readSome(buf) == buf.size();
	}
	/** `readExact`（`std::uint8_t` 货币）。 */
	[[nodiscard]] bool readExact(std::span<std::uint8_t> buf) {
		return readSome(buf) == buf.size();
	}

private:
	/** 取字节的唯一点（两个 readSome / 两个 readExact 都到这里）；@return 实得字节数。 */
	[[nodiscard]] std::size_t readRaw(char* data, std::size_t size) {
		if (size == 0)
			return 0;
		in.read(data, static_cast<std::streamsize>(size));
		const auto got = in.gcount();
		return got > 0 ? static_cast<std::size_t>(got) : 0;
	}

	std::ifstream in;
};

/**
 * 整写一个文件（覆盖式截断；中途失败会留下半份 —— 要原子性用 `writeBytesAtomic`）。
 * @param path 目标路径（父目录必须已存在；本函数不建目录）
 * @param bytes 要写的字节（`std::byte` / `std::uint8_t` 两族都直接给）
 * @return true = 打开且写完
 */
[[nodiscard]] bool writeBytes(const std::filesystem::path& path, std::span<const std::byte> bytes) {
	Writer out{path};
	return out.good() && out.write(bytes) && out.flush();
}

/** 整写（`std::uint8_t` 货币；语义同 `std::byte` 那条）。 */
[[nodiscard]] bool writeBytes(const std::filesystem::path& path,
	std::span<const std::uint8_t> bytes) {
	Writer out{path};
	return out.good() && out.write(bytes) && out.flush();
}

/**
 * 整写文本（覆盖式截断）。
 * @param path 目标路径
 * @param text 内容（按字节原样落盘，不做换行转换——Windows 上同样是 LF）
 * @return true = 打开且写完
 */
[[nodiscard]] bool writeText(const std::filesystem::path& path, std::string_view text) {
	Writer out{path};
	return out.good() && out.write(text) && out.flush();
}

/**
 * 原子整写（同目录唯一 tmp → `rename` 覆盖；口径 2）。
 * @param path 目标路径（父目录必须已存在）
 * @param bytes 要写的字节（`std::byte` / `std::uint8_t` 两族都直接给）
 * @return true = 已在 path 上；false = 失败且已删 tmp
 */
[[nodiscard]] bool writeBytesAtomic(const std::filesystem::path& path,
	std::span<const std::byte> bytes) {
	AtomicWriter out{path};
	return out.good() && out.write(bytes) && out.commit();
}

/** 原子整写（`std::uint8_t` 货币；语义同 `std::byte` 那条）。 */
[[nodiscard]] bool writeBytesAtomic(const std::filesystem::path& path,
	std::span<const std::uint8_t> bytes) {
	AtomicWriter out{path};
	return out.good() && out.write(bytes) && out.commit();
}

/**
 * 原子整写文本（同目录唯一 tmp → `rename`）。
 * @param path 目标路径
 * @param text 内容
 * @return true = 已在 path 上；false = 失败且已删 tmp
 */
[[nodiscard]] bool writeTextAtomic(const std::filesystem::path& path, std::string_view text) {
	AtomicWriter out{path};
	return out.good() && out.write(text) && out.commit();
}

/**
 * 🔴 **内容变了才换文件**：先与已有的逐字节比 → 相同则什么都不做（目标文件原样保留、
 * mtime 不动），不同才原子替换。
 *
 * 为什么不是"哈希输入、输入没变就跳过"：那个哈希必须列全**所有能改变输出的东西**，漏一项
 * 就给出**一张看起来很新的过期产物**，而"过期但看着像当前"是本项目最贵的那类错法
 * （完整因果 → `git:docs/rtgi批2_场景TLAS.md` §1.8）。比输出就不用列清单。
 * @param path 目标路径（相对 CWD 的落盘根）
 * @param bytes 本次要写的内容（`std::byte` / `std::uint8_t` 两族都直接给）
 * @param[out] changed 是否真的换了文件（false = 逐字节相同、未重写）
 * @return true = 成功（**含"内容相同、未换"这一支**）；false = IO 失败（调用方出声）
 */
[[nodiscard]] bool writeIfChanged(const std::filesystem::path& path,
	std::span<const std::byte> bytes, bool& changed) {
	changed = false;
	const auto existing = readBytes(path);
	if (existing && existing->size() == bytes.size()
		&& std::equal(existing->begin(), existing->end(),
			reinterpret_cast<const std::uint8_t*>(bytes.data())))
		return true;
	changed = true;
	return writeBytesAtomic(path, bytes);
}

/** `writeIfChanged`（`std::uint8_t` 货币；语义同 `std::byte` 那条）。 */
[[nodiscard]] bool writeIfChanged(const std::filesystem::path& path,
	std::span<const std::uint8_t> bytes, bool& changed) {
	changed = false;
	const auto existing = readBytes(path);
	if (existing && existing->size() == bytes.size()
		&& std::equal(existing->begin(), existing->end(), bytes.data()))
		return true;
	changed = true;
	return writeBytesAtomic(path, bytes);
}

}  // namespace file_io
}
}  // namespace Knodax
