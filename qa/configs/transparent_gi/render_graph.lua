--!role config engine
-- 本靶的渲染图：**显式 preset = "builtin_deferred"（plan base）**（含 transparent 段）。
--
-- 本靶的被测对象就是 transparent pass 里的 BLEND 图元，所以必须走内建图；写显式 preset 选路
-- 而不是删掉本文件 = 让"走内建图"这件事在目录里可见，而不是靠缺文件回落。
return { preset = "builtin_deferred" }
