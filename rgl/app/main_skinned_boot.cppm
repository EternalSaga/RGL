module;
#include <entt/entt.hpp>   // 蒙皮实例遍历的 registry 视图
#include <glm/glm.hpp>     // BlasInput::bindPositions 的元素类型（glm::vec3）
#include <fmt/format.h>    // fail-fast 消息的点名拼接
module main:skinned_boot;

import main;  // clang 不给分区 impl 单元隐式 import 主接口——必须显式
import rlstd;
import runtime_config;  // RuntimeConfig（签名类型；主接口的 import 不向分区传递可见性）
import scene_context;   // MeshRef（蒙皮实例的 objectSlot / asset）
import asset_table;     // AssetTable / MeshAsset（CPU 蒙皮输入的三枚平行数组）
import rt_assembly;     // RtAssembly / BlasInput（动态 BLAS 的装配入口）
import vk_device;       // DeviceContext::rtgiEnabled() 的**实际生效**值
import vkerror;         // Error::describe（装配失败的 fail-fast 消息）

namespace RGL {

/**
 * 骨骼动画 C1：给每个蒙皮实例建一枚动态 BLAS，并提交（启动期一次性）。
 *
 * ## 这条缝按什么切（为什么不是"rtgi_boot 满了就搬一段"）
 * 本函数吃「实体注册完毕后的 registry + AssetTable 的 CPU 蒙皮输入 + RtAssembly」，吐
 * 「一枚/实例的动态 BLAS + 启动抛」；它不驱动 TLAS / 探针 / 烘焙 / GT 那一串 RTGI 离线 pass。
 * 两者的失效形态不同：这里坏 = 门组合写错 / 蒙皮输入没拷 / 动态 BLAS 建不出来；
 * `main:rtgi_boot` 坏 = 驱动时序错 / 多减一次 RT 原点。此外 `main:rtgi_boot` 加完本函数后
 * 499/500 代码行贴线，按项目硬规矩「贴着上限就按职责拆，不压行数、不找有余量的文件塞」
 * 把它搬到自己的分区。
 *
 * 🔴 准入合同：`animation.enabled=true` 且 RTGI 门开时**必须** `rtgi.dynamic_tlas=true`，
 * 否则启动抛并点名三者。否则光追侧会停在绑定姿态、而光栅侧照常动——画面"看起来正常"，
 * 正是本项目最反感的那种半吊子（AGENTS 哲学 1）。
 */
void buildSkinnedDynamicBlas(RtAssembly& rtAssembly, entt::registry& rg,
 	const AssetTable& assets, const RuntimeConfig& runtime, const RGL::DeviceContext& device) {
 	if (!runtime.animationEnabled || !device.rtgiEnabled())
 		return;  // 门关 = 零调用零分配零日志（出厂锚逐位不变）
 	if (!runtime.rtgiDynamicTlas)
 		throw std::runtime_error(fmt::format(
 			"animation.enabled=true 且 rtgi.enabled=true 时必须 rtgi.dynamic_tlas=true，实测 "
 			"animation.enabled={} rtgi.enabled={} rtgi.dynamic_tlas={} —— 否则光追侧会停在绑定姿态"
 			"而光栅侧照常动（画面看起来正常，但 TLAS 引用的是静态资产 BLAS）。"
 			"要么把 rtgi.dynamic_tlas 打开，要么把 animation.enabled 关掉",
 			runtime.animationEnabled, device.rtgiEnabled(), runtime.rtgiDynamicTlas));
 	rg.view<RGL::MeshRef>().each([&](const RGL::MeshRef& ref) {
 		const auto& asset = assets.get(ref.asset);
 		if (asset.jointCount == 0u || !asset.bindPositions || !asset.skinJoints
 			|| !asset.skinWeights)
 			return;  // 非蒙皮实例：无动态 BLAS，TLAS 走资产表
 		// 指定初始化（债-118）：动态 BLAS 的顶点 buffer 由 RtAssembly 按帧槽持有，
 		// vertexAddress / indexAddress 必须 0（buildDynamicBlas 会当场核对）。
 		const BlasInput input{
 			.vertexAddress = 0u,
 			.vertexCount = asset.vertexCount,
 			.vertexStride = 12u,
 			.indexAddress = 0u,
 			.indexCount = 0u,
 			.assetId = ref.asset,
 			.label = "mesh/skinned",
 			.bindPositions = std::span<const glm::vec3>(*asset.bindPositions),
 		};
 		if (auto built = rtAssembly.buildDynamicBlas(ref.objectSlot, input); !built)
 			throw std::runtime_error(fmt::format("rtgi: 蒙皮实例 objectSlot {} asset {} 建动态 "
 				"BLAS 失败：{}", ref.objectSlot, ref.asset, built.error().describe()));
 	});
 	if (rtAssembly.dynamicBlasCount() == 0u)
 		throw std::runtime_error("animation.enabled=true 且 rtgi.dynamic_tlas=true，但场景里"
 			"没有任何带 bindPositions 的蒙皮实例——装配错，不许静默停在绑定姿态");
 	// 与 buildSceneBlas 同纪律：逐实例录制完，一次提交 + 一次等待（不是每实例一次往返）。
 	if (auto submitted = rtAssembly.submitBuilds(); !submitted)
 		throw std::runtime_error(fmt::format("rtgi: 动态 BLAS 批量提交失败：{}",
 			submitted.error().describe()));
}

}  // namespace RGL
