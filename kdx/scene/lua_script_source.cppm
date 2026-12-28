/**
 * lua_script_source —— 读一份 Lua 脚本源文件（kdxscene，零设备）。
 *
 * 为什么单独一模块：`lua_graph_plan_impl.cppm` 已顶 500 代码行护栏，而「读整份文件」
 * 与 plan builder/FFI 失效形态不同轴（IO 失败 vs op 生成错）。本模块只做 IO，不猜路径、
 * 不做编码转换；错误消息点名路径。
 */

export module lua_script_source;

import kdxstd;

namespace Knodax {

/**
 * 读整份文本文件。
 * @param path 文件路径（CWD 相对或绝对，由调用方决定）
 * @param source 出参：文件全文（失败时清空）
 * @param error 失败消息（读不到 = 点名路径）
 * @return true = 读成功
 */
export bool readLuaScript(std::string_view path, std::string& source, std::string& error) {
	error.clear();
	source.clear();
	std::ifstream in{std::string{path}};
	if (!in.is_open()) {
		error = "cannot open lua script '" + std::string{path} + "'";
		return false;
	}
	char buffer[4096];
	while (in.read(buffer, sizeof buffer) || in.gcount() > 0)
		source.append(buffer, static_cast<size_t>(in.gcount()));
	return true;
}

}  // namespace Knodax
