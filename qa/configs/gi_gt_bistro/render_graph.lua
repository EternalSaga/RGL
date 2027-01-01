--!role config engine
-- 渲染图选路（阶段 3 P1：显式选路 + 图源统一 Lua plan）。
-- 出厂内建 deferred 基图 = `kdx/data/plans/base/builtin_deferred.lua`（plan base）；
-- 空表 / 缺文件 / 旧 attachments/passes 数据表形态均已移除（出现即启动期报错）。
return { preset = "builtin_deferred" }
