module;
// main 接口分片（main:contract_scene_io）——从 main.cppm 拆出的声明切片。
// 仅供 main 各分区按需 import；不要再让所有 main:* 分区 import 整个 main
// （那会让每个分区的 import 闭包都背上主接口的全部依赖）。
export module main:contract_scene_io;
import :contract_startup;
import kdxstd;
import editor_ticket;
import frame_perf;
import runtime_scene;
import vk_device;
import vk_instance;
import vk_swapchain;
import vk_resources;
import debug_rpc;

namespace Knodax {


/**
 * 单个场景世界的一次装配 + 帧循环的入参（实现与逐段契约 = main:scene_world）。
 * 全部字段都是引用或可空回调；调用方（main:scene_host）保证它们活过本次调用。
 */
export struct SceneWorldIo {
	StartupConfigs& configs;  ///< 本场景配置（camera 会被 move 进 registry；调用方持有）
	const PreWindow& pre;     ///< 建窗派生量（持久）
	const EngineLaunchOptions& options;  ///< 启动方式（编辑器协议/外壳链接口）
	AppContext& instance;     ///< Vulkan 实例（持久）
	DeviceContext& device;    ///< 设备（持久）
	Swapchain& swapchain;     ///< 交换链（持久）
	Resources& resources;     ///< 资源层（持久；场景槽作用域由宿主开关）
	/// 玩法/脚本侧场景激活车道（持久层；空 = 旧路径不接线）。世界装配期放进 registry ctx，
	/// `play_script` 的 `request_portal` 写它，场景宿主在帧边界 drain。
	std::shared_ptr<SceneActivationMailbox> sceneMailbox;
	/// 引擎侧高频性能测量源（场景宿主持久持有；场景世界帧尾喂样本，场景切换时 reset）。
	std::shared_ptr<FramePerfTracker> perfTracker;
	/// 性能汇总票据通道（owner = 持久帧边界；跨场景存活，场景世界只挂 drain 钩子）。
	std::shared_ptr<EditorTicketChannel> perfTicketChannel;
	/// RPC 场景作用域 provider 的注册口（app 持久层提供；空 = RPC 未启用/打包排除）。
	/// 场景装配时 set(provider)，卸载析构前 set(nullptr)：无场景世界时宿主回 503。
	std::function<void(std::shared_ptr<RpcProvider>)> rpcSetProvider;
	/// 帧边界 poll（app 持久 RPC 宿主；空 = 不 poll）。钩子内先 settle 再 poll。
	std::function<void()> rpcPoll;
	std::function<bool()> frameBoundaryLeave;  ///< 帧边界退出判据（场景宿主；空 = 不询问）
	std::function<void()> onSceneReady;        ///< 世界装配完成、帧循环前回调（可空）
};


/**
 * 装配并运行一个场景世界，直到 AppExit / frameBoundaryLeave / 渲染错误。
 * 返回即整个场景世界已析构（换场/卸载的下一个动作因此安全）。
 * @return 0 = 正常收尾；-1 = 装配/渲染错误（已日志）
 */
export int runSceneWorld(SceneWorldIo& io);


/**
 * 运行期场景宿主：持久设备层之上驱动初始场景 → 换场/卸载 → 退出的外层循环。
 * 命令来源 = 编辑器协议单槽意图（latest-wins）或无头探针 `KDX_SCENE_PROBE`；
 * 换场前在 CPU 侧完整校验目标场景，失败保留旧场景（详见 main:scene_host 文件头）。
 * @return 0 = 正常退出；-1 = 场景装配/渲染错误
 */
export int runSceneHost(AppContext& instance, DeviceContext& device, Swapchain& swapchain,
	Resources& resources, const StartupConfigs& configs, const PreWindow& pre,
	const EngineLaunchOptions& options);


/**
 * wx 编辑器外壳入口（定义在 `main:wx`）：建 wxFrame/视口/操作面板，在引擎线程上调用
 * `runEngine`（`x11Window` = 视口 XID）。`main()` 见到 `--wx` 时调用本函数。
 * @param argc/argv 原样透传（wxEntry 需要）
 * @return 进程退出码
 */
export int runWxEditor(int argc, char** argv);

}  // namespace Knodax
