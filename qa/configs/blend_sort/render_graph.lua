--!role config engine
-- 本靶的渲染图：**显式 preset = "builtin_deferred"（plan base）**（含 transparent 段）。
--
-- 🔴 这里**不能**写成旧 attachments/passes 数据表（已移除）或换掉内建 deferred：内建 deferred 是唯一带
-- draws = "transparent" 那一段的图，换成自定义图而漏了它，装配期 validateBlendSupport
-- 会直接抛（这条对账是刀2 立的）。写显式 preset 选路而不是删掉本文件 = 让"走内建图"这件事
-- 在目录里可见，而不是靠缺文件回落。
return { preset = "builtin_deferred" }
