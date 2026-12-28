// play_ffi_contract_dump —— 试玩控制器脚本 FFI 契约清单导出器（apigen 的第二个 producer）。
//
// 一件事：建一台**空** `embed::State`、注册 play_script 的 FFI 词汇表、把
// `State::dump_contract()` 打到 stdout。不需要 registry / CellMap / 设备。
//
// 为什么是**第二个可执行文件**而不是给 `ffi_contract_dump` 加一个 `--play` 旗标：
// `apigen.py` 调 producer 的命令行是写死的 `<producer> --dump-contract`（它不给额外参数留位置），
// 而两份契约必须分别生成两份 stub。要单二进制就得同时改 apigen（third_party 的东西，
// 不该为本地门禁改它）。注册表仍是唯一真相源：两条路都只是把各自 `registerFfi` 的现量导出来。
//
// 判据：`just lua-stub-check` 把生成物与仓库里的 `tools/lua/play_demo_api.lua` 逐字节比；
// 语义（名字/arity/可失败）来自这里，参数名来自 `tools/play_script_api.hpp` 的 AST。
//
// 用法（`just lua-stub` 封装了两步）：
//   ./build/tools/play_ffi_contract_dump --dump-contract > /tmp/play_contract.json
import play_script;
import kdxstd;

#include <cstdio>

int main() {
	const std::string contract = Knodax::PlayScript::ffiContractJson();
	if (contract.empty())
		return 1;
	std::fwrite(contract.data(), 1, contract.size(), stdout);
	return 0;
}
