--!role experimental config engine
-- 村庄试玩的独立音频配置（不写进 scene.lua；缺文件或 enabled=false = 不挂载音频）。
-- 文件路径按运行期资源惯例相对 CWD（引擎 CWD = build/kdx/），由 CMake 从
-- assets/audio/ 拷到 build/audio/。事件名是玩法事实，映射到哪个声音只在这里决定。
return {
    enabled = true,
    listener = "camera",
    master_volume = 0.9,

    clips = {
        footstep = {
            file = "audio/village_play/footstep.wav",
            spatial = true,
            volume = 0.95,
        },
        chest_ding = {
            file = "audio/village_play/chest_ding.wav",
            spatial = true,
            volume = 0.85,
        },
        bgm = {
            file = "audio/village_play/voyage.mp3",
            volume = 0.55,
        },
    },

    events = {
        ["play.footstep"] = "footstep",
        ["play.chest_opened"] = "chest_ding",
    },

    music = "bgm",
}
