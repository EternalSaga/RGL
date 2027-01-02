// kdxstd.cppm — Standard Library Module Interface for libstdc++
// libstdc++ does not yet support `import std`, so this module wraps
// all standard library headers used across the project and re-exports
// the commonly used names.

module;
#include <algorithm>
#include <array>
#include <atomic>  // std::atomic（blackbox 生产端零锁环形缓冲；缺名补这里，不在调用点加头）
#include <bit>     // std::bit_cast（RTGI 批 2 刀 4b-0：颜色/半轴的**逐位**比较判据用；缺名补这里）
#include <cctype>
#include <charconv>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <expected>
#include <exception>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <initializer_list>  // std::initializer_list（S3a：compileFeatures 的 skip 参数用）
#include <iostream>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <ranges>
#include <set>
#include <source_location>
#include <span>
#include <stdexcept>
#include <string>
#include <system_error>
#include <string_view>
#include <thread>
#include <tuple>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <variant>  // Stage 1a（债-242 前置）：分域资源/访问端口 variant（缺名补 kdxstd，不在调用点加头）
#include <vector>
export module kdxstd;

// 全局作用域 C 整数名（stdint.h 系）：全库代码风格用裸 uint32_t/uint64_t 而非
// std:: 前缀；GMF 收敛后纯接口模块无 <cstdint> 传递来源，以本模块为唯一出口。
// （std::uint32_t 与 ::uint32_t 是同类型 typedef，与残留 GMF include 并存的
// 重声明合法。）
export using std::uint8_t;

export using std::int8_t;  // 2026-10-12 补（★0.5-c）：meshlet_hand 逐三角手性输出 ±1 的载体

export using std::int16_t;  // 2026-11-15 补：capture_sink:pixel 的 rg16_snorm 法线解码（oct 编码 (x,y)∈[-1,1]）的载体；此前靠 capture_sink 的 GMF 头传递进来，拆分区才暴露

export using std::uint16_t;
export using std::uint32_t;
export using std::uint64_t;
export using std::int32_t;
export using std::int64_t;
export using std::size_t;
export using std::ptrdiff_t;  // 2026-12-28 补：tests 的 bytes.begin() + static_cast<ptrdiff_t>(...)（此前靠 GMF 头传递）
export using std::uintptr_t;  // 2026-11-27 补：SDLWindow::wrapX11 的 X11 Window 句柄载体（wx 视口包装）

// <cmath> 常用名补齐（2026-09-30，批 12.1 建 kdxcore 时暴露）：sqrt/ceil/round/abs/
// acos/atan/cos/exp/log/tan/fabs 此前**从未导出**——kdx/scene_context.cppm 里的
// std::sqrt/std::ceil/std::round 是靠它自己 GMF 的 `#include <glm/glm.hpp>` 传递进来的
// <cmath> 才可见的（模块 GMF 的名字在本模块 purview 可见但**不导出**），所以
// 「kdxstd 必须导出完整可用面」这条纪律在这些名字上一直是破的——只是全库 102 个 TU
// 都恰好 include 了 glm，没人写过一个不 include glm 却用它们的 TU。kdxcore 的测试 TU
// 正是那种 TU，第一次把这个问题顶出来。
// 下方 std 命名空间块里已有的（floor/fmod/sin/pow/asin/atan2/max/min）不重复导出。
export namespace std {
using std::array;
using std::asin;
using std::atan2;
using std::atomic;
using std::back_inserter;
using std::bit_cast;  // 2026-10-28 补（RTGI 批 2 刀 4b-0）：颜色/半轴的**逐位**比较判据用（<bit> 在本模块 GMF）
using std::cerr;
using std::clamp;
using std::condition_variable;
using std::copy_n;
using std::cos;
using std::cv_status;
using std::deque;
using std::cout;
using std::decay_t;  // 常用类型萃取（原债-26 的 cube 判定用例已随内建 cube 删除）
using std::endl;
using std::fill;
using std::error_code;
using std::exception;
using std::FILE;
using std::fclose;
using std::fopen;
using std::fwrite;
using std::expected;
using std::as_bytes;
using std::as_writable_bytes;  // 2026-12-29 补：file_io 收口（可写 span 视作字节，SPV/资产整读用）
using std::byte;
using std::fstream;
using std::function;
using std::future;
using std::jthread;  // 2026-11-27 补：wx 外壳的引擎线程（main:wx）
using std::initializer_list;
using std::future_error;
using std::future_status;
using std::floor;
using std::fmod;
using std::ifstream;
using std::invalid_argument;  // 2026-11-02 补（原始回读容器）：encodeRawImage 对未知格式 tag 抛此异常（不猜 bpp）
using std::is_same_v;  // 常用类型萃取
using std::lock_guard;
using std::logic_error;
using std::map;
using std::max;
using std::memcpy;
using std::min;
using std::move;
using std::mutex;
using std::numeric_limits;
using std::ofstream;
using std::optional;
using std::holds_alternative;  // Stage 1a：分域资源/访问端口 variant 分派
using std::variant;            // Stage 1a：资源域/pass 域独立类型的 variant 承载
using std::visit;              // Stage 1a：variant 适配器分派
using std::get_if;             // Stage 1a：访问端口 typed 读取
using std::out_of_range;
using std::pair;
using std::pow;
using std::promise;
using std::runtime_error;
using std::set;
using std::shared_ptr;
using std::sin;
using std::sqrt;   // 2026-09-30 补（批 12.1）：见下方 <cmath> 补齐说明
using std::ceil;
using std::round;
using std::abs;    // 整数重载来自 <cstdlib>，浮点重载来自 <cmath>，两者都在本模块 GMF
using std::fabs;
using std::isfinite;  // 2026-10-08 补（批 14.3）：render_scale 合法性校验用，同 <cmath> 补齐说明
using std::hypot;     // 2026-10-28 补（RTGI 批 2 刀 4b-0）：色度距离（两两可辨判据）用，同 <cmath> 补齐说明
using std::log10;     // 2026-10-25 补（债-85 批 1）：coordinate_rebase 的数量级余量用，同 <cmath> 补齐说明
using std::log2;      // 2026-11-15 补（P0 debug 读回）：原始回读的**固定尺度 log2 拉伸**可视化档用，同 <cmath> 补齐说明
using std::lround;    // 2026-10-08 补（批 14.3）：render extent 取整用
using std::acos;
using std::atan;
using std::cos;
using std::exp;
using std::exp2;  // 2026-12-30 补（阶段 3 自家上采样常量生产）：RCAS 锐度 exp2(-remapped)，vendor 用 exp2f
using std::log;
using std::tan;
using std::source_location;
using std::sort;
using std::adjacent_find;  // S5b-3 跨线程压力用例的 ticket 唯一性判据
using std::span;
using std::stable_sort;
using std::string;
using std::string_view;
using std::strlen;
using std::strtoull;
using std::system;
using std::thread;
using std::to_chars;
using std::errc;
using std::to_string;
using std::tolower;
using std::toupper;
using std::unexpected;
using std::unordered_map;
using std::upper_bound;  // env_sh：天空分层逆 CDF 的 CDF⁻¹ 查表（GT 一期采样器）
using std::vector;
using std::int8_t;
using std::int16_t;
using std::int32_t;
using std::int64_t;
using std::uint8_t;
using std::uint16_t;
using std::uint32_t;
using std::uint64_t;
using std::size_t;
using std::ptrdiff_t;
using std::uintptr_t;

// 2026-12-28 补（第三方头收口到包装模块后暴露）：原先这些名字靠各 TU 的
// glm/fmt/entt/nlohmann GMF include 传递进来；源头改走包装模块后，kdxstd 必须把
// 本模块 GMF 已含头文件里的名字补齐，否则调用点报「missing declaration / not visible」。
using std::all_of;
using std::any_of;
using std::atoi;
using std::bad_function_call;
using std::call_once;
using std::copy;
using std::dec;
using std::declval;
using std::equal;
using std::erase_if;
using std::extent_v;
using std::find;
using std::forward;
using std::fputc;
using std::fputs;
using std::fread;
using std::frexp;
using std::fseek;
using std::ftell;
using std::get;
using std::getline;
using std::tuple_element;
using std::tuple_size;
using std::hash;
using std::is_arithmetic_v;
using std::is_assignable_v;
using std::is_convertible_v;
using std::is_default_constructible_v;
using std::is_trivially_copyable_v;  // 2027-01-01 补：math_view::ExtentSpec 16B 平凡可复制 static_assert
using std::isdigit;
using std::isinf;
using std::isnan;
using std::isspace;
using std::ldexp;
using std::less;
using std::llround;
using std::logb;
using std::make_move_iterator;
using std::make_pair;
using std::milli;
using std::max_element;
using std::min_element;
using std::nanf;
using std::nextafter;
using std::nothrow;
using std::once_flag;
using std::remove;
using std::remove_cvref_t;
using std::remove_if;
using std::scoped_lock;
using std::signbit;
using std::stod;
using std::stoi;
using std::stoul;
using std::strtod;
using std::strtoul;
using std::unique;

// 自由函数与运算符重载（GMF 已含全部相关头；using 一个运算符名导入整个重载集）：
// 2026-09-02 GMF 收敛后暴露的 kdxstd 洞——这些名字原先全靠各 TU 的 vulkan.hpp/glm/fmt
// 传递 include 兜底；GMF 掏空后 std 容器/视图的跨类比较与迭代辅助必须显式导出
// （BMI 只带声明引用的类本体，不带 namespace 作用域的自由运算符）。
using std::advance;
using std::begin;
using std::distance;
using std::end;
using std::size;
using std::swap;
using std::operator&;
using std::operator+;
using std::operator|;
// C++20 起 MSVC STL 的 std::array / std::string 只定义 operator<=>，关系运算符
// （< > <= >=）由编译器重写合成。重写候选在实例化点按**关联命名空间**再查一次
// `operator<=>`，而它同样不随 BMI 传递 ⟹ 不导出时 std::less/std::sort 会报
// “invalid operands to binary expression”（本机实测：array<long long,3> 的 sort）。
using std::operator<=>;
using std::operator<<;
using std::operator>>;
using std::operator<;
using std::operator<=;
using std::operator!=;
using std::operator==;
using std::operator>;
using std::operator>=;
using std::getenv;
using std::make_shared;
using std::make_tuple;
using std::memcmp;
using std::memcpy;
using std::memset;
using std::nullopt;
using std::optional;
using std::strcmp;
using std::tuple;
using std::make_unique;
using std::unique_lock;
using std::unique_ptr;
using std::ifstream;
using std::ios;
using std::ios_base;
using std::istream;
using std::istreambuf_iterator;  // 2026-11-21 材质接线档文本层守卫读源用
using std::streamoff;  // 2026-10-12 补（★0-b1）：meshlet_asset 读产物文件 tellg 尺寸用
using std::streamsize;  // 2026-12-16 补：CellMap doc 原子写文件 write 字节数用
using std::ostream;
using std::ofstream;
// filesystem::path 的 operator<< 在 GMF 里调用 std::quoted → std::__detail::operator<<；
// 名字不导出时 importer 实例化 path 输出（doctest 打印 path）只拿到声明，链接报
// undefined reference（实测 test_rtgi_probe）。
namespace __detail {
using std::__detail::operator<<;
using std::__detail::operator>>;
}  // namespace __detail
namespace filesystem {
using std::filesystem::absolute;
using std::filesystem::copy_file;
using std::filesystem::copy_options;
using std::filesystem::create_directories;
using std::filesystem::current_path;
using std::filesystem::directory_entry;
using std::filesystem::directory_iterator;
using std::filesystem::exists;
using std::filesystem::file_size;
using std::filesystem::file_time_type;
using std::filesystem::is_directory;
using std::filesystem::is_empty;
using std::filesystem::is_regular_file;
using std::filesystem::last_write_time;
using std::filesystem::path;
using std::filesystem::recursive_directory_iterator;
using std::filesystem::relative;
using std::filesystem::remove;
using std::filesystem::remove_all;
using std::filesystem::rename;
using std::filesystem::temp_directory_path;
// range-for over directory_iterator / recursive_directory_iterator 依赖这组自由函数/运算符
using std::filesystem::begin;
using std::filesystem::end;
}  // namespace filesystem
}  // namespace std

// libstdc++ internals：std 容器迭代器实体（__normal_iterator）定义于 __gnu_cxx，
// 其比较/算术运算符是 __gnu_cxx 作用域自由函数模板——不导出则 `it != c.end()` 或
// `it - c.begin()` 无候选（跨模块 import 后调用点看不到 GMF 里的声明；C++20 重写机制
// 只救 ==/</<=/> 等比较，`operator-`/`operator+` 必须显式导出）。
// ⚠ libstdc++ 16（本机 2026-10-05 系统升级 GCC 16.2.1 后实测）把 __normal_iterator
//   的运算符改成**类内 hidden friend**（bits/stl_iterator.h 的 friend operator==/
//   <=>），命名空间作用域查无此名 → using 声明编译红。hidden friend 经 ADL 在调用点
//   本就可找到（__normal_iterator 可达即可），无需导出——实测 GCC 16 下删掉这些
//   using 后全库 + tests 无一处「no match for operator」。
//   版本闸门：_GLIBCXX_RELEASE < 16 才保留旧导出；非 libstdc++（MSVC STL 无 __gnu_cxx）
//   同样跳过（此前该形态在 Windows 上本编不过，闸门顺带修这条潜在坑）。
//   2026-10-21 补 operator-/operator+：本机（GCC 15 系统头）上 `it - v.begin()` 在
//   import kdxstd 的模块里报 invalid operands（两个操作数类型逐字符相同也匹配不上），
//   7 处索引换算同时红——正是本条注释说的「BMI 不带自由运算符」。
#if defined(__GLIBCXX__) && _GLIBCXX_RELEASE < 16
export namespace __gnu_cxx {
using __gnu_cxx::operator==;
using __gnu_cxx::operator<=>;
using __gnu_cxx::operator-;
using __gnu_cxx::operator+;
}  // namespace __gnu_cxx
#endif


export namespace std {

namespace ranges {
using std::ranges::all_of;
using std::ranges::any_of;
using std::ranges::binary_search;
using std::ranges::contains;
using std::ranges::copy_n;
using std::ranges::count;
using std::ranges::count_if;
using std::ranges::distance;
using std::ranges::equal;
using std::ranges::find;
using std::ranges::find_if;
using std::ranges::for_each;
using std::ranges::is_sorted;
using std::ranges::max;
using std::ranges::max_element;
using std::ranges::min;
using std::ranges::min_element;
using std::ranges::none_of;
using std::ranges::sort;
using std::ranges::stable_sort;
using std::ranges::transform;
using std::ranges::unique;
}  // namespace ranges
}  // namespace std

// surface-less headless 的启动配速（frame_session_impl.cppm 用；缺名补这里，调用点不加头）。
export namespace std {
namespace this_thread {
using std::this_thread::sleep_for;
using std::this_thread::get_id;  // S5b-3 单所有者守卫（一次 thread-id 比较）
using std::this_thread::yield;   // S5b-3 跨线程压力用例的队满退让
}  // namespace this_thread
namespace chrono {
using std::chrono::duration;
using std::chrono::duration_cast;
using std::chrono::milliseconds;
using std::chrono::nanoseconds;       // S5a trial 耗时读数（service 只量 CPU 时间）
using std::chrono::seconds;
using std::chrono::steady_clock;
using std::chrono::system_clock;
// time_point / duration 的比较与算术运算符（time_point 成员/自由运算符不随 import 传递）
using std::chrono::operator==;
using std::chrono::operator<;
using std::chrono::operator<=;
using std::chrono::operator>;
using std::chrono::operator>=;
using std::chrono::operator<=>;
using std::chrono::operator+;
using std::chrono::operator-;
using std::chrono::operator*;
using std::chrono::operator/;
using std::chrono::operator%;
}  // namespace chrono
inline namespace string_view_literals {
using std::string_view_literals::operator""sv;
}  // namespace string_view_literals
}  // namespace std
