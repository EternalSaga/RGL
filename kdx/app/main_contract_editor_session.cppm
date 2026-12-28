module;
// main 接口分片（main:contract_editor_session）——从 main.cppm 拆出的声明切片。
// 仅供 main 各分区按需 import；不要再让所有 main:* 分区 import 整个 main
// （那会让每个分区的 import 闭包都背上主接口的全部依赖）。
export module main:contract_editor_session;
import editor_protocol;

namespace Knodax {


/**
 * 项目/场景/资产目录 → 协议观测（定义在 main:shell_state；与 scriptsDir 同一个发布处、
 * 同一个单写者）。sceneDir = configDir/scenes（不存在 = 项目根），assetDir = CWD/models
 * 的绝对路径；面板的「打开目录」按钮只读这三个字段。
 * @param protocol 编辑器协议（引擎线程启动期调用一次）
 */
export void publishSessionPaths(EditorProtocol& protocol);

}  // namespace Knodax
