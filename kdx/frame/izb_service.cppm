module;
#include <fmt/format.h>
export module izb_service;

/**
 * izb_service —— IZB 数据层的**生命周期与图附件注册**（下一批渲染图收口第 2 刀，kdxframe）。
 *
 * ## 为什么需要它（而不是继续让 Renderer 持有 `unique_ptr<IzbShadow>`）
 * IZB 的 create/prime 是图内 compute pass、mask 是图内 graphics pass，两个节点体在
 * `assembleBackEnd` 里构造，**早于 Renderer**。节点体不能持有 Renderer，而 extent 漂移
 * 重建必须让"节点体下一帧看到的是新对象"——所以所有权上移到一个两者共享的服务：
 * 节点体持 `IzbService&`，Renderer 也持 `IzbService&`（帧首重建、门位求值），服务持有
 * `unique_ptr<IzbShadow>` 并在重建时**整体换对象**。旧对象在 `waitIdle` 之后销毁 ⟹ 不会
 * 有在途命令引用它，也不会有节点体拿着旧指针（它们每次 record 都经服务现取）。
 *
 * ## 门关零分配零命令
 * `preFrame` 只在「图里真有 `izb_create` pass」时确保对象；门关 = 一次布尔判断 +
 * 帧计数。图附件名字的注册是无条件的（同 DI 灯 buffer 的注册：门关时无人引用，无害），
 * 因为图编译需要它们在第一个含 IZB pass 的图之前就在册。
 */

import kdxstd;
import kdxvk;
import vk_device;
import vk_resources;
import offgraph_sync;
import izb_shadow;
import render_graph;   // registerBufferAttachment / checkBufferWriteBound
import shadow_config;  // shadowConfig()（grid / dump_frame）
import kdxlogger;
import vkerror;

namespace Knodax {

/**
 * 把 IZB 的三枚 buffer 附件登记进图侧注册表并做写上界对账（**唯一登记口径**）。
 *
 * 两个调用点：启动期（`registerGraphResourceNames`，图编译之前）与 extent 漂移重建后
 * （`IzbService::syncGraphAttachments`）。同名替换是尺寸漂移的正常路径；尺寸公式全部来自
 * `izb_shadow` 接口（唯一真相源），这里不抄第二份。
 * @param extent  渲染网格（nodes/mask 尺寸）
 * @param gridDim 光空间网格边长（head 尺寸）
 * @throw std::runtime_error 写上界对账失败（注册字节 < dispatch 上界 = 会写到 buffer 之外）
 */
export void registerIzbGraphAttachments(vk::Extent2D extent, uint32_t gridDim) {
	registerBufferAttachment(kIzbHeadAttachment, [gridDim] { return izbHeadBytes(gridDim); });
	registerBufferAttachment(kIzbNodesAttachment, [extent] { return izbNodesBytes(extent); });
	registerBufferAttachment(kIzbMaskAttachment, [extent] { return izbMaskBytes(extent); });
	// 🔴 写上界对账：注册字节 ≥ dispatch 写上界，失败 = throw 在**变异现场**（消息点名两侧
	// 字节数与差值；meshlet B2-4② 的先例口径）。
	if (auto bound = checkBufferWriteBound(kIzbHeadAttachment, izbHeadWriteBound(gridDim)); !bound)
		throw std::runtime_error(fmt::format("IZB head 附件对账失败：{}", bound.error().describe()));
	if (auto bound = checkBufferWriteBound(kIzbNodesAttachment, izbNodesWriteBound(extent)); !bound)
		throw std::runtime_error(fmt::format("IZB nodes 附件对账失败：{}", bound.error().describe()));
	if (auto bound = checkBufferWriteBound(kIzbMaskAttachment, izbMaskWriteBound(extent)); !bound)
		throw std::runtime_error(fmt::format("IZB mask 附件对账失败：{}", bound.error().describe()));
}

/**
 * IZB 数据层的共享生命周期（节点体与 Renderer 各持引用；所有权在本服务）。
 * @see 文件头（为什么需要它 / 门关语义）
 */
export class IzbService {
public:
	/**
	 * @param vkDevice 设备层
	 * @param vkResources 资源层（descriptor heap / 深度采样槽）
	 * @param extent 初始渲染网格（只作漂移基准；对象仍懒构造）
	 * @param sync 图外同步发射账（IZB 的 buffer barrier 仍由模块发）
	 */
	IzbService(Knodax::DeviceContext& vkDevice, Knodax::Resources& vkResources,
		vk::Extent2D extent, OffGraphSync& sync)
		: device(&vkDevice), resources(&vkResources), sync(&sync), currentExtent(extent) {}

	/**
	 * 帧首（`Renderer::izbPreFrame` 调）：收割上帧 dump + 帧计数；图里有 create pass 时
	 * 确保对象在场（extent 漂移 = waitIdle 后整体重建 + 重注册附件）。
	 * @param renderExtent   本帧渲染网格
	 * @param createPassInGraph 图事实：终图里有 `izb_create` compute pass
	 */
	void preFrame(vk::Extent2D renderExtent, bool createPassInGraph) {
		if (izb)
			izb->drainReadback();
		++frameNo;
		if (!createPassInGraph)
			return;
		if (izb && currentExtent == renderExtent)
			return;
		// 旧 buffer 可能被上一帧命令引用（同 RT 缓存 / FSR 重建规则）
		device->getDevice().waitIdle();
		currentExtent = renderExtent;
		izb = std::make_unique<Knodax::IzbShadow>(
			*device, *resources, currentExtent, shadowConfig().izbGrid, *sync);
		syncGraphAttachments();
	}

	/**
	 * 重新登记三枚 buffer 附件的字节数并做写上界对账（extent 漂移后同名替换）。
	 */
	void syncGraphAttachments() {
		registerIzbGraphAttachments(currentExtent, shadowConfig().izbGrid);
	}

	/** @return 当前对象；门关 / 未构造 = nullptr（调用方决定是早退还是错）。 */
	[[nodiscard]] IzbShadow* shadow() const { return izb.get(); }

	/**
	 * @return 必在场的对象（节点体在 pass 内用：图里有 pass ⟹ 帧首已确保）
	 * @throw std::runtime_error 不在场（图与节点体契约破裂）
	 */
	[[nodiscard]] IzbShadow& requireShadow() const {
		if (!izb)
			throw std::runtime_error(
				"izb: 节点体被录但 IzbShadow 不在场（izbPreFrame 没跑或图/装配不一致）");
		return *izb;
	}

	/**
	 * 本帧是否是 dump 帧（`shadow.lua` 的 `izb.dump_frame`：第 N 帧起每 30 帧转一次）。
	 * 唯一读数点：create 节点体（要不要录 dump 拷贝）与帧末同步门位共用同一个表达式。
	 * @return true = 本帧 dump
	 */
	[[nodiscard]] bool dumpDue() const {
		const uint32_t from = shadowConfig().izbDumpFrame;
		return from != 0 && frameNo >= from && (frameNo - from) % 30 == 0;
	}

	/** @return 构造期 / 最近一次重建时的渲染网格。 */
	[[nodiscard]] vk::Extent2D extent() const { return currentExtent; }

private:
	Knodax::DeviceContext* device = nullptr;
	Knodax::Resources* resources = nullptr;
	OffGraphSync* sync = nullptr;
	vk::Extent2D currentExtent{};
	std::unique_ptr<Knodax::IzbShadow> izb;  ///< 懒构造；extent 漂移整体重建
	uint32_t frameNo = 0;                 ///< 帧计数（dump_frame 比对，1 起）
};

}  // namespace Knodax
