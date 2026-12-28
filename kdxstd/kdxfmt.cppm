// kdxfmt.cppm — {fmt} 包装模块（全仓唯一 fmt 出口）
// 为什么单独成模块：fmt/format.h 是重模板头，进各 .cppm 的 GMF 会让每个 PCM 重复携带一份。
// ranges.h 一并 include：fmt::join 等格式化器需要它。

module;
#include <fmt/format.h>
#include <fmt/ranges.h>

export module kdxfmt;

export namespace fmt {
using fmt::format;
using fmt::format_error;
using fmt::format_to;
using fmt::join;
using fmt::make_format_args;
using fmt::runtime;
using fmt::vformat;
}  // namespace fmt
