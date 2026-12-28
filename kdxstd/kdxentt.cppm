// kdxentt.cppm — EnTT 包装模块（全仓唯一 entt 出口）
// 为什么单独成模块：entt 是大模板头，直接进各 .cppm 的 GMF 会把整套 AST 序列化进
// 每个模块的 PCM（实测 90 处重复）。改由本模块 GMF include 一次，其余模块只 import。
// 本文件的 GMF 由 kdxstd 目标编译（不参与 kdx/ 的 GMF 白名单扫描）。

module;
#include <entt/entt.hpp>

export module kdxentt;

export namespace entt {
using entt::entity;
using entt::null;
using entt::registry;
using entt::to_integral;
namespace internal {
// view/registry 迭代器的自由比较运算符住在 entt::internal（不是 hidden friend）；
// 不导出时 importer 的 range-for 会报 `iterator != iterator` 无候选（实测）。
using entt::internal::operator-;
using entt::internal::operator==;
using entt::internal::operator!=;
using entt::internal::operator<;
using entt::internal::operator>;
using entt::internal::operator<=;
using entt::internal::operator>=;
}  // namespace internal
}  // namespace entt
