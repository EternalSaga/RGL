/**
 * asset_cache —— **资产衍生产物**（纹理解码 RGBA8 / 环境重投影 SH9+RGBA16F）的**磁盘缓存**
 * （P2a 第一层 + P2b 环境层，**纯 CPU、零设备** ⟹ kdxbase）。
 *
 * ## 这条缝是什么（为什么单开一个模块，而不是塞进 texture_pool）
 *
 * 启动期 405 张图片解码 + 环境 HDR 重投影共占 bistro 启动的大头（`docs/测试时间成本.md` §2.1 记的
 * 6.12 s 是解码 + 上传合计，`env hdr:` 行另记 2.06 s 的重投影 + SH）。同一场景的源文件字节在两次
 * 启动之间**逐字节相同**，而解码（PNG/JPEG → RGBA8）与重投影（等距柱状 → 6 面 RGBA16F + SH9）
 * 都是纯函数（同一份字节 → 同一份产物）⟹ 产物天然可缓存。本模块只管一件事：
 * **「一段源文件字节 ↔ 一份衍生产物」在磁盘上的存取与自校验**。
 *
 * 两类载荷（纹理解码 / 环境重投影）共用同一族磁盘容器原语（小端字段 + FNV 校验和 + 原子
 * tmp+rename + 写失败抑制，住 `asset_cache:disk` 分区），各自只持有自己的头部布局与校验判据。
 * 失效形态与 `texture_pool`（解码/校验/调用序契约/去重）、`texture_upload`（GPU 侧）都不重叠：
 *   · 本模块坏 = **读到不该读的字节 / 该出声没出声**（缓存键碰撞、文件截断、版本不符被静默
 *     当成命中 ⟹ 画面用错纹理而无人报错，正是本项目最贵的"看起来已完工"那类）；
 *   · `texture_pool` 坏 = 解码/上传调用序错；`texture_upload` 坏 = 分配/barrier/提交。
 * 判据也各在一处：本层的判据是「坏文件必须被拒且可归因」，不碰 GPU、毫秒级可测。
 *
 * ## 缓存的是**原始产物**，不是诊断后的图（这条决定了诊断门不用绕开缓存）
 *
 * `diagnostics.lua` 的 `texture_force_size` / `texture_force_white` / `texture_force_unorm`
 * 三枚门改的是**解码之后**的图（前两枚改像素）或**上传时**的格式（第三枚），且只作用于
 * `loadEmbedded`。本模块的入口收的是纯函数产物、出口给的也是它，诊断门在缓存**之后**照旧生效 ⟹
 * 诊断图既进不了缓存（写盘发生在改像素之前），也不会从缓存里读出诊断图（缓存里从来没有）。
 * 所以「诊断门开着时整条绕开缓存」那条原方案要求（`docs/测试时间成本.md` §4 P2）在本层
 * **不需要**——绕开反而会让诊断跑变成全量重解码，测一次诊断门要 6 s。env 路（`loadEnvCubeMapHdr`）
 * 没有任何诊断门改它的输入输出，同一原则直接沿用。
 *
 * ## 键 = 源文件字节的内容哈希（不是路径 / mtime）
 *
 * 路径做键 ⟹ 换机器 / 换目录 / 重新 checkout 全部失效，而 mtime 连"内容没变"都不保证。
 * 内容哈希的代价是每次启动都要把源字节过一遍（bistro 405 张 = 295 MB，env 源 23.7 MB），所以
 * 哈希**按 8 字节字取模乘混合**（见 `assetCacheKey` 注释），实测 294.8 MB = **30.5 ms**；逐字节
 * FNV-1a 要 250 ms，
 * 而 SHA256 更贵（`meshlet_asset.cppm` 裁决 1 为 481 MB 重算 SHA1 ≈ 1 s 已经否过一次）。
 *
 * ## 纹理缓存格式（小端、宿主 ABI 无关，固定 64 字节头 + 行紧凑 RGBA8）
 *
 * ```
 *  0  char[8]  magic        = "KDXTEX01"
 *  8  uint32   formatVersion = 1
 * 12  uint32   width
 * 16  uint32   height
 * 20  uint32   bytesPerPixel = 4
 * 24  uint64   srcSize       // 键的另一半：源图片字节数
 * 32  uint64   srcHash       // 键的另一半：内容哈希（文件自证身份，改名/拷错文件当场暴露）
 * 40  uint64   pixelBytes    // == width*height*4
 * 48  uint64   payloadHash   // payload 的 FNV（v1 里是 reserved）——见下"挡得住什么"
 * 56  uint64   reserved = 0
 * 64  payload（width×height×4，行序 top-down，与 DecodedImage::rgba 同布局）
 * ```
 *
 * 头布局惯例照 `raw_image.cppm`（同一族磁盘容器，逐字段校验、不信任磁盘内容）。加字段只能往
 * `reserved` 里长，不能挪已有偏移——挪了旧文件全部作废（作废本身没事，但要确保是"被头部版本
 * 核对拒掉并出声"，而不是"静默读成另一种解释"）。
 *
 * **挡住"碰撞 / 截断 / 版本不符"的是头部这几个字段，不是文件名**：命中路径上必须先拿到键
 * 才能找到文件，而那时 w/h 还没解出来 ⟹ 文件名里放不进 `<w>x<h>`（原方案 §4 P2 建议的
 * `<hash16>-<w>x<h>-v1.rgba` 在"读盘替代解码"这个用法下结构性不可用：尺寸是解码的**产物**，
 * 而缓存的存在理由就是不解码）。文件名因此是
 * `.cache/textures/<hash16>-<源字节数>-v1.rgba`——源长度是命中路径上唯一已知的第二维度，
 * 放进名字让"两个不同图撞了同一个 64 位哈希"必须再撞上同长度才可能读错图。
 * ⚠ 名字末尾那个 `v1` 是**路径布局版本**，与头部 `formatVersion`（现为 2）刻意不同步：抬它
 * = 旧文件根本找不到 = 走"没有文件"的静默早退，"旧格式被拒并出声"这条迁移判据就永远不响。
 *
 * ## 环境缓存格式（P2b；64 字节头 + SH9 + 6 面 RGBA16F）
 *
 * 跳过的正是 `loadEnvCubeMapHdr` 里最贵的三步（HDR 解码 / SH9 投影 / 6 面 CPU 重投影）；
 * `uploadCubeMap16F`（mip 链 / 金丝雀 / 入库）照旧每次跑，**不在缓存射程内也不该在**——那是设备侧。
 *
 * ```
 *  0  char[8]  magic        = "KDXENV01"
 *  8  uint32   formatVersion = 1
 * 12  uint32   faceSize      // 键的一部分：重投影面边长（同 HDR 不同 faceSize = 不同条目）
 * 16  uint32   reprojectVersion // == kEnvReprojectVersion：重投影/钳位/SH 数学的版本
 * 20  uint32   bytesPerTexel = 8（RGBA16F）
 * 24  uint64   srcSize       // HDR 文件字节数
 * 32  uint64   srcHash       // HDR 文件字节的内容哈希（与纹理键同一个 assetCacheKey 口径）
 * 40  uint64   payloadBytes  // == 144 + 6×faceSize²×8（头部自洽核对）
 * 48  uint64   payloadHash   // 整个 payload（SH9 + 6 面）的 FNV，口径同纹理 payloadHash
 * 56  uint32   srcWidth      // 源图宽——只为还原 `env hdr:` 日志行的 "({})"，命中时不 decode 也有的读
 * 60  uint32   reserved = 0
 * 64  payload：SH9（9 × vec4 × 4 float，逐 float 小端，144 B）+ 6 面 × faceSize²×8 B
 *             （面序 = Vulkan 层序 0..5，即 loadEnvCubeMapHdr 里 faces[face] 的原始字节）
 * ```
 *
 * 文件名 `.cache/env/<hash16>-<srcSize>-<faceSize>-v<重投影版本>.rgba16f`。与纹理侧不同，
 * 这里的 `v1` **就是** `kEnvReprojectVersion`（任务书口径：键含重版本号）——抬它旧文件找不到、
 * 走静默未命中重建，这是**正确**行为：数学变了旧产物只是**过期**，不是**坏**，不需要"被拒并出声"
 * 那条迁移判据（那条判据归 `formatVersion` 管：载荷字节布局改了抬它，旧文件会被头部核对拒掉并
 * warn，与纹理侧同一纪律）。
 *
 * ## 头部挡得住什么、挡不住什么（🔴 明写，别把"有校验"读成"校验完备"）
 *
 * | 失效 | 挡得住？ | 靠哪个字段 / 实测 |
 * |---|---|---|
 * | 文件截断 / 写一半 | ✅ | 文件长度 vs `pixelBytes`（实测：截到 1.5 MB → warn + 删除 + 重建 + 锚不变）|
 * | 版本不符（换了载荷布局没清目录）| ✅ | `formatVersion`（v1→v2 实测：199 个旧文件全部报「版本 v1 ≠ v2 —— 已删除并重建」，汇总行 `损坏 199`，锚不变）|
 * | 文件被改名 / 拷错 / 64 位哈希碰撞 | ✅ | `srcHash` + `srcSize` 双字段与键逐位核对 |
 * | **payload 里翻一个字节，头部不动** | ✅（v2 起）| `payloadHash`（offset 48）——v1 挡不住，实测零 warn、汇总报"命中"、静默用错像素；v2 补上后同一条改动变成 warn + 删除 + 重建 |
 *
 * env 侧同一张表逐行成立（截断 = 文件长度 vs `payloadBytes`；身份 = `srcHash`+`srcSize`；
 * 像素被改 = `payloadHash`；另加两行：`faceSize` ≠ 键、`reprojectVersion` ≠ 常量）。
 *
 * ### 校验和的代价（实测，绑本机 bistro）
 *
 * `payloadHash` 与键**同一个 FNV 族、同一个按 8 字节字折叠的核心**（`fnvWords`），只是初始
 * 状态不同——两处若同种子，"某张图的 payload 恰好等于它自己的键"这类巧合就失去了区分力。
 *
 * | 量 | 读数 | 怎么来的 |
 * |---|---|---|
 * | 独立微基准 | 0.83 GB / **86 ms** | `/tmp/opencode/pchk.cpp`（199 个 4 MB 块各扫一次）|
 * | 引擎内「读盘」 | 0.09 s → **0.26 s**（+0.17 s） | 汇总行补校验前后对比 |
 * | 热启动总墙钟 | 6.8 s → **6.8 s**（中位，噪声内） | 各 3 次 |
 *
 * 🔴 **引擎内比微基准贵一倍，原因值得记**：一次启动扫的是 **1.7 GB**（405 次引用 × 4 MB）
 * 而不是 800 MB（199 个唯一文件）——同一份内容被多个 primitive 引用时，每次都重新读盘、
 * 重新扫校验和。要省这笔钱得在内存里留一份解码结果做进程内去重，而那是"拿 1.7 GB 常驻内存
 * 换 0.17 s"，本步不做（P2a 的口径是省解码，不是省内存）。
 *
 * 结论：校验和吃掉本刀省下的 5.7 s 里的 **0.17 s（3%）**，换来"盘上字节被改过一定出声"。
 * env 侧（201 MB 扫一次 ≈ 21 ms）同一结论成立；分块链式扫与整段扫**逐位同值**的成立条件
 * （每块长度是 8 的倍数）写在 `asset_cache_env.cppm` 头注释，改动前必读。
 *
 * ## 块压缩缓存格式（P2c；固定 128 字节头 + 全 mip 链 BC 块）

同一只箱子（`:disk`）装的**第三种**载荷。它跳过的不是解码，而是**编码**：UASTC→BC7 一张 1024²
≈ 45 ms、199 张 ≈ 9 s（`docs/测试时间成本.md` §4 P2c 的立项读数），而编码的输入是解码后的
RGBA8、输出是纯字节 ⟹ 与解码一样是源字节的纯函数，天然可缓存。**两层缓存在同一条路径上串联**：
本层未命中时先取 `:impl` 的解码产物再编码（顺序不可反——先解码缓存能省一次解码，先编码就得
无条件解码，任务书那条「不要把 BC 编码放在 P2a 解码缓存之前」就是这个意思）。

```
   0  char[8]  magic        = "KDXBCX01"
   8  uint32   formatVersion = 1
  12  uint32   width
  16  uint32   height
  20  uint32   levels
  24  uint32   format       // BcFormat（0=BC7 / 1=BC5）——键的另一半
  28  uint32   role         // TextureRole——键的另一半（进头部核对，不进文件名）
  32  uint32   encoderVersion // == kBcEncoderVersion：编码口径的版本
  36  uint32   bytesPerBlock = 16
  40  uint64   srcSize      // 键的另一半：源图片字节数
  48  uint64   srcHash      // 键的另一半：内容哈希
  56  uint64   payloadBytes // == 各级 blockBytes 之和（头部自洽核对，见下"挡得住什么"）
  64  uint64   payloadHash  // payload 的 FNV（口径同两类既有载荷的 payloadHash）
  72  uint64   alphaHistSum // alphaHist[256] 的求和 == width*height（**头部内部自洽**，见下）
  80  uint64   reserved = 0
  88  uint64   reserved = 0
  96  uint64   levelOffset[16]   // 每级在 payload 里的字节偏移（128 B，104…224）
 224  uint32   levelBlocks[16]   // 每级 block 数（64 B，224…288）
 288  uint32   reserved
 292  uint32   reserved
 296  uint32   alphaHist[256]    // 1024 B，296…1320
1320  uint64   reserved = 0
1328  payload（全 mip 链 BC 块，级间紧排；`levelOffset` 即 vkBufferImageCopy::bufferOffset）
```

**头是 1328 字节而不是 64**：`levelOffset[16] + levelBlocks[16] + alphaHist[256]` 共 1216 B 是
定长数组，塞不进 64 B 的旧头。这与「加字段只能往 reserved 里长」不冲突——那条约束管的是**同一
个 magic 版本内**不能挪偏移；本容器是**新 magic（`KDXBCX01`）+ 新目录（`.cache/bc/`）**，与两类
旧载荷互不相干，各按自己的布局从头开始。

`alphaHistSum` 是**头部内部**的自洽判据（不读 payload）：直方图是"源像素 alpha 的分布"，桶数
总和必须等于像素数。它挡的是"头被改过一半"（比如 alphaHist 全零但 sum 还在），而 `payloadHash`
挡的是 payload 被改。两者不重叠。

文件名 `.cache/bc/<hash16>-<srcSize>-<fmt>-<role>-v<编码版本>.bc`。🔴 **format 与 role 两维都
在名字里**：任务书原口径只放 format，实测不成立——同一张图被 baseColor 与 orm 共用时
(hash, srcSize, format) 三者全同（都是 BC7），只放 format ⟹ 两个条目抢同一个文件、每轮启动互相
顶替（首跑实测 6 对纹理各报一次「头部角色 0 ≠ 键角色 2」然后删+重建，缓存对它们**永久不命中**）。
头部的 role 逐值核对仍然保留（它把"静默读成另一种解释"变成出声，与名字里的区分度是两件事：
一个防顶替、一个防顶替**之后**还被读进来）。⚠ 末尾的 `v1` 是
`kBcEncoderVersion`（编码口径），与头部 `formatVersion`（载荷字节布局）语义不同、**刻意不同步**，
理由逐字同 env 那一节。

**失效表**（与两类既有载荷同一张表，多三行）：

| 失效 | 挡得住？ | 靠哪个字段 |
|---|---|---|
| 文件截断 / 写一半 | ✅ | 文件长度 vs `payloadBytes` |
| 载荷布局变了没清目录 | ✅ | `formatVersion` |
| 文件被改名 / 拷错 / 64 位哈希碰撞 | ✅ | `srcHash` + `srcSize` |
| payload 里翻一个字节 | ✅ | `payloadHash` |
| **同一张图按不同角色/格式编的产物互相顶替** | ✅ | `format` + `role` 与键逐位核对 |
| 编码口径变了（映射表 / 通道重排 / basisu 版本） | ✅ | `encoderVersion`（在文件名里 = 静默未命中重建） |
| 头部数组自相矛盾（alphaHist 被改一半） | ✅ | `alphaHistSum` vs `width*height` |

## 落盘位置与清理
 *
 * 相对 CWD（引擎契约 = `build/kdx/`）的 `.cache/textures/` 与 `.cache/env/`（两类载荷目录平级）。
 * 不放 `configs/`——那是受版本控制的配置目录，塞 GB 级二进制进去是另一类事故。本层**不做淘汰**：
 * 键是内容哈希，换场景只会新增条目、不会读到错的东西，而"删掉别人正在用的缓存"是更坏的默认。
 */
module;
#include <glm/glm.hpp>  // EnvCacheData::sh（std::array<glm::vec4, 9>，同 environment.cppm 的 GMF 先例）
export module asset_cache;

import kdxstd;
import image_codec;  // DecodedImage —— 纹理载荷类型**就是**解码产物，不另造第二个像素容器

namespace Knodax {

/** 缓存条目键（源文件字节的身份）。两个字段都参与磁盘头部自校验，缺一不可。 */
export struct AssetCacheKey {
	uint64_t hash = 0;     ///< 内容哈希（8 字节字混合，见 assetCacheKey）
	uint64_t srcSize = 0;  ///< 源文件字节数（同哈希不同长度 = 不同条目）
};

/**
 * 一次启动的缓存读数（汇总行 `纹理缓存:` 的数据源；**纹理与环境两类条目共用同一份计数**，
 * 任务书口径：env 的命中/未命中/写盘/读盘计进同一个计数器）。
 *
 * 刻意做成**函数内静态**（同 `diagnostics()` 的先例）而不是 namespace 作用域可变全局：
 * 后者会被 ECS 护栏 R-EC4 当成"拿全局变量携带状态"点名，而这里携带的是**进程内诊断计数**，
 * 不参与任何构成决策。
 */
export struct AssetCacheCounters {
	uint64_t hits = 0;      ///< 命中次数（含"本次启动内刚写过的条目再读一次"）
	uint64_t misses = 0;    ///< 未命中次数 = 下面两项之和（保持任务书那条汇总行的口径不变）
	uint64_t corrupt = 0;   ///< 其中"文件在但被拒"的次数（截断/版本/身份不符）——与"本来就没有"分开
	uint64_t writes = 0;    ///< 实际写盘成功次数
	double readSeconds = 0; ///< 命中读盘累计墙钟（秒）——不含哈希，哈希在解码前后都要付
};

/**
 * 本次启动的缓存计数（可写引用，只由本模块的 load/store 递增，汇总行读取）。
 * @return 进程内唯一计数对象
 */
export AssetCacheCounters& assetCacheCounters();

/**
 * 算源文件字节的内容键（**确定性**：同一份字节在任何机器/任何档编译下得到同一个值）。
 *
 * 口径：以 FNV-1a 的偏移基准与素数为种子，**每次吃 8 个字节**（不足 8 字节的尾巴按剩余
 * 字节数左移补入，长度不同不会并成同一个值），最后把 `size` 再混一次。
 * 为什么不是逐字节 FNV-1a：295 MB 源字节要 250 ms（本机 -O2 实测），按字是 30.5 ms，
 * 而这条路径每次启动都要走（命中也要——不哈希就找不到键）。
 * 为什么不是 SHA256：`meshlet_asset.cppm` 裁决 1 已为 481 MB 重算 SHA1 否过一次（≈1 s），
 * 而这里要的只是"两串字节不同"的**可辨性**，不是抗对抗性碰撞。
 *
 * ⚠ **碰撞面明写**：64 位哈希 + 405 条目，随机碰撞概率 ≈ 4e-15；且碰撞要真的读出错图，
 * 还得同时撞上**相同的 srcSize**（头部逐字段核对，见 assetCacheLoad）。缓存目录里攒到
 * 十万级条目后这一项要重新算。
 *
 * @param data 源文件字节（PNG/JPEG 压缩流或 .hdr 原始字节，不是解码后的像素）
 * @param size 字节数
 * @return 内容键（hash + size）
 */
export [[nodiscard]] AssetCacheKey assetCacheKey(const uint8_t* data, size_t size);

/**
 * 键 → 缓存文件的**相对路径**（纯字符串运算：不建目录、不碰磁盘）。
 *
 * 为什么要出口：判据与运维都要能**定位到文件本身**（截断它、改头部、删掉它）。测试若自己
 * 拼一遍文件名，就是给命名规则开了第二份副本——而本项目对"两份会漂的副本"的账已经付过太多次。
 *
 * 名字里放的是**源字节数**而不是 w×h：命中路径要先拿到键才能找到文件，而那时 w/h 还没解出来
 * （解出来了就不需要缓存了）。逐条理由 → 本模块文件头。
 *
 * @param key 内容键
 * @return 形如 `.cache/textures/0e36729e812f0d90-253220-v1.rgba`
 */
export std::string assetCachePath(const AssetCacheKey& key);

/**
 * 读一个纹理缓存条目。
 *
 * 三种出口，**互不混淆**（把"没有"和"坏了"混成一种，就永远看不出缓存是不是在静默失效）：
 *   1. 文件不存在 → `nullopt`，计一次未命中，**不出声**（首次运行/换场景的正常形态）；
 *   2. 文件存在但被拒（magic / 版本 / 长度 / 头部自洽 / 键身份 / **payload 校验和** 任一不符）
 *      → **warn 一条**（点名纹理名与文件路径 + 具体哪条判据没过）+ **删除该文件** + 计一次
 *      未命中**且计一次 `corrupt`** → 调用方随后重建；
 *   3. 文件存在且全部校验通过 → 解码结果，计一次命中并累计读盘墙钟。
 *
 * 第 2 支的 `corrupt` 计数是"未命中"的细分：删掉上面第 1 支的早退、让未命中也去读盘，
 * 除了多一句 warn 之外没有任何可断言的状态变化（首轮变异验红实测读的就是 GREEN），
 * 这条计数就是让那个变异能现形的唯一观测点。
 *
 * 🔴 绝不"部分接受"：宁可重解一遍，也不返回半截像素（`docs/测试时间成本.md` §5：静默读到
 * 旧缓存 = 假绿）。
 *
 * @param key 内容键（同时是头部自校验的期望值）
 * @param name 纹理名（仅 warn 日志用）
 * @return 命中 → RGBA8 解码结果；未命中 / 已拒并删除 → `nullopt`
 */
export [[nodiscard]] std::optional<DecodedImage> assetCacheLoad(const AssetCacheKey& key,
	std::string_view name);

/**
 * 写一个纹理缓存条目（**原子**：写同目录临时文件 → `rename` 覆盖）。
 *
 * 失败口径 = **warn 一条、不阻断启动**（缓存是加速器不是正确性依赖：写不进去的代价是下次
 * 重解码，而"因为缓存写不下去而让引擎起不来"是把优化做成了新的故障点）。
 * 两个进程同时启动也安全：临时文件名带进程号，`rename` 到同一路径是覆盖式原子替换，
 * 读者要么看到旧完整文件、要么看到新完整文件，不会看到半截。
 *
 * 同一次启动内同一键重复调用不会重复写盘（文件已在 ⟹ 第二次走命中路径）。
 *
 * @param key 内容键（写进头部供后续自校验）
 * @param image 解码结果（width/height/rgba 三者必须自洽，不自洽直接拒写并 warn）
 * @param name 纹理名（仅 warn 日志用）
 */
export void assetCacheStore(const AssetCacheKey& key, const DecodedImage& image,
	std::string_view name);

// ————————————————————————————————————————————————————————————————
// 块压缩缓存（P2c）：格式、键口径、与纹理解码缓存的语义差异 → 本文件头 BC 一节 + asset_cache_bc.cppm
// ————————————————————————————————————————————————————————————————

/**
 * BC 编码产物的版本。**改 `texture_compress` 的编码口径（角色→格式映射、UASTC 质量档、
 * BC5 通道重排、basisu 版本）就抬它**，载荷字节布局本身变了则抬 `kFormatVersion`。
 *
 * 抬它 = 旧文件**找不到**（版本号在文件名里）⟹ 静默未命中重建。与 env 的 `kEnvReprojectVersion`
 * 同一条语义：产物只是**过期**，不是**坏**（口径 → 本文件 env 一节）。
 */
export inline constexpr uint32_t kBcEncoderVersion = 1;

/**
 * BC 缓存条目键 = **源图片字节的身份** + 目标格式 + 语义角色。
 *
 * 为什么键里要带 format 与 role：同一份源字节按不同角色编出来是**不同的产物**（baseColor 走
 * BC7 sRGB、normal 走 BC5、orm 走 BC7 UNORM），而文件名里的 `<hash16>-<srcSize>` 两半完全相同。
 * 少了这两维，同一张图被两个语义槽共用时后写的那份会**覆盖**前一份，下次启动读到的就是错格式
 * ——画面表现为法线变颜色或反之，且没有任何一条日志会说这件事。
 */
export struct BcCacheKey {
	AssetCacheKey src;      ///< 源图片字节的内容键（与解码缓存**同一个** assetCacheKey 口径）
	uint32_t format = 0;    ///< BcFormat（0=BC7 / 1=BC5）
	uint32_t role = 0;      ///< TextureRole（进头部核对，不进文件名——文件名有 format 已够区分）
};

/**
 * 一个 BC 缓存条目的**载荷描述**（不含 BC 字节本体，字节在 `BcImage::blocks` 里）。
 * `alphaHist` 只对 baseColor 有意义，但**统一存**（1 KB）省一条"这个条目有没有直方图"的分支
 * ——与 `TextureAsset::alphaHistValid` 的区别是：这里存的是"编码那一刻源像素的分布"，
 * 而 valid 位判的是"这次上传要不要它"。
 */
export struct BcCacheInfo {
	uint32_t width = 0;
	uint32_t height = 0;
	uint32_t levels = 0;
	uint32_t format = 0;
	uint32_t role = 0;
	std::array<uint64_t, 16> levelOffset{};
	std::array<uint32_t, 16> levelBlocks{};
	std::array<uint32_t, 256> alphaHist{};  ///< 源像素 alpha 的 256 桶分布（M1b 对拍）
};

/** 读一个 BC 缓存条目的产物（描述 + 全 mip 链字节）。 */
export struct BcCacheEntry {
	BcCacheInfo info;
	std::vector<uint8_t> blocks;  ///< 全 mip 链（连续，`info.levelOffset` 指向其内部）
};

/**
 * 算 BC 缓存键（源字节 + 格式 + 角色）。哈希口径 = `assetCacheKey`，第三份复用同一实现。
 * @param data 源图片字节（PNG/JPEG 压缩流，**不是**解码后的像素）
 * @param size 字节数
 * @param format BcFormat
 * @param role TextureRole
 * @return BC 缓存键
 */
export [[nodiscard]] BcCacheKey bcCacheKey(const uint8_t* data, size_t size, uint32_t format,
	uint32_t role);

/**
 * 键 → BC 缓存文件的**相对路径**（纯字符串运算；判据与运维要能定位到文件本身）。
 * @param key BC 缓存键
 * @return 形如 `.cache/bc/0e36729e812f0d90-253220-0-2-v1.bc`
 */
export std::string bcCachePath(const BcCacheKey& key);

/**
 * 读一个 BC 缓存条目。三种出口与 `assetCacheLoad` 逐条同构（无文件 = 静默未命中；被拒 =
 * warn + 删除 + `corrupt`；全过 = 命中），判据多三条：`format`/`role` ≠ 键、`encoderVersion`
 * ≠ 常量。计数走**独立**的 `bcCacheCounters`（口径 → 本文件头 BC 一节）。
 * @param key BC 缓存键（同时是头部自校验的期望值）
 * @param name 纹理名（仅 warn 日志用）
 * @return 命中 → 描述 + 全 mip 链；未命中 / 已拒并删除 → `nullopt`
 */
export [[nodiscard]] std::optional<BcCacheEntry> bcCacheLoad(const BcCacheKey& key,
	std::string_view name);

/**
 * 写一个 BC 缓存条目（**原子** tmp+rename，同两类既有载荷；失败只 warn 不阻断）。
 * 🔴 只在**编码成功之后**调：编码失败的东西不落盘（否则一次坏编码会被缓存成永久错误产物，
 * 而它的症状是"画面糊"而不是"报错"，是最难归因的一类）。
 * @param key BC 缓存键
 * @param info 载荷描述（w/h/levels/format/role/levelOffset/levelBlocks/alphaHist）
 * @param blocks 全 mip 链字节
 * @param name 纹理名（仅 warn 日志用）
 */
export void bcCacheStore(const BcCacheKey& key, const BcCacheInfo& info,
	const std::vector<uint8_t>& blocks, std::string_view name);

/**
 * 一次启动的 **BC 缓存**读数。
 *
 * 🔴 与 `AssetCacheCounters` 分开是刻意的：那条 `纹理缓存:` 汇总行判的是"省了几次解码"，
 * 本条判的是"省了几次 BC 编码"。合成一个数，冷/热跑的两笔账就都读不出来了。
 */
export struct BcCacheCounters {
	uint64_t hits = 0;
	uint64_t misses = 0;
	uint64_t corrupt = 0;
	uint64_t writes = 0;
	double readSeconds = 0;
};

/** 本次启动的 BC 缓存计数（可写引用，只由本模块的 bc load/store 递增）。 */
export BcCacheCounters& bcCacheCounters();

// ————————————————————————————————————————————————————————————————
// 环境重投影缓存（P2b）：格式、键口径、与纹理侧的语义差异 → 本文件头 + asset_cache_env.cppm
// ————————————————————————————————————————————————————————————————

/**
 * 重投影数学的版本号。**改 `sampleEquirect` / 超亮钳位 / SH 投影任何一处数学就抬它**。
 *
 * 抬它 = 旧缓存文件**找不到**（版本号在文件名里）⟹ 静默未命中重建——这是正确行为：数学变了
 * 旧产物只是过期，不是坏，不需要"被拒并出声"（那条迁移判据归头部 `formatVersion` 管，
 * 与纹理侧同一纪律；两个版本号语义不同 → 本文件头）。
 */
export inline constexpr uint32_t kEnvReprojectVersion = 1;

/** 环境缓存条目键：HDR 文件字节的身份 + 重投影面边长（重投影版本是常量，进文件名与头部核对）。 */
export struct EnvCacheKey {
	AssetCacheKey src;    ///< HDR 文件字节的内容键（复用 assetCacheKey，同一族哈希不另造）
	uint32_t faceSize = 0; ///< 重投影面边长（同一份 HDR 的 512² 与 2048² 是两个条目）
};

/**
 * 环境重投影产物（缓存的载荷）：SH9 + 6 面 RGBA16F 原始字节 + 日志要用的源图宽。
 * `faces` 是 6 面按 Vulkan 层序 0..5 的拼接（每面 faceSize²×8 B），`facePointers()` 直接喂
 * `uploadCubeMap16F`——命中路径上除上传外不做任何像素处理。
 */
export struct EnvCacheData {
	uint32_t faceSize = 0;            ///< 面边长（load 时已核对等于键里的 faceSize）
	uint32_t srcWidth = 0;            ///< 源 HDR 图宽（仅 `env hdr:` 日志行的 "({})" 用）
	std::array<glm::vec4, 9> sh{};    ///< 辐照度 SH9（与 projectRadianceSH9 产物逐位同）
	std::vector<uint8_t> faces;       ///< 6 × faceSize²×8 B（RGBA16F，Vulkan 层序 0..5 拼接）

	/** 6 个面的起始指针（Vulkan 层序），`uploadCubeMap16F` 直接吃；faces 不足时是越界指针（调用方只准对 load 成功的对象调）。 */
	[[nodiscard]] std::array<const uint8_t*, 6> facePointers() const {
		const size_t per = static_cast<size_t>(faceSize) * faceSize * 8;
		std::array<const uint8_t*, 6> p{};
		for (uint32_t f = 0; f < 6; ++f)
			p[f] = faces.data() + f * per;
		return p;
	}
};

/**
 * 算环境缓存键（HDR 文件字节 + 面边长）。哈希口径 = `assetCacheKey`，与纹理共用一份实现。
 * @param data HDR 文件原始字节（不是 decodeHdr 产物）
 * @param size 字节数
 * @param faceSize 重投影面边长
 * @return 环境缓存键
 */
export [[nodiscard]] EnvCacheKey envCacheKey(const uint8_t* data, size_t size, uint32_t faceSize);

/**
 * 读 HDR 文件并算键（命中路径的入口；文件读不了 → `nullopt`，调用方走**无缓存**的原流程，
 * 真错误由 `decodeHdr` 报——缓存是加速器不是依赖，不在这里替它出声）。
 * @param path .hdr 文件路径（CWD 相对，同 decodeHdr 口径）
 * @param faceSize 重投影面边长
 * @return 键；读不了 → nullopt
 */
export [[nodiscard]] std::optional<EnvCacheKey> envCacheKeyFromFile(const std::string& path,
	uint32_t faceSize);

/**
 * 键 → 环境缓存文件的**相对路径**（纯字符串运算；判据与运维要能定位到文件本身）。
 * @param key 环境缓存键
 * @return 形如 `.cache/env/0e36729e812f0d90-23695717-2048-v1.rgba16f`
 */
export std::string envCachePath(const EnvCacheKey& key);

/**
 * 读一个环境缓存条目。三种出口与纹理侧 `assetCacheLoad` 逐条同构（无文件 = 静默未命中；
 * 被拒 = warn + 删除 + `corrupt`；全过 = 命中计 `hits`/`readSeconds`），判据多两条：
 * `faceSize` ≠ 键、`reprojectVersion` ≠ 常量。
 * @param key 环境缓存键（同时是头部自校验的期望值）
 * @param name 环境名（仅 warn 日志用）
 * @return 命中 → SH9 + 6 面；未命中 / 已拒并删除 → `nullopt`
 */
export [[nodiscard]] std::optional<EnvCacheData> envCacheLoad(const EnvCacheKey& key,
	std::string_view name);

/**
 * 写一个环境缓存条目（**原子** tmp+rename，同纹理侧；失败只 warn 不阻断，写失败抑制计数共用）。
 * 调用时机 = `uploadCubeMap16F` **成功之后**（上传失败不写盘：没验证过的产物不落盘，
 * 且那条启动本来就会抛）。
 * @param key 环境缓存键
 * @param sh SH9（projectRadianceSH9 产物，逐 float 小端写）
 * @param faces 6 面 RGBA16F 原始字节（Vulkan 层序，每面 faceSize²×8 B；任一空指针 → 拒写并 warn）
 * @param srcWidth 源 HDR 图宽（仅供命中路径还原日志行）
 * @param name 环境名（仅 warn 日志用）
 */
export void envCacheStore(const EnvCacheKey& key, const std::array<glm::vec4, 9>& sh,
	const std::array<const uint8_t*, 6>& faces, uint32_t srcWidth, std::string_view name);

/**
 * 打**一条**启动汇总（照 `textures: 407 资产` 那行的风格）：
 * `纹理缓存: 命中 X / 未命中 Y / 写盘 Z / 读盘 S s`，随后把计数清零。
 *
 * 纹理段（全部图片上传完）与环境段（env 装载完）各调一次——本函数是**汇总出口**，
 * 不是"进程内只准打一次"的门；env 的读数计进同一个计数器（任务书口径），所以环境段那条
 * 汇总行读到的就是 env 自己那一段（纹理段那条已清零）。
 * 计数为 0（该段一个条目都没走缓存路径）时**不出声**。
 * `corrupt > 0` 时追加一段 `/ 损坏 N`：正常启动恒为 0，所以任务书那四段的形状不变，
 * 而一旦不是 0，这条就是现场信息（"未命中"里有多少是坏文件被拒，靠它区分）。
 */
export void logAssetCacheSummary();

}  // namespace Knodax
