module;
#include <fmt/format.h>
module render_graph:buffers;

import render_graph;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import rlstd;
import rlvk;
import vkerror;

// 图外资源（buffer / AS）的**按名注册表**分区（批次 B2-3 本体；AS 档 = 长程计划 §P3a1）。
// 契约与"为什么是函数不是数值"、"为什么这张表同时就是拒绝面"逐字写在 `render_graph.cppm`
// 的接口注释里，本文件只放数据面与访问器。
//
// 为什么 buffer 与 AS 同住一个分区（而不是再拆一个 `:as_registry`）：两者的职责是同一条
// ——「图外资源的名字 → 图能校验的事实」，且都与编译算法零耦合，只被 `registerAttachment`
// 的对应分支和模块侧的对账调用消费。AS 那一半更薄（只有名字集合，没有字节数），单独成文件
// 只会让"图外资源注册表"这件事有两个住处。
//
// 为什么表体住实现分区而不是接口：`std::function<vk::DeviceSize()>` 里的 `vk::DeviceSize` 来自
// rlvk 的 GMF 头，与 `vk::Format::eXxx` 同一个"可达但名字不可见"的限制（见
// `render_graph_formats.cppm` 头注释）。

namespace RGL {

namespace {

/**
 * 表本体：附件名 → 字节数来源。
 *
 * 用 `std::map` 而不是 `unordered_map`：条目数量级是"个位数到十几"，而 map 的遍历序稳定，
 * 出问题时打日志的次序可复现（本仓对"日志次序漂"的容忍度是零——逐字节断言的测试消息就吃过这个亏）。
 */
struct BufferRegistry {
	std::map<std::string, std::function<vk::DeviceSize()>> entries;
};

/** 进程级单例（启动期单线程写、运行期只读，理由 → 接口注释）。 */
BufferRegistry& registry() {
	static BufferRegistry instance;
	return instance;
}

/**
 * AS 注册表：**只有名字**。AS 的句柄 / 设备地址 / 背身尺寸全在 `RtAssembly` 手里，图不问
 * 也不许问（它一旦知道地址就会有人拿它去填描述符 = 第二条绑定真相源）。这张表存在的唯一
 * 目的就是 `registerAttachment` 的拒绝面：kind=accelerationStructure 的名字必须在这里。
 *
 * 与 buffer 表一样用 `std::map`/有序容器：条目是个位数，遍历序稳定让日志可复现。
 */
struct AccelerationStructureRegistry {
	std::set<std::string> names;
};

/** 进程级单例（同 buffer 表：启动期写、运行期只读）。 */
AccelerationStructureRegistry& asRegistry() {
	static AccelerationStructureRegistry instance;
	return instance;
}

}  // namespace

/**
 * 登记一张 buffer：附件名 → 字节数来源（契约与"为什么是函数不是数值"见接口注释）。
 * @param name  附件名（图侧 `kind=buffer` 的附件按它匹配）
 * @param sizeOf 字节数来源（**按值捕获**容量，勿捕获模块 `this`——注册表活得比模块久）
 */
void registerBufferAttachment(std::string_view name, std::function<vk::DeviceSize()> sizeOf) {
	registry().entries[std::string(name)] = std::move(sizeOf);
}

/**
 * 名字是否已登记（= `registerAttachment` 对 `kind=buffer` 的拒绝面用的那个谓词）。
 * @param name 附件名
 * @return true = 已登记
 */
bool isBufferAttachmentRegistered(std::string_view name) {
	const auto& entries = registry().entries;
	return entries.find(std::string(name)) != entries.end();
}

/**
 * 取登记字节数（调用时求值）。
 * @param name 附件名
 * @return 字节数；未登记 = nullopt（**不兜 0**，兜 0 会让对账拿编出来的数比大小）
 */
std::optional<vk::DeviceSize> bufferAttachmentBytes(std::string_view name) {
	const auto& entries = registry().entries;
	const auto it = entries.find(std::string(name));
	if (it == entries.end())
		return std::nullopt;
	return (it->second)();
}

/**
 * 登记一枚 AS 资源名（长程计划 §P3a1；契约见 `render_graph.cppm` 的接口注释）。
 * @param name 附件名（图侧 `kind=accelerationStructure` 的附件按它匹配）
 */
void registerAccelerationStructure(std::string_view name) {
	asRegistry().names.insert(std::string(name));
}

/**
 * 名字是否已登记（= `registerAttachment` 对 `kind=accelerationStructure` 的拒绝面用的谓词）。
 * @param name 附件名
 * @return true = 已登记（该名字可以声明成 AS 档附件）
 */
bool isAccelerationStructureRegistered(std::string_view name) {
	const auto& names = asRegistry().names;
	return names.find(std::string(name)) != names.end();
}

/**
 * 对账「注册字节数 ≥ dispatch 写上界」（单向；启动期调用，契约见接口注释）。
 * @param name       附件名
 * @param writeBound 该 dispatch 一次最多写进这段 buffer 的字节数
 * @return 空值 = 通过；否则 Error（消息点名两侧字节数与差值）
 */
std::expected<void, Error> checkBufferWriteBound(std::string_view name, vk::DeviceSize writeBound) {
	const auto bytes = bufferAttachmentBytes(name);
	if (!bytes)
		return std::unexpected(Error{ErrorCode::RenderGraphInvalid, fmt::format(
			                               "buffer registry: '{}' 未注册就无法对账写上界（注册表 = "
			                               "rgl/render_graph_buffers.cppm，注册入口 "
			                               "registerBufferAttachment）",
			                               name)});
	if (*bytes >= writeBound)
		return {};
	// 消息里两侧字节数与差值都给全：这条是启动期抛出的，现场只剩这一行日志，
	// 让人一眼看出"是容量算小了"还是"是写上界申报大了"（两个方向的修复位置不同）。
	return std::unexpected(Error{ErrorCode::RenderGraphInvalid, fmt::format(
		                               "buffer registry: '{}' 的写上界 {}B 超过注册字节数 {}B（差 {}B）"
		                               "—— dispatch 会写到 buffer 之外的设备内存：不崩、不触发 VVL，"
		                               "只在画面上留下解释不了的垃圾。要么容量算漏了，要么写上界申报错"
		                               "了（对账方向是单向：注册 ≥ 写上界，注册偏大不判红）",
		                               name, writeBound, *bytes, writeBound - *bytes)});
}

}  // namespace RGL
