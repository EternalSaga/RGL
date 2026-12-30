--!role config engine
-- 本靶的渲染图：**空表 = 内建 deferred**（含 transparent 段）。
--
-- 本靶的被测对象就是 transparent pass 里的 BLEND 图元，所以必须走内建图；写 return {}
-- 而不是删掉本文件 = 让"走内建图"这件事在目录里可见，而不是靠缺文件回落。
return {}
