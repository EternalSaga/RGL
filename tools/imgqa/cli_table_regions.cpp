// imgqa CLI 注册表 · **regions 段**（按材质分割的标签图 + 区域清单）。
//
// 另立 TU 的理由与 `cli_table_material.cpp` 逐字相同：主表撞「单文件 < 500 代码行」，缝按
// **仪器**切。规矩与主表一致：默认值只准写在这里（`-h` 的 synopsis、`imgqa args regions` 的回显
// 与 dispatch 拿到的值全部从这张表来）；notes 只从既有权威散文（`regions.cpp` /
// `region_labels.h` 的头注释、`material_attribution.h` 的 objectID 语义）里摘，**不许新写事实**。
#include "cli.h"

#include <vector>

namespace RGL::imgqa {

std::vector<SubcommandSpec> regionSpecs()
{
    return {
        /* regions */
        SubcommandSpec{
            "regions",
            "按材质分割的标签图 + 区域清单（objectID → glb 材质名 → 规则表；**本轮不出画质指标**，"
            "只交付掩膜的来源）",
            {
                FlagSpec{ "--build-labels", nullptr,
                    "起引擎采 object_id 并出三件产物（labels_<tag>.bin / .json / .png）；不给 = "
                    "只把规则表与 glb 的 132 条材质做一次分类审计（便宜两个量级，改表先跑这条）",
                    FlagKind::Bool },
                FlagSpec{ "--pose-from", "",
                    "已有臂的 manifest.json **或它所在目录**：读 camera.position/target/"
                    "fovDegrees 与 frame，用**同一位姿**重采集（与 --camera 二选一；缺 camera 块"
                    "直接抛，不猜位姿）",
                    FlagKind::String },
                FlagSpec{ "--camera", "",
                    "仓库机位预设名（doorframe / wetground / doorpanel / brickfence / report1 /"
                    " report2，真相源 = temporal_residual.h 的 kBistroCams），与 --pose-from"
                    " 二选一",
                    FlagKind::String },
                FlagSpec{ "--frame", "64",
                    "只配 --camera 那条路：写进 JSON 溯源的帧号（**不进锚点**，见 notes 的帧号"
                    "口径）",
                    FlagKind::Number },
                FlagSpec{ "--config", "configs",
                    "配置基底（相对路径按工程根展开）。object_id 附件由 picking 门装饰，走"
                    " ProfileOpts::overridePicking 这枚既有例外门，配置里的其余一切不动",
                    FlagKind::String },
                FlagSpec{ "--glb", "bistro_exterior.glb",
                    "材质名的唯一真相源（objectID → primitive → materials[].name），按"
                    " build/rgl/models/ 解析；图例 JSON 里带它的路径、字节数与 sha256",
                    FlagKind::String },
                FlagSpec{ "--rules", "tools/imgqa/data/regions.lua",
                    "区域规则表（条目只有 name + match 两个键，未知键直接点名）",
                    FlagKind::String },
                FlagSpec{ "--out", "/tmp/opencode/regions",
                    "产物目录（相对路径按工程根展开；跨臂共用同一份标签就放同一个目录）",
                    FlagKind::String },
                FlagSpec{ "--tag", "",
                    "产物名里的 <tag>；留空 = 取机位名（--pose-from 时取 manifest 上两级的目录名）",
                    FlagKind::String },
                FlagSpec{ "--passes", "2",
                    "同一位姿起**几次独立引擎进程**做确定性自证（第 1↔2 遍比 object_id 像素、"
                    "labels .bin 字节、非零标签像素数三样；不同就 rc=1）",
                    FlagKind::Number },
            },
            {
                "补的是哪一格：`region_metric.{h,cpp}` 能按掩膜量面内细节 / 低频斑驳 / 火点，但"
                "**不生产掩膜**——此前每批都要在 /tmp 里现写一份 Python 去圈「湿面那块」「门洞"
                "那块」。本命令把掩膜的生产收进仓库：objectID 附件 → glb 材质名 → 规则表 →"
                " CV_16UC1 标签图 + JSON 图例 + 彩色 PNG。",
                "分类**只按材质**：bistro_exterior.glb 的 132 条材质里湿/干本来就是不同的材质"
                "（`Pavement_Cobblestone_Wet_*` / `Pavement_Ground_Wet` vs 其余 `Pavement_*`），"
                "所以不需要读 roughness。规则表顺序承重 = 优先级，第一条命中即定类（wet 必须排在"
                " `Pavement_` 之前）；`match` 是大小写敏感的**子串**集合，刻意不给正则——正则会把"
                "「规则漏了这条材质」与「正则写错了」混成同一种读法。",
                "不命中任何规则的材质自动进 `other`（图例里带 `*` 的正式一行，不是「剩下不管」），"
                "并且每次都要打「other 里像素最多的 10 个材质」+ glb 里没规则收留的材质条数——"
                "那就是这张规则表的缺口清单。",
                "帧号口径：采集落在 `kBurstAnchorBase + 64` 这个**跨进程确定的绝对帧号**上"
                "（`shotBurstAt` 三闸门），而不是 manifest 里的 frame——后者是那一跑的落帧，"
                "直接拿它当锚在别的机器上可能「锚已过」当场抛。manifest 的 frame 只回显与进 JSON"
                " 做溯源。「帧号对 object_id 不承重」不靠说法：交付 `aa = \"off\"` ⟹ object_id "
                "没有时间输入，而这条由「两遍独立进程逐字节相同」自证。",
                "结构线（**不是**画质阈值，只判这张表能不能读）：图例像素合计 = 标签非零像素 ="
                " objectID 像素，且 id 越界 = 0。越界非零 ⟹ objectID 序与 glb 摊平序不一致 ⟹"
                " 材质名整片不可信（`material_attribution.h` 同一条警报），此时表照打但 rc≠0。",
                "机位对账：`POST /camera` 写完后**读回**引擎侧的 position/target 与请求比"
                "（容差 1e-4 m）。理由同 `rtgi-dolly`：交付 camera.lua 自己写着「target 仅"
                " trackball 消费」，fps 模式下 lua 那份只钉住位置、朝向仍是出厂默认——不读回就会"
                " 拿一幅错取景的图出一张看起来正常的区域表。",
                "退出码：2 = 用法（--pose-from 与 --camera 没二选一）；3 = 读不到 manifest / 缺"
                " camera 块 / 规则表不合法 / 引擎侧失败；1 = 确定性或结构线不成立。",
            },
            false,
            "",
        },
    };
}

}  // namespace RGL::imgqa
