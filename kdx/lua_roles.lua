--!role schema lua
-- kdx/lua_roles.lua —— 全仓 `.lua` 角色头 `--!role` 的**唯一合法组合与规范路径表**。
--
-- 单一真相源：生成物 `kdx/generated/lua_roles_generated.cppm`（C++ 运行期宿主消费）与
-- `tools/checks/rules_lua.py`（全仓静态门禁）都读本文件；改本文件后跑 `just lua-roles`。
--
-- 角色 = 可选前缀 `experimental` + 封闭的 `(form, domain)` 基础元组，规范序：
--   `--!role <form> <domain>` 或 `--!role experimental <form> <domain>`
--
-- `experimental` 的语义 = **不对外承诺、可随时改写或删除的一过性实验品**；
-- 它不等于所有 `qa/` 冻结回归配置。运行期宿主按基础 `(form, domain)` 匹配，
-- `experimental` 是正交可见性标志。
--
-- 路径模式（`paths`）按基础元组匹配，`*` 匹配单段、`**` 匹配任意段；
-- `excludes` 命中的路径即使被 `paths` 覆盖也不归该元组。
return {
    version = 1,
    experimental_token = "experimental",
    forms = {
        "config", "sidecar", "doc", "descriptor", "schema",
        "plan", "script", "lib", "meta", "table",
    },
    domains = {
        "engine", "render", "scene", "project", "asset", "terrain",
        "level", "vfx", "play", "physics", "entity", "editor", "qa", "shared",
        "shader", "rpc", "lua", "stub", "base", "stylized",
    },
    tuples = {
        {
            form = "config", domain = "engine",
            paths = { "configs/*.lua", "qa/configs/*/*.lua" },
            excludes = { "qa/configs/*/project.lua" },
            loader = "runtime/shadow/camera/diagnostics/scene/audio/sim/input/material_wiring/render_graph/playground/subsystem manifest",
            note = "引擎/运行时/渲染通用配置",
        },
        {
            form = "config", domain = "scene",
            paths = { "configs/scenes/*.lua", "qa/configs/*/scenes/*.lua" },
            excludes = {},
            loader = "scene_config_profile.cppm",
            note = "场景档；引用模型/脚本由静态闭合检查",
        },
        {
            form = "config", domain = "project",
            paths = { "qa/configs/*/project.lua" },
            excludes = {},
            loader = "project_model.cppm / project_create.cppm",
            note = "项目描述档",
        },
        {
            form = "config", domain = "render",
            paths = { "kdx/data/presets/*.lua" },
            excludes = {},
            loader = "procedural_preset_parse_impl.cppm",
            note = "内置渲染侧数据档（当前为 experimental config render）",
        },
        {
            form = "sidecar", domain = "asset",
            paths = { "assets/*.kdx.lua" },
            excludes = {},
            loader = "asset_profile_impl.cppm / main_assets.cppm",
            note = "模型资产 sidecar（与同名 .glb 一对一）",
        },
        {
            form = "sidecar", domain = "terrain",
            paths = { "qa/configs/*/data/terrain.kdx.lua" },
            excludes = {},
            loader = "main_cell_map.cppm / project_create.cppm / project_model_health.cppm",
            note = "地形逻辑 sidecar",
        },
        {
            form = "descriptor", domain = "vfx",
            paths = { "tests/fixtures/vfx/*.kdx.lua", "qa/configs/*/data/vfx/*.kdx.lua" },
            excludes = {},
            loader = "vfx_descriptor_document.cppm / vfx_runtime_impl.cppm",
            note = "VFX 描述符",
        },
        {
            form = "doc", domain = "level",
            paths = { "qa/configs/*/data/cell_map*.lua" },
            excludes = {},
            loader = "mesh_cell_map_io_parse.cppm / mesh_cell_map_io_write.cppm",
            note = "关卡 CellMap 文档（编辑器写回保头）",
        },
        {
            form = "schema", domain = "shader",
            paths = { "kdx/shaders/*_schema.lua", "kdx/upscale_grad_manifest.lua" },
            excludes = {},
            loader = "tools/schema_loader.cppm / cmake/KdxReflection.cmake / tools/checks/rules_math_view.py",
            note = "shader 反射契约 schema（含 §3.4 固定梯度 manifest）",
        },
        {
            form = "schema", domain = "rpc",
            paths = { "kdx/rpc_schema.lua" },
            excludes = {},
            loader = "tools/checks/rules_rpc.py / just reflect",
            note = "RPC 能力清单",
        },
        {
            form = "schema", domain = "lua",
            paths = { "kdx/lua_roles.lua" },
            excludes = {},
            loader = "tools/lua_roles.py / just lua-roles",
            note = "本角色表自身（元数据自描述）",
        },
        {
            form = "plan", domain = "render",
            paths = { "kdx/data/plans/*.lua" },
            excludes = {},
            loader = "lua_graph_plan_impl.cppm",
            note = "Lua 渲染图特性 plan（water / vfx / upscale 等；`*` 不跨 `/`，不入子目录）",
        },
        {
            form = "plan", domain = "base",
            paths = { "kdx/data/plans/base/*.lua" },
            excludes = {},
            loader = "lua_graph_plan_impl.cppm",
            note = "引擎内置基础图 Lua plan",
        },
        {
            form = "plan", domain = "stylized",
            paths = { "kdx/data/plans/stylized/*.lua" },
            excludes = {},
            loader = "lua_graph_plan_impl.cppm",
            note = "游戏专属风格化图 Lua plan",
        },
        {
            form = "script", domain = "physics",
            paths = { "kdx/data/scripts/physics_*.lua" },
            excludes = {},
            loader = "physics_script_impl.cppm",
            note = "物理脚本（当前为 experimental script physics）",
        },
        {
            form = "script", domain = "play",
            paths = { "kdx/data/scripts/play_*.lua" },
            excludes = {},
            loader = "play_script_impl.cppm",
            note = "试玩控制器脚本（当前为 experimental script play）",
        },
        {
            form = "script", domain = "entity",
            paths = { "qa/configs/*/data/scripts/*.lua" },
            excludes = {},
            loader = "entity_script_impl.cppm",
            note = "每实体脚本（实验项目目录带 experimental 前缀）",
        },
        {
            form = "lib", domain = "shared",
            paths = { "kdx/data/scripts/lib/*.lua" },
            excludes = {},
            loader = "受控 import(id) resolver",
            note = "预留公共纯 Lua 库（当前空面）",
        },
        {
            form = "meta", domain = "stub",
            paths = { "tools/lua/*_api.lua" },
            excludes = {},
            loader = "tools/lua_stub.py / tools/lua_graph_api.py",
            note = "编辑器补全 stub（生成物，引擎不加载）",
        },
        {
            form = "table", domain = "qa",
            paths = { "tools/imgqa/data/*.lua" },
            excludes = {},
            loader = "tools/imgqa/imgqa_lua_data.cpp / judgments_table.cpp",
            note = "imgqa 判据/区域数据表",
        },
    },
}
