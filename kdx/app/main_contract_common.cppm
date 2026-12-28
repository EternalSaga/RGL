module;
// main 接口分片（main:contract_common）——从 main.cppm 拆出的声明切片。
// 仅供 main 各分区按需 import；不要再让所有 main:* 分区 import 整个 main
// （那会让每个分区的 import 闭包都背上主接口的全部依赖）。
export module main:contract_common;
import kdxstd;
import kdxfmt;

namespace Knodax {


// 用 `export { }` 包一块：doc 检查的"可跳过 template 引入行"只认行首 `template`，
// 而 `export template` 同一行写法会漏判（先例 = pass_vocabulary.cppm 同款注释）。
export {

/**
 * 解包启动期 expected：失败即抛，消息 = 「标签: 底层描述」。
 *
 * 定义放在主接口单元是**被迫的例外**（本文件其余全是声明）：它是个模板，而 main:scene 与
 * main:assets 两侧都要用（拆分区前它住 main:scene 的匿名 namespace）。模板要么写在接口里，
 * 要么每个分区各抄一份——后者正是它当初要治的病（见下一段），所以选前者。
 *
 * main:scene 此前有 **10 处**逐字同构的四行段 `if (!x) throw std::runtime_error(fmt::format(
 * "{} …失败: {}", x.error().describe()))`。批 14.4 加第 11 处（velocity RT）时收成一处——
 * 十份副本意味着"改错误消息口径"要改十处，而漏改的那处**只在失败路径上被读到**，
 * 正是最不容易被发现的那条路径（本项目在日志文案上漂过不止一次）。
 * 消息格式与旧代码逐字一致（`"{}: {}"` + 原标签），启动失败输出零变化。
 */
template <class Exp>
auto orThrow(Exp&& result, const char* what) {
	if (!result)
		throw std::runtime_error(fmt::format("{}: {}", what, result.error().describe()));
	return *result;
}

}  // export


/**
 * 配置目录（相对 CWD）。**默认 `"configs"`**；环境变量 `KDX_CONFIG_DIR` 可覆盖为
 * 另一目录（绝对或相对 CWD 均可），供自动化测试把配置放到一次性目录里跑（现成使用者 =
 * `tools/smoke.py`，入口 `just smoke` / `just shot`；imgqa 的 profile 目录同款）。
 * 反面做法是改 `build/kdx/configs/` 副本：那份**不会**被下次 `just build` 自动复原
 * （`copy_if_different` 只在源更新时才覆盖，见 cmake/KdxRuntimeAssets.cmake），于是
 * 配置出现两个真相源且"忘复原"是静默的——本 env 覆盖正是为绕开它而存在。
 *
 * **只覆盖配置目录**：资产路径（`models/` `env/` `skybox/` `generated_shaders/`）
 * 仍按 CWD 相对解析，契约不变（见 AGENTS.md「CWD 必须是 build/kdx/」）。
 * @return 配置目录路径（不带尾分隔符；env 未设 = `"configs"`）
 */
export std::string configDir();


/**
 * 配置文件完整路径 = `configDir() + "/" + fileName`。
 * @param fileName 配置文件名（如 `"scene.lua"`）
 * @return 拼接后的路径字符串
 */
export std::string configPath(const char* fileName);

}  // namespace Knodax
