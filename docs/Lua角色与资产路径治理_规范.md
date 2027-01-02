# Lua 角色与资产路径规范

> 范围：RGL 主仓自有 `.lua`（排除 `third_party/` 与 `build/`）。
> 真相源：角色词表、合法组合与规范路径 = `kdx/lua_roles.lua`；静态门禁 = `tools/checks/rules_lua.py`；运行期校验 = `kdx/base/config/lua_config.cppm` + `kdx/generated/lua_roles_generated.cppm`。

## 1. 角色头契约与单一真相源

- 每个自有 `.lua` 必须带 `--!role <form> <domain>` 或 `--!role experimental <form> <domain>` 文件头。头语法与 `lua_cpp` 的 `lua.header` 同一口径：只扫顶部连续 `--!` 行，允许 BOM / shebang；未知指令、空头、重复 `--!role`、重复或非法词一律报错。
- 角色由三个正交维度组成：
  - **形态** `form`：`config` / `sidecar` / `doc` / `descriptor` / `schema` / `plan` / `script` / `lib` / `meta` / `table`；
  - **归属域** `domain`：见 `kdx/lua_roles.lua` 的 `domains` 词表；
  - **生命周期** `experimental`（可选前缀，规范序在最前）：不对外承诺、可随时改写或删除的一过性实验品；不等于所有 `qa/` 冻结回归配置。
- 合法基础元组是封闭表，实际名单、规范路径 glob 与排除模式只住在 `kdx/lua_roles.lua`。改表后运行 `just lua-roles` 重新生成 `kdx/generated/lua_roles_generated.cppm`，并用 `just lua-roles-check` 做逐字节对账；生成物不得手改。静态规则通过 `tools/lua_roles.py` 读取同一份 schema。
- 图 plan 角色按用途分三类（基础元组 `plan` × 域）：`plan render` = 特性 plan，`kdx/data/plans/*.lua`（water / vfx / upscale 等；根目录 glob 的 `*` 不跨 `/`，不覆盖子目录）；`plan base` = 引擎内置基础图，`kdx/data/plans/base/*.lua`；`plan stylized` = 游戏专属风格化图，`kdx/data/plans/stylized/*.lua`。
- 运行期按基础 `(form, domain)` 匹配，`experimental` 只作正交标志放行；专项加载器需要时可另判该标志。`kdx/lua_roles.lua` 自身声明 `--!role schema lua`。

## 2. 静态门禁（`tools/checks/rules_lua.py`）

接入 `tools/checks/main.py` 的 style 段与 `just checks --strict`；扫描面为空、schema 解析出 0 条、生成物缺失或基线不可用都必须报 error，不得当作“没有问题”。

规则：

1. **必填与语法**：全仓自有 `.lua` 必须经与 `lua.header` 同规则的头部解析；缺 `--!role`、未知指令、重复/非法词、空角色报 error。
2. **合法元组与规范路径**：读 `kdx/lua_roles.lua`；不在封闭表内的组合或路径不匹配该组合规范模式报 error。
3. **`import` 静态约束**：`import(...)` 只允许单一字符串字面量；变量/拼接/表达式报 error。纯数据形态（`config` / `sidecar` / `doc` / `descriptor` / `schema` / `table`）禁止发起 `import`；运行时形态中 `script` / `plan` / `lib` 才允许发起。
4. **纯数据档禁运行时调用**：上述纯数据形态禁止调用运行时宿主 FFI（名单见 `tools/checks/config.py` 的 `LUA_RUNTIME_FFI_CALLS`）。
5. **正反锚点**：`lua_role_scope_checks` 同时跑角色规则锚点与 `_CLOSURE_ANCHORS`（合成输入，不写盘）；任一阳性样本没报出预期错误、或阴性样本误报，都判规则失效 error。
6. **资产与脚本引用闭合**：见 §4，同样配正反锚点与只减基线。

测试面：`tests/test_lua_config.cppm` 钉期望角色匹配 / `experimental` 放行 / 错配与缺头拒绝 / 文件入口；`tests/test_physics_script.cppm`、`tests/test_play_script.cppm`、`tests/test_entity_script.cppm`、`tests/test_lua_graph_plan.cppm` 各自钉角色错配、缺头、`experimental` 放行与 `Lib::External` 沙箱；`tests/test_mesh_cell_map_io.cppm` 与 `tests/test_project_create.cppm` 钉编辑器写回保头。

## 3. 运行期宿主消费

- `kdx/base/config/lua_config.cppm` 提供带期望 `LuaRole` 的 `parseLuaConfigWithLimits` / `parseLuaConfig` / `loadLuaConfigFile` 重载，以及脚本宿主用的 `requireLuaRole`。策略经 `lua::embed::State::set_header_policy` 在解析 AST 前裁决，按基础 `(form, domain)` 匹配并返回点名期望角色与实际角色的错误。
- 所有生产侧文件加载入口必须传入期望基础角色：`config engine` / `config scene` / `config project` / `config render`、`sidecar asset` / `sidecar terrain`、`descriptor vfx`、`doc level`、`schema shader` / `schema rpc`、`table qa`。不传 `expected_role` 的默认重载只保留给内联单测文本，不用于生产文件加载。
- 四个脚本宿主装载前必须按基础角色校验：
  - `physics_script_impl.cppm` → `script physics`；
  - `play_script_impl.cppm` → `script play`；
  - `entity_script_impl.cppm` → `script entity`；
  - `lua_graph_plan_impl.cppm` → `LuaGraphPlanHost::load(path, expectedRole, error)` 按用途传期望角色：特性 plan 加载口（`lua_plan_provider.cppm`）传 `plan render`，引擎内置基础图传 `plan base`，游戏专属风格化图传 `plan stylized`；角色策略装在候选 State 的解析 AST 前，仅内部 prelude chunk `@rg_prelude` 豁免，用户脚本一律严格校验。
- 四个宿主均使用 `Lib::External`：不给 `io` / `os` / `debug` / `package`，也不给 `Load`（`dofile` / `loadfile` / `load` 不可用）。当前不注册 `import` resolver；`set_native_import_enabled(false)` 保持关闭。
- `tools/schema_loader.cppm`：`loadSchema` 只收 `schema shader`，`loadLuaToJson` 收 `schema shader` 或 `schema rpc`。
- `tools/imgqa/imgqa_lua_data.cpp` 的 `parseLuaFile` 由调用方显式传 `LuaDataRole`（`ConfigEngine` / `ConfigScene` / `ConfigRender` / `TableQa`），不按路径或内容猜角色。
- **写回保头**：任何经 `emit_data_source` 写出的 `sidecar` / `doc` / 项目骨架必须通过 `EmitOptions.header` 写出对应角色。CellMap `toLuaSource` 输出 `doc level`；项目骨架按文件名输出 `config project` / `config scene` / `config engine` / `doc level`。

## 4. 资产与脚本引用闭合（债-161 可机械化投影）

`lua_closure_checks` 检查源树引用闭合，静态闭合不替代运行期 loader 的 sidecar 计数 / AABB 对账：

1. 场景档（`config scene` 与旧式 `config engine` 的 `scene.lua`）中 `entities[].file`（`models/<name>.glb`）→ `assets/<name>.glb` 必须存在；同名 `assets/<name>.kdx.lua` 若存在，其角色由路径规则固定为 `sidecar asset`；`play.script` → `kdx/data/scripts/` 下 `script play`；`physics.script` → 同目录下 `script physics`；场景 `cell_map` → 对应 `config` 目录下 `doc level`。
2. `doc level` 的 `terrain_source` → 同目录 `sidecar terrain`；`placements[].script` → `configDir/data/scripts/` 下 `script entity`。
3. `sidecar terrain` 的 `mesh` → `assets/<name>.glb` 存在；`config project` 的 `scenes[]` → 同目录 `scenes/<id>.lua` 存在且为 `config scene`。
4. `assets/*.glb` 与 `assets/*.kdx.lua` 一对一：孤儿 sidecar 直接 error；尚无同名 sidecar 的 glb 登记进只减基线。
5. **债-161 边界**：只做结构闭合与可机械化投影，不重开 `docs/还债总账.md` 债-161 已结的 ①（`material_styles` / `entities[].scale` 错位）与 ②（`isLamp` 路由入口），不替代未结的 ③（`meshlet_pack --must-l0-diag` 收编进 sidecar `pack` 段 Phase 2）。
   - `material_styles`：全仓非注释代码 0 处，基线固定 0；出现即 error。
   - `config` 场景中 `type="model"` 且 `scale ≈ 0.01`（厘米→米单位修正）：带只减基线；单位修正应归资产 sidecar `unitScale`，不是实例变换。

只减基线 = `tools/checks/lua_closure_baseline.json`（字段说明写在 `_comment`），由 `tools/checks/main.py` 校验：新增引用/新资产/新单位修正按未登记 error；确实收敛后用 `python3 tools/checks/main.py --update-lua-closure-baseline` 重写基线。`just checks` 输出当前 `Lua 资产闭合与债-161 投影` 读数。

## 5. 门禁与重开时机

- 交付前必跑：`just build` → `just test` → `just tools-check` → `just checks --strict` → `just gates`（六步全绿）。改动渲染数据加载或资产路径后按 `kdx-verify` 跑 `just regress` 确认画面无回归。
- 重开时机：
  - 出现首个公共 Lua 脚本库需求时，单开接线计划启用基于 `kdx/lua_roles.lua` 允许边的 `ModuleResolver`（`lib shared` → `kdx/data/scripts/lib/*.lua`）；
  - RGL 将 `lua_core` 统一切为单份共享核心并出现真实 native 插件需求后，才允许开启 `set_native_import_enabled(true)`；
  - 新增形态/域/基础元组或路径模式时只改 `kdx/lua_roles.lua` 并跑 `just lua-roles` / `just lua-roles-check`，不在代码或文档里手抄第二份名单。
