--!role config engine
-- 本靶的渲染图：**空表 = 内建 deferred**。
--
-- 阴影 depth pass 的 MASK 变体由装配期按材质 alphaMode 烘焙（`kdx/main_assets.cppm` 的
-- `if (prim.alphaModeMask)`），与渲染图选择无关；内建图是交付路径，判据要在它上面求值。
-- 写 return {} 而不是删掉本文件 = 让「走内建图」这件事在目录里可见。
return {}
