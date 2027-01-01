--!role experimental config engine
-- 程序化场景（qa/configs/proc_scene）的渲染图：**显式 preset = "builtin_deferred"（plan base）**。
--
-- 选内建 deferred 而不是自定义图，两条理由：
--   1. 本场景的被观测量是"球在地面上投了什么"，走交付图才代表交付路径；
--   2. 内建 deferred 自带 transparent 段与全套后处理（ao / tonemap），装配期那条
--      「BLEND 图元 vs 图形态」的对账不会被本目录意外触发（预设全是 OPAQUE）。
-- 选路规则见 configs/render_graph.lua 头注；`variant` 键已删除（写它 = 启动报错）。
return { preset = "builtin_deferred" }
