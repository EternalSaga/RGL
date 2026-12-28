module;
#include <entt/entt.hpp>  // makeSceneRpcProvider 签名含 entt::registry

export module debug_rpc_exec;

import kdxstd;
import debug_rpc;    // RpcProvider / RpcRequest / RpcResponder（纯值类型）
import asset_table;  // AssetTable（材质写通道 / 参数页构建）
import vk_renderer;  // Renderer（/shot 帧捕获宿主）
import runtime_config;  // RuntimeConfig（/decorate 探针读配置门：aa / velocityField / ssr.enabled）

namespace Knodax {

/**
 * RPC 协议**执行层 + 场景装配**（Phase 10b 批 11b.2；传输已迁到动态插件）。
 *
 * 分层：`rpc_host`（plugins/rpc/host）= 队列 / 超时 / 停机结算 / 帧边界 poll；
 * 本模块 = 协议解析 → registry/渲染器套用 → 跨帧会话。
 *
 * 返回的 `RpcProvider` 是**场景作用域**的：`apply` 分发请求、`settle` 每帧帧首结算跨帧
 * 端点、`shutdown` 在场景卸载前结算在途应答。注册/注销由 app 持久层负责
 * （`SceneWorldIo::rpcSetProvider`），所以没有场景世界时这些路由由宿主回 503。
 *
 * 帧边界时序（settle 在 system 链之前）：`/camera`、`/param` 套用后**本帧即生效**；
 * `/shot` 帧首请求 → 本帧 drawFrame 回读 → **下帧**帧首结算写盘；`/quit` 由 app 层先接。
 *
 * @param registry 场景 registry（相机/面板态 + 跨帧会话）
 * @param assets 资产表（材质写通道 + 参数页构建）
 * @param renderer 渲染器（/shot 帧捕获）
 * @param runtime runtime.lua 生效值（`/decorate` 探针的配置门读数；只读）
 * @return provider（apply 恒非空；空结构只会在未来拆分时出现）
 *
 * 端点与各自的超时**不在本文件抄**（抄一次漂一次）——名单 = `kdx/rpc_schema.lua`，
 * 运行期发现面 = 根路由的回包。请求字段名吃 `rpc_field::<端点>::<字段>` 生成常量。
 */
export RpcProvider makeSceneRpcProvider(entt::registry& registry, AssetTable& assets,
	Renderer& renderer, const RuntimeConfig& runtime);

}  // namespace Knodax
