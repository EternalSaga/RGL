--!role config scene
-- 场景档：Bistro 外景 · 画面基线一（GI 取景）。
-- 与 `bistro_exterior.lua` 同实体、同光照；只换机位到 imgqa 的 `kBistroCams` 主用机位
-- `wetground`（坐标单一真相源 = `tools/imgqa/temporal_residual.h::kBistroCams`）。
-- 为什么不用出厂宽景机位：大全景里外景基本是 GI 且细节占比低，改动很难被测出；
-- 近景湿地面/咖啡座/绿篱的 GI 影响更明显。判据与另一条室内 DI 基线 → `docs/画面基线.md`。
return {
    entities = {
        { type = "model", file = "models/bistro_exterior.glb" },
    },

    spin = false,

    camera = {
        mode = "fps",
        -- kBistroCams::wetground（米）：position / target
        position = { -15.7946, 5.4863, 1.4969 },
        target = { -3.0544, -11.7198, -20.2296 },
    },
}
