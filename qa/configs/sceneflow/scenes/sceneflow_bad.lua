--!role config scene
-- 坏场景档：entities 不是数组（解析必须响亮失败）→ CPU 校验拒绝、旧场景继续。
return {
    entities = "this is not an entity array",
}
