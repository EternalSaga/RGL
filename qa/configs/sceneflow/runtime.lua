-- 运行期换场探针的运行配置：headless（无窗离屏）+ 小尺寸 + RT/重特性全关，
-- 让每次场景重建都只走基础 deferred 路径（换场正确性才是本目录的被测对象）。
-- 一次性截图仍走 tools/smoke.py --config-base qa/configs/sceneflow（它会再补 RPC 段）。
return {
    headless = true,
    headless_size = { 640, 360 },
    win_size = { 640, 360 },
    show_after = -1,
    present_mode = "immediate",
    aa = "off",
    rtgi = {
        enabled = false,
        reference = false,
        denoise_shape = false,
        denoise_split_tail = false,
    },
}
