// ffi_contract_dump —— 脚本 FFI 契约清单导出器（lua_cpp `third_party/lua_cpp/tools/ffi/apigen.py` 的 producer）。
//
// 一件事：建一台**空** `embed::State`、注册 physics_script 的 FFI 词汇表、把
// `State::dump_contract()` 打到 stdout。不需要 registry / PhysicsWorld / 设备。
//
// 为什么是独立可执行文件而不是第二份手抄清单：apigen 的语义来源（脚本名 / arity /
// 返回值 / 可失败 / 所有权 / has_context）必须取**运行时注册表**（lua_cpp ADR-0008/0015）。
// 清单从注册表现量生成，就没有第二份可以漂移的真相源；参数名则来自
// `tools/physics_script_api.hpp` 的 AST。两边一对账，"清单 arity ≠ 头文件参数个数"
// 在生成 Lua stub 之前就红。
//
// 用法（`just lua-stub` 封装了两步）：
//   ./build/tools/ffi_contract_dump --dump-contract > /tmp/contract.json
import physics_script;
import kdxstd;

#include <cstdio>

int main() {
	const std::string contract = Knodax::PhysicsScript::ffiContractJson();
	if (contract.empty())
		return 1;
	std::fwrite(contract.data(), 1, contract.size(), stdout);
	return 0;
}
