// entity_ffi_contract_dump —— 每实体脚本 FFI 契约清单导出器（apigen 的第三个 producer）。
//
// 一件事：建一台**空** `embed::State`、注册 entity_script 的 FFI 词汇表、把
// `State::dump_contract()` 打到 stdout。不需要 registry / CellMap / 设备。
//
// 为什么是**第三个可执行文件**而不是给已有的 producer 加旗标：`apigen.py` 调 producer
// 的命令行是写死的 `<producer> --dump-contract`（它不给额外参数留位置），而三份契约必须
// 分别生成三份 stub。注册表仍是唯一真相源：每条路都只是把各自 `registerFfi` 的现量导出来。
//
// 判据：`just lua-stub-check` 把生成物与仓库里的 `tools/lua/entity_script_api.lua` 逐字节比；
// 语义（名字/arity/可失败）来自这里，参数名来自 `tools/entity_script_api.hpp` 的 AST。
//
// 用法（`just lua-stub` 封装了这些步骤）：
//   ./build/tools/entity_ffi_contract_dump --dump-contract > /tmp/entity_contract.json
import entity_script;
import kdxstd;

#include <cstdio>

int main() {
	const std::string contract = Knodax::EntityScriptHost::ffiContractJson();
	if (contract.empty())
		return 1;
	std::fwrite(contract.data(), 1, contract.size(), stdout);
	return 0;
}
