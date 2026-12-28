module;
/**
 * 入口模块 main 的**进程入口分区**（module main:entry;）。
 *
 * ## 为什么从 main:impl 拆出来（职责边界，不是"那边没余量"）
 * main:impl 的主启动流已经贴着 500 行代码红线（加 wx 外壳的 EngineLaunchOptions 后实测
 * 503/500）；而 `main()` 本身只有一件事：看命令行走 wx 外壳还是普通引擎路径。它的失效
 * 形态是"参数分派错"，与 main:impl 的"装配顺序/悬空指针"不同轴。拆出来后 main:impl
 * 只留 `runEngine`，入口分派可单独复核。
 *
 * 为什么不放进 main:wx：wx 是条件编译的（无 wx 构建退化成拒绝入口），入口分派必须在
 * 所有构建里都存在；而且普通路径不 import wx。
 */
module main:entry;
import :contract_startup;
import :contract_scene_io;

import kdxstd;

namespace {

/** `--wx` / `--wx-editor`：用户明确要编辑器外壳（不是拼写容错，只认这两个）。 */
[[nodiscard]] bool wantsWxEditor(int argc, char** argv) {
	for (int i = 1; i < argc; ++i) {
		const std::string_view arg{argv[i]};
		if (arg == "--wx" || arg == "--wx-editor")
			return true;
	}
	return false;
}

}  // namespace

/**
 * 进程入口 = 分派：`--wx` / `--wx-editor` 走 wx 外壳（GUI 主循环住主线程、引擎在独立
 * 线程），其余参数走普通窗口路径（`runEngine`，逐位不变）。
 * @param argc/argv 原样透传（wxEntry 需要）
 * @return 进程退出码
 */
int main(int argc, char** argv) {
	if (wantsWxEditor(argc, argv))
		return Knodax::runWxEditor(argc, argv);
	return Knodax::runEngine(Knodax::EngineLaunchOptions{});
}