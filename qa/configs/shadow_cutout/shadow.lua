--!role config engine
-- 阴影门：本靶的**被测对象**。冻结值只是副本的起点；imgqa 在两臂的副本里覆写成
-- mode = "csm"（on）与 mode = "none"（off），仓库里的本文件一个键都不碰。
--
-- `izb = { on = false }` 是承重的：IZB 是光空间硬影 mask，开着它会再叠一层硬边影，
-- 与「MASK depth pass 有没有 discard」这条性质无关，却会改变 cov 的分子。关掉它把
-- 两臂之差收窄到 CSM 的 shadow 项本身。
return {
    mode = "csm",
    izb = { on = false },
}
