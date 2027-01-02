module;
#include <vulkan/vulkan.h>  // VK_WHOLE_SIZE / VK_QUEUE_FAMILY_IGNORED（宏不随模块导出；VkBuffer 本身经 kdxvk 可见）
module render_graph:buffers;
import kdxfmt;

import render_graph;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import kdxstd;
import kdxvk;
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
// kdxvk 的 GMF 头，与 `vk::Format::eXxx` 同一个"可达但名字不可见"的限制（见
// `render_graph_formats.cppm` 头注释）。

namespace Knodax {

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

/**
 * 句柄注册表：附件名 → **当前**设备句柄（P3b-BUF）。
 *
 * 与上面的字节表**分开两张**（不是同一个 map 的第二个字段），因为回答的是两个问题：
 *  - 字节表：「这个名字代表多大」——来源是模块的规格公式，启动期一次写定，图编译用它校验；
 *  - 句柄表：「这个名字现在指向哪块显存」——来源是资源 owner 的实际分配，buffer 重建时
 *    会被同名覆盖（语义 = 覆盖，不是冲突），执行器到录制期才用它物化 barrier。
 * 合成一张表会让「注册了字节」看起来等于「已经有句柄」（反之亦然），而两件事的时序不同：
 * 图编译只需要字节，句柄可以晚到（只要在首帧录制前）。句柄**归 owner**，图只按名解析，
 * 从不持有、从不创建、从不销毁它。
 */
struct BufferHandleRegistry {
	std::map<std::string, VkBuffer> handles;
};

/** 进程级单例（同字节表：启动期/帧安全点写、录制期读，不并发 ⟹ 不加锁）。 */
BufferHandleRegistry& handleRegistry() {
	static BufferHandleRegistry instance;
	return instance;
}

/**
 * 图计划同步 buffer 名册（Stage 5，债-242 中性注册面）：
 * 扩展（如训练）在 `onRegister` 登记自己的「图内写×读共享由图的 `RgBufferBarrierPlan`
 * 同步」buffer 名，`onUnregister` 注销；`isGraphPlanSyncedBuffer` 只查这张表，源码零具体
 * 名字硬编码。用 `std::set` 保证遍历/日志序稳定（同 buffer/AS 表）。
 */
struct GraphPlanSyncedBufferRegistry {
	std::set<std::string> names;
};

/** 进程级单例（启动期注册期写、图编译期读，不并发 ⟹ 不加锁）。 */
GraphPlanSyncedBufferRegistry& planSyncedRegistry() {
	static GraphPlanSyncedBufferRegistry instance;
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
 * 登记一枚 buffer 的**当前**设备句柄（句柄归资源 owner；图只按名解析）。
 * 同名重复注册 = 覆盖：buffer 重建（resize / 重分配）后 owner 再调一次即可，
 * 不需要先注销，也不存在"旧句柄还在表里"的第二份真相。
 * @param name   附件名（与 `registerBufferAttachment` 同一个字符串）
 * @param handle 当前句柄（空句柄也允许登记，但执行器物化时会明确报错而不是发一条无句柄屏障）
 */
void registerBufferHandle(std::string_view name, VkBuffer handle) {
	handleRegistry().handles[std::string(name)] = handle;
}

/**
 * 按名解析 buffer 的当前句柄。
 * @param name 附件名
 * @return 当前句柄；未登记 = nullopt（**不兜空句柄**：调用方要能区分"从没注册"与
 *         "注册了但资源还没建"，两者报错文案不同）
 */
std::optional<VkBuffer> bufferHandle(std::string_view name) {
	const auto& handles = handleRegistry().handles;
	const auto it = handles.find(std::string(name));
	if (it == handles.end())
		return std::nullopt;
	return it->second;
}

/**
 * 登记一个「图计划同步」buffer 名（Stage 5 中性注册面；声明/契约见 `render_graph.cppm`）。
 * 扩展（训练等）在 `onRegister` 调用；同名重复注册 = 幂等（集合语义）；空名 = 拒绝
 * （响亮失败，不把空串塞进名册）。
 * @param name buffer 附件名
 */
void registerGraphPlanSyncedBuffer(std::string_view name) {
	if (name.empty())
		throw std::runtime_error("render_graph: graph-plan-synced buffer name is empty");
	planSyncedRegistry().names.insert(std::string(name));
}

/**
 * 注销一个「图计划同步」buffer 名（与 `registerGraphPlanSyncedBuffer` 成对；未登记 = 空操作）。
 * @param name buffer 附件名
 */
void unregisterGraphPlanSyncedBuffer(std::string_view name) {
	planSyncedRegistry().names.erase(std::string(name));
}

/** 清空图计划同步 buffer 名册（测试隔离用；声明/契约见 `render_graph.cppm`）。 */
void clearGraphPlanSyncedBuffersForTests() {
	planSyncedRegistry().names.clear();
}

/**
 * 图计划同步的 buffer 名册查询（阶段 4 切片 3a 立、Stage 5 改中性注册面；契约见
 * `render_graph.cppm` 的接口注释）。表体 = 已注册名字集合（无任何硬编码成员）。
 */
bool isGraphPlanSyncedBuffer(std::string_view name) {
	const auto& names = planSyncedRegistry().names;
	return names.find(std::string(name)) != names.end();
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
			                               "kdx/render_graph_buffers.cppm，注册入口 "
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

/**
 * 物化一条 buffer 屏障：名字 → 当前句柄（`bufferHandle`）→ `vk::BufferMemoryBarrier2`。
 *
 * 🔴 未登记 / 登记了空句柄 = **Error，不静默跳过**：跳过等于这条屏障从未存在，而图计划里
 * 明明有它（编译期已按锚点校验过）⟹ 只会剩一个偶发的数据竞争，不崩不报。两种原因分开报，
 * 因为修复位置不同（忘了注册 vs 资源还没建就注册了）。
 *
 * offset/size = 0 / `VK_WHOLE_SIZE`：计划不带区间，屏障覆盖整枚资源；尺寸真相源仍是字节注册表
 * （`registerBufferAttachment`），不在这里抄第二份。
 * @param plan buffer 屏障的语义计划
 * @return 填好的屏障（queue family 均 IGNORED）；失败带定位 Error
 */
std::expected<vk::BufferMemoryBarrier2, Error> materializeBufferBarrier(
	const RgBufferBarrierPlan& plan) {
	const auto handle = bufferHandle(plan.buffer);
	if (!handle)
		return std::unexpected(Error{ErrorCode::RenderGraphInvalid, fmt::format(
			"buffer barrier: '{}' 没有登记过句柄（reason '{}'）——执行器按名解析不到 buffer；"
			"资源 owner 必须在首帧录制前调 registerBufferHandle（注册表 = "
			"kdx/scene/render_graph/render_graph_buffers.cppm）", plan.buffer, plan.reason)});
	if (!*handle)
		return std::unexpected(Error{ErrorCode::RenderGraphInvalid, fmt::format(
			"buffer barrier: '{}' 登记的句柄是空的（reason '{}'）——资源还没建就注册了；"
			"owner 应在分配成功后注册（门关路径不该产这条屏障）", plan.buffer, plan.reason)});
	vk::BufferMemoryBarrier2 barrier{};
	barrier.srcStageMask = plan.srcStage;
	barrier.srcAccessMask = plan.srcAccess;
	barrier.dstStageMask = plan.dstStage;
	barrier.dstAccessMask = plan.dstAccess;
	barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.buffer = *handle;
	barrier.offset = 0;
	barrier.size = VK_WHOLE_SIZE;
	return barrier;
}

}  // namespace Knodax
