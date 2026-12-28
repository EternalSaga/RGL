module;
// GMF 归属判据（先例 = `rtgi_restir:impl` 的 `<glm/glm.hpp>` 那条、`procedural_model_impl` 那条）：
// 本分区只有一条 `fmt::format`，所以 GMF 里**只**要 fmt，不要 Vulkan、不要 shader。
#include <fmt/format.h>
export module rtgi_realtime:detail;

import kdxstd;  // std::string / std::move / std::runtime_error

// `rtgi_realtime` 的**装配失败统一构造**（2026-11-10 去噪尾拆区时自实现分区的匿名 namespace
// 提出）。
//
// ## 为什么这是一条缝（拆的判据 = 职责边界，不是文件余量）
//
// 它回答的只有一个问题：「本模块的节点体装配失败时，抛出去的消息长什么样」。它**不认识任何
// 一张图、任何一个 pass、任何一个门**，唯一消费方 = `:denoise` 的去噪尾两类。逐字先例 =
// `render_graph:decorate_helpers`（已随 T2 删除；匿名的 helper 跨不了分区，解法 = 接口分区内导出）。
//
// ## 为什么是**接口分区**（`export module`）而不是实现分区
//
// 同样逐字照已删的 `:decorate_helpers`：本函数只被本模块的兄弟分区消费，主接口 `rtgi_realtime` 里
// 没有它的声明 ⟹ 外部模块 import 不到，公开面一个名字都没多。写成实现分区就得把声明抬进主
// 接口，那是为了搬文件而扩大 API。
//
// 🔴 **纯搬移无损**：函数体逐字未动（含前缀字符串 `"rtgi realtime: "`——消费方共用同一个
// 前缀是刻意的：启动日志里 `grep "rtgi realtime"` 必须仍能把各节点体的失败一网打尽，
// 分成两条前缀就是给排查看板开第二个入口）。

namespace Knodax {

export {
/** 装配失败统一构造。 */
[[noreturn]] void refuseRtgiRealtime(std::string message) {
	throw std::runtime_error(fmt::format("rtgi realtime: {}", std::move(message)));
}
}

}  // namespace Knodax
