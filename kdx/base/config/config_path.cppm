module;
/**
 * config_path —— 配置目录与配置文件路径的**唯一拼写点**（kdxbase，纯 CPU、零设备）。
 *
 * ## 这条缝是什么（职责，不是行数）
 *
 * 输入 = 环境变量 `KDX_CONFIG_DIR`（未设/空 = `"configs"`）；输出 = 配置目录与
 * 「配置目录 + '/' + 文件名」。它不认识任何具体配置文件，也不读文件——只是路径拼接。
 * 原先声明住 `main:contract_common`、定义住 `main:startup`：`main:*` 分区不能被
 * 外部/独立模块 import，而 `shader_playground` / `cellmap` / `play` 等子系统与后续
 * shared library 都要读配置目录 ⟹ 提升为独立模块（阶段 3a 契约下沉）。
 *
 * 对外面 = `configDir()` / `configPath(const char*)`；消费方 = `main:startup`
 * （装载七份 lua）、`main:subsystems`（启动 profile 路径拼接）、`main:cell_map` /
 * `main:play` 等子系统（配置目录下的脚本/文档路径）。它只 import kdxstd。
 */
export module config_path;
import kdxstd;

namespace Knodax {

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
export std::string configDir() {
	const char* dir = std::getenv("KDX_CONFIG_DIR");  // std::getenv 经 import kdxstd（kdxstd.cppm 已导出）
	return (dir && *dir) ? std::string(dir) : std::string("configs");
}

/**
 * 配置文件完整路径 = `configDir() + "/" + fileName`。
 * @param fileName 配置文件名（如 `"scene.lua"`）
 * @return 拼接后的路径字符串
 */
export std::string configPath(const char* fileName) {
	std::string dir = configDir();
	if (!dir.empty() && dir.back() != '/' && dir.back() != '\\')
		dir.push_back('/');
	dir += fileName;
	return dir;
}

}  // namespace Knodax
