module;
// 本模块无 GMF 头：Vulkan 类型全部经 `import rlvk;` 来（AGENTS §代码规范「rlstd / rlvk 优先」），
// 一个 #include 都不需要。
export module rtgi_nrd;

/**
 * rtgi_nrd —— **RELAX-like 去噪尾**的三条 compute pass 节点体（门 `rtgi.nrd_shape`，rlframe）。
 *
 * ## 这一刀回答的问题换过了
 *
 * 第一刀只回答「把三轮 à-trous 的输入/输出各换成一张 NRD 形状的图，画面会不会变」，答案是
 * 「不变」，判据 = **不接滤波时逐位不变**。第二刀接进 `rtgi_nrd_temporal` 之后，那条锚**作废**：
 * temporal 有跨帧状态，门开的画面与门关不再逐位相同（同一份场景跑两遍只有在历史也逐位相同时
 * 才逐位相同）。今天的判据分成三条，各自住在各自的类注释里：
 *  ① `RtgiNrdPack` 的 radiance 那一格**仍**逐字节等于 `rtgi_fixed.rgb`（另三张 guides 是新数据，
 *     判据是「每个 texel 必写 + 通道语义与 shader 文件头那张表一致」）；
 *  ② `RtgiNrdTemporal` 的判据是**统计读数**（时域方差 / 边缘保持 / 拖影长度），不是逐位锚；
 *  ③ `RtgiNrdUnpack` 仍是**恒等**拷贝（四格全带），那条锚在它这一端还成立。
 *
 * 🔴 **恒等形状 ≠ NRD 的 ABI**。仓内没有 NRD SDK，本模块也不引入。pack 写进 radiance `.w` 的
 * `0.5` 是**假 hitDist**、guides0 `.z` 的 `1.0` 是**假 confidence**、motion `.z` 的 `0` 是
 * **假 mvZ**（`.xy` 自第四刀起是 `velocity.frag` 的真 MV，但只含相机运动 + 场景自旋，
 * 没有逐物体运动）；temporal 侧还缺真 confidence、上一帧法向、邻域 clamp
 * （逐像素历史帧数于第六刀接上，当时**只改爬坡、不改稳态**；M2 把它换成线性累积 `alpha=1/A`
 *   并把帽子放到 32 帧 ⟹ **稳态已改**；M2b（2026-11-16）实测把帽子收回 **12**（滞后与细节都
 *   付太多、噪声余量没用完），见
 *   `rtgi_nrd_temporal.comp.slang` 文件头「M2」那节。下面那句"静态读数不变"只对第六刀成立，
 * 判据与"为什么取 10"写在 `rtgi_nrd_temporal.comp.slang` 文件头）。NRD 真实 ABI 差的三件事
 * （R10G10B10A2 法向打包、YCoCg radiance、
 * `NRD_MaterialFactors` 的 demodulation）逐条写在 `shaders/rtgi_nrd_shape.slang` 的文件头。
 * 别据本模块的三张图给「已支持 NRD」下结论。
 *
 * ## 为什么这是一条缝（拆的判据 = 职责边界，不是文件余量）
 *
 * 三条独立的边界叠在这里：
 *  ① **图 vs 节点体**：与 `rtgi_realtime` / `rtgi_restir` 同一条（图管位置/附件/布局/校验，
 *     模块管绑 shader object + 填 push + 发 dispatch）。先例逐字在那两个字模块文件头。
 *  ② **门 vs 门**：本模块的三个类**只在 `rtgi.nrd_shape` 开时存在**，而 `rtgi_realtime` 那份
 *     文件头承载的是「实时链 trace/temporal/history_fix/atrous/upsample 的借槽纪律 + 必须先于
 *     `RtgiBake` 析构」这条契约。本模块**不引用烘焙**（不碰 TLAS / 颜色表 / 天空表），那条红线
 *     在这里根本不存在——把它抄进同一份文件头 = 让一条不适用的红线去解释三个新类。
 *  ③ **失效形态不同轴**：`rtgi_realtime` 那五个类的失效形态是「滤波核/方差/坐标映射/历史判据
 *     错」（画面糊、噪、拖影、平移半像素）；本模块三个类的失效形态是「**接错图**」（描述符指 A
 *     而图边指 B，画面照动、compile 照过、VVL 照静默）与「**历史闭环断了**」（换代帧把上一帧
 *     的垃圾混进来）。第二类今天**看起来**与 `rtgi_realtime` 同轴，但它在这里是全新的：本模块
 *     是实时链之外**第一条自己持有 history 附件的尾**，换代判据只有一份 generation 可读
 *     （`RtgiRestirTemporal` 有六份），排查路径不重合。
 * ⚠ 触发拆分的实测读数：`rtgi_realtime_impl.cppm` 拆前 **449/500** 代码行，两条节点体
 *    （构造 + record）约 80 行，混住即超线。上限不是要绕的，是要找缝的（先例 =
 *    `rtgi_restir.cppm` 那次按「臂」拆，判据写在它的文件头 ②）。
 *
 * ## 资源全部是**借来的槽号**，本模块零自有 GPU 资源
 *
 * 与 `rtgi_realtime` 同一条纪律：所有槽全部来自 `RenderTargetCache` 的按名 ensure
 * （`ensureRtgiFixedSlot` / `ensureRtgiDiffuseSlot` 取**采样**槽，
 * `ensureRtgiAtrousSlot(..., kRtgiNrd*Name)` 取**存储**槽，`ensureRtgiHistoryTarget` 取历史），
 * 规格唯一落点在 `render_graph:rtslot`——与执行器逐帧 `ensureOffscreenAttachments` 装配的那份
 * 同源，两份规格只要项数或顺序不同，`checkSpec` 的项数对账就当场报漂移（那是**要的**响亮失败）。
 * ⟹ 三个类的析构各只毁一枚 shader object；无「先于烘焙析构」红线（不引用 `RtgiBake`）。
 *
 * ## 门关 = 构造首行早退
 *
 * `enabled = false`（出厂默认）时三个构造函数**一个 Vulkan 调用都不发**：不 ensure RT、不领槽、
 * 不建 shader object、不打日志。而门关时图里也没有这三条 pass（`:decorate_rtgi_nrd` 按
 * `restir && nrdShape` 插）⟹ 出厂四枚截图锚逐位不变是**构造性**的，不是"建了但旁路"。
 */

import rlstd;
import rlvk;
import vk_device;            // DeviceContext（raii device）
import vk_resources;         // Resources（descriptor heap 尺寸 + compute 访问日志）
import scene_data;           // SceneDataService：pack 吃 headerSlot（scene.slang 的 binding 22），
                             // temporal 吃 CPU 侧的 nrdCamera().historyValid（相机跳切判据）
import render_target_cache;  // RenderTargetCache（各枚槽的 ensure 入口 + record 期读 generation）
import render_graph;         // kRtgiNrd* / kRtgiFixedName / kRtgiDiffuseName + resolvedRtExtent
import compute_registry;     // ComputePassBody（本模块三个类实现的接口）
import runtime_config;       // RtgiDenoiseTuning（`rtgi.denoise` 九枚可热载调参的载体：本类的
                             // push 那三枚数值**只从它取**，不在本层留第二份默认值）

namespace RGL {

/**
 * `rtgi_nrd_pack` 的节点体：把半分辨率入射 L + 四张全分辨率输入（depth / normal / metalrough /
 * velocity）打成**四张半分辨率图**
 * （radiance / guides0 / guides1 / motion），四张的唯一读者 = `rtgi_nrd_temporal`。
 *
 * 本类的正确性判据（第一刀那条「输出与输入逐位同」只覆盖 radiance 一张，第二刀起另三张有自己的
 * 判据）：① radiance 的 `.rgb` 逐字节等于 `rtgi_fixed.rgb`；② 四个 texel 网格**每个 texel 必写**
 * （含天空/无效分支）——storage image 不逐帧清，未写的那格会被 temporal 当成「上一帧的某个值」
 * 读进来；③ 通道语义与 `rtgi_nrd_pack.comp.slang` 文件头那张真/假表逐格一致。
 *
 * 🔴 本类**没有跨帧状态**：不领 hist 槽、不读 generation、不管 commit blit。四张输出全是
 * 同帧输入的确定性函数（`rtgi_nrd_pack.comp.slang` 文件头「确定性」那节）。
 */
export class RtgiNrdPack final : public ComputePassBody {
public:
	/**
	 * @param device         设备层（raii device）
	 * @param resources      资源层（descriptor heap 尺寸 + compute 访问日志）
	 * @param rtCache        RT 缓存（`rtgi_fixed` 采样槽 + 四张输出的 ensure/存储槽）
	 * @param sceneData      scene data 服务（binding 22 头区：`worldFromDepth` 吃它的 skyInvVP）
	 * @param depthSlot      主深度图的 **SAMPLED_IMAGE** 堆槽（与 trace / à-trous 同一份）
	 * @param normalSlot     `gbuffer_normal` 的 SAMPLED_IMAGE 堆槽（oct 法向，guides1 的来源）
	 * @param metalroughSlot `gbuffer_metalrough` 的 SAMPLED_IMAGE 堆槽（`.g` = 线性 roughness）
	 * @param velocitySlot   `velocity` 的 SAMPLED_IMAGE 堆槽（`.xy` = prev−cur 像素、`.z` = 有效位）。
	 *                       它的门由 `runtime_config.cppm::deriveVelocityField` 派生：
	 *                       `aa=fsr` **或** `rtgi.nrd_shape`（两条来源，不是"NRD 绑到 FSR"）。
	 *                       本类**不** ensure 它——槽由 `assembleHdrAoChain` 领，本函数只收号。
	 * @param renderExtent   **渲染**网格（半分辨率由 `resolvedRtExtent` 现算，不传半尺寸——
	 *                       传两个尺寸 = 两个真相源，缩放公式就有两份）
	 * @param denoiseLive    `rtgi.denoise` 五枚调参的**活值**载体（P1.5 起本类要用它第五枚
	 *                       `hitdistMeterScale` = 命中距离归一化的米刻度）。🔴 **nullptr = 装配
	 *                       接线错**，与门开门关一样都在早退之前拒启动（本类每帧 record 要读它
	 *                       填 push，空指针 = 第一帧录制期解引用；理由与判点逐字同
	 *                       `RtgiNrdTemporal` 那条，那里还记着一次实测 SIGSEGV）。
	 *                       走活值而**不是**按值拷一份，为的是与 `restir_resolve` 那一路拿到
	 *                       **同一个数**：两条消费路各自拷档 = 自研尾与外部 NRD 臂对"多远算远"
	 *                       给出两个答案，P2 对撞当场失去可比性。
	 * @param enabled        门位（= 图事实：装饰器按 `restir && nrdShape` 插了这条 pass）。
	 *                       false = 首行早退，零分配
	 * @param splitTail      P2a 第 2 步的门合取 `restir && nrd_shape && !nrd_external &&
	 *                       nrd_split_tail`（由 `assembleRtgiTrace` 折好传进来）。它一次决定**三件**
	 *                       必须同真同假的事：领不领 `rtgi_fixed2` 的采样槽、领不领
	 *                       `rtgi_nrd_radiance_spec` 的 storage 槽、push 位 `splitTail`。
	 *                       🔴 门关档那两枚描述符**别名**到本 pass 已有的同网格槽（`g_fixed` 的
	 *                       采样槽 / `g_outRadiance` 的存储槽）并保证一次都不读写：SPV 无条件声明
	 *                       binding 10/11，mapping 必须覆盖它（手法逐字同 `RtgiRestirResolve` 的
	 *                       binding 15/16 与 `RtgiAtrous` 的 `g_len`）。图侧那两条边由
	 *                       `rtgiNrdPackPassDesc` 吃**同一个** bool，两侧各判一次就是本仓那条
	 *                       "图边指 A 而描述符指 B"。
	 *                       ⚠ 别名的采样槽是 signal 档（rgba16f）而真图是 moment 档（rgba32f）：
	 *                       这个不一致只在门关档发生、而那一档这条描述符**一次都不读**，所以
	 *                       不会有人按错的精度读到一个数；换来的是"不越界指到与本 pass 无关的图"。
	 * @throw std::runtime_error 门开时：RT ensure 失败、输出无 storage 槽、
	 *                           `makeMappedCompute` 的三类构造期抛
	 */
	RtgiNrdPack(DeviceContext& device, Resources& resources, RenderTargetCache& rtCache,
		SceneDataService& sceneData, uint32_t depthSlot, uint32_t normalSlot,
		uint32_t metalroughSlot, uint32_t velocitySlot, vk::Extent2D renderExtent,
		std::shared_ptr<RtgiDenoiseLive> denoiseLive, bool enabled, bool splitTail,
		bool wetSpecFilter);

	/**
	 * 录一次 dispatch（同链上其余类：不重绑 descriptor heap、尺寸逐帧取执行器给的）。
	 * @param cmd     本帧命令缓冲（录制期）
	 * @param pass    编译 pass 计划（本实现不读它）
	 * @param groups  逐轴组数（口径 = `computeDispatchGroups`）
	 * @param sizeExtent 本帧**自己输出**的 extent（半分辨率；sizeFrom = `rtgi_nrd_radiance`）
	 * @param renderExtent 本帧渲染网格（全分辨率；push 里 fullW/fullH = 半→全纹素换算与 uv
	 *                      归一化的基准，与 `RtgiRestirInit` 的 `fullExtent` 同一个来源）
	 */
	void record(vk::raii::CommandBuffer& cmd, const RgPassPlan& pass,
		const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
		vk::Extent2D renderExtent) override;

private:
	/** 半分辨率输出尺寸（= dispatch 覆盖的像素数，进 push 的越界守卫）。 */
	vk::Extent2D halfExtent{};
	/** rtgi_nrd_pack.comp 的 compute shader object（raii 无默认构造 ⟹ optional；门关 = 空）。 */
	std::optional<vk::raii::ShaderEXT> shader;
	/**
	 * `rtgi.denoise` 的活值载体（P1.5：`hitdistMeterScale` 每帧现取）。构造期非空已判，
	 * 所以 `record()` 里直接 `denoise->value.*` 不用再判。
	 */
	std::shared_ptr<RtgiDenoiseLive> denoise;
	/**
	 * P2a 第 2 步的档位（构造期定，逐帧原样进 push 的 `splitTail`）。
	 * 🔴 与那两枚 `_spec` **描述符**同生同死（两侧都来自装配层折好的同一个 bool）：位说"写第五张"
	 *    而槽是 `g_outRadiance` 的别名 = 门关档把 diffuse 那一路刚写的 radiance 盖成 specular，
	 *    而启动日志那行照打。图侧 `rtgiNrdPackPassDesc` 的那两条边吃的是同一个值。
	 * ⚠ 声明位置排在 `denoise` 之后 = 与构造函数的初始化列表同序（`-Wreorder` 在本构建是错）。
	 */
	bool splitTail = false;
	/**
	 * P4a 能力组档（构造期定，逐帧原样进 push 的 `wetSpecFilter`）。
	 * 🔴 与 `rtgi_wet_weight` 那枚**描述符**同生同死（同一个合取，图侧那条输出边也吃它）：
	 *   位说"写第六张"而描述符别名到 radiance 的存储槽 = 把 radiance 盖成权重（响亮）；
	 *   位说"不写"而图侧挂了那条边 = 那张图没人写（`never used by any pass` + 读者拿旧帧）。
	 */
	bool wetSpecFilter = false;
};

/**
 * `rtgi_nrd_temporal` 的节点体：读 pack 的四张 + 本帧二阶矩 `rtgi_fixed2` + **三张**跨帧历史，
 * 写三条输出（`rtgi_nrd_accum` = 累积 L，`.a` = 本帧 viewZ；`rtgi_nrd_accum2` = 累积 L²+var；
 * `rtgi_nrd_len` = 逐像素历史长度 n，`.r`，第六刀）。
 *
 * 第三刀起本类**同时累积二阶矩**，存在理由是一条实测读数：只累积 m1 时低频 W8 变好
 * （0.726→0.260）而白墙逐像素 p99 **反升**（0.789→1.598）——à-trous 的
 * `var = max(0, m2 − m1²)` 里两条矩口径不一致。全文 → shader 文件头「数据产品」那节。
 *
 * 🔴 **三条输出、两个格式档**：`accum` = `kRtgiSignalFormat`（rgba16_sfloat，存 L 本身），
 * `accum2` = `kRtgiMomentFormat`（**rgba32_sfloat，与它的源 `rtgi_fixed2` 同精度**，第四刀的裁决：
 * 它存的是 `L² + var`，本场景天空 L~400 ⟹ L² ≈ 1.6e5 超过 fp16 上限 65504，存 fp16 直接溢出成
 * inf；第三刀第一版曾按 rgba16f 存，复测前改回——否则 p99 的读数里同时掺着「m2 是否累积」与
 * 「fp16 是否溢出」两件事，无法归因），`len` = `kRtgiSignalFormat`（第六刀，存 1..12 的整数计数，
 * fp16 精确表示 2048 以内的全部整数 ⟹ 不需要 moment 档）。三张历史的格式与各自那张输出同档。
 * ⚠ 格式在**图侧附件表**与本类 `kRtgiNrdHistSpecs` 里各写了一份，而失配在 RT 缓存那一侧是
 *   **重建**（每帧 waitIdle + generation 变 ⟹ 换代判据恒失效 ⟹ 时域静默关闭），**不报错**；
 *   跨 TU 的编译期判据写不出来，两侧一致性由 `tests/test_restir_gi.cppm` 的源文本锚钉
 *   （改任何一侧的格式常量都会让它红，实测过）。
 *
 * 本模块**唯一**持有跨帧状态的类（**三枚** generation + 一个帧号）。它是整条 NRD 尾上唯一
 * 「同一份输入跑两遍不保证逐位同」的一环 ⟹ 它的验收判据不是逐位锚而是统计读数
 * （时域方差 / 边缘保持 / 拖影长度，→ `rtgi_nrd_temporal.comp.slang` 文件头「确定性」）。
 *
 * 🔴 混合权重、两条 disocclusion 判据、历史帧数的递推式子、四个「今天已知没接」的东西
 * （真 confidence / 上一帧法向 / mvZ / 邻域 clamp）**全部住在 shader 里**，本类只负责：领槽、
 * 烘 mapping、填那四格 push、每帧判一次历史能不能用。把任何一条判据挪到 C++ 侧 = 同一个
 * 算法两份真相，而 shader 那份还会因为"看起来没人读配置"而被当成活的。
 * ⚠ 上面那句「判据住在 shader 里」管的是**逐像素**的 disocclusion 与混合权重；「**整条历史这一帧
 * 还能不能用**」从来就在 C++ 侧（generation 换代判据就是），本类新读的相机跳切位属于后者——
 * 它不是一个算法的第二份实现，它就是那条判据唯一的那一份（真 NRD 那条路吃的是同一个位，
 * 见 `rtgi_nrd_external_impl.cppm` 的 `resetHistory`）。
 * 🔴 **不绑 scene data 描述符**：本 pass 的 SPV 里没有 `sceneHeader`（`rtgi_nrd_temporal.comp.slang`
 *   文件头那条性质，机器判据 = `tests/test_compute_bindings.cppm` 的「不该 import scene」）。
 *   相机跳切只以 **CPU 侧**的 `sceneData.nrdCamera().historyValid` 进来（首帧 / resize / 跳切
 *   三种形态都体现在那一个 bool 里），叠加到 generation 判据上再写进已有的 push `historyValid`
 *   ——**不新增任何绑定**，也因此门开的画面与"绑了 sceneHeader"是两条不同的路，别混着说。
 * 🔴 本类**不**给二阶矩单独立一个 alpha、一条判据或一个 n（shader 里两条矩共用同一个 `if` 块、
 *   同一个 alpha、同一个 n）：那样「m1 混了几帧」与「m2 混了几帧」变成两个独立自由度，
 *   p99 的读数就说不清是哪条改的。
 */
export class RtgiNrdTemporal final : public ComputePassBody {
public:
	/**
	 * @param device       设备层（raii device）
	 * @param resources    资源层（descriptor heap 尺寸 + compute 访问日志）
	 * @param rtCache      RT 缓存（pack 四张的采样槽 + `rtgi_fixed2` 的采样槽 +
	 *                     三条输出 accum / accum2 / len 的存储槽 + **三张**历史
	 *                     hist / hist2 / hist_len 的采样槽与 generation）
	 * @param sceneData    scene data 服务，**只用它的 CPU 侧相机快照** `nrdCamera().historyValid`
	 *                     （首帧 / resize / 相机跳切三种形态合成的一位）；本类不领它的
	 *                     `headerSlot()`、SPV 里也没有 `sceneHeader`（见类注释那条 🔴）
	 * @param renderExtent **渲染**网格（半分辨率由 `resolvedRtExtent` 现算）
	 * @param denoiseLive  降噪尾可调常数的**活值**载体（配置 `rtgi.denoise`，热载可改）。本类
	 *                     **只吃其中三枚**（`slowHistory` / `fastHistory` / `clipGamma`），每帧
	 *                     `record()` 现取 `denoise->value` 后原样填进 push：
	 *                     🔴 本类**不校验值域**，也**不写任何默认值**——判点在解析期
	 *                     （`runtime_config_failfast.cppm::readRtgiDenoiseBlock`，热载那条写入路
	 *                     径吃的也是它），这里是这四枚数今天**唯一**的写入路径，再判一份就是第二个
	 *                     真相源（与 restir 那几枚「构造期拒」的分工差别 → `RtgiDenoiseTuning`
	 *                     声明处那条 🔴）。第四枚 `sigmaLuma` 不归本类（它在 à-trous 那一侧）。
	 *                     🔴 为什么是 shared_ptr 而不是值（2026-11-17 热载这一刀）：构造期拷一份
	 *                     ⟹ 之后改配置改不到它，扫一档就得重启；载体与"帧边界换值不需要锁"的理由
	 *                     → `RtgiDenoiseLive` 声明处。nullptr = 装配层漏接，构造期当场点名。
	 * @param enabled      门位（= 图事实，同 `RtgiNrdPack`）。false = 首行早退，零分配
	 * @throw std::runtime_error 门开时：RT ensure 失败、输出无 storage 槽、历史无采样槽、
	 *                           `makeMappedCompute` 的三类构造期抛
	 * @param splitTail 门合取 `restir && nrd_shape && !nrd_external && nrd_split_tail`（P2a
	 *        第 2 步，由 `assembleRtgiTrace` 折好传进来）。它只决定**一件事**：`g_moments` 读哪张
	 *        图、以及那一格里装的是二阶矩还是纯方差。
	 *        🔴 名字一律经 `render_graph.cppm::rtgiNrdMomentsName(splitTail)`（门关 = `rtgi_fixed2`
	 *        的二阶矩，门开 = `rtgi_fixed_variance` 的纯方差），图侧那条输入边吃的是**同一个函数**
	 *        的返回值；本类把同一个 bool 再填进 push 位 `splitTail`，让 shader 用对解释方式。
	 *        三者（边 / 槽 / 位）不同源 = 把方差当二阶矩减，σ_l 塌成 eps、画面糊成一片而
	 *        一条断言都不红（本仓"图边指 A 而描述符指 B"那一类的数值版）。
	 * @param specPath P2a 第 2 步：true = 本实例是 **specular 那一路**的那一次（radiance 输入与
	 *        四张输出全部换成 `render_graph.cppm::rtgiNrdSignalNames(true)` 那一族 `_spec` 图）。
	 *        🔴 **同一份 SPV、同一次 dispatch 形态**：两路的全部差别就是这张表领的槽不同，
	 *        复制第二份 shader = 同一个滤波器两份数值定义（§4 接线要点）。`splitTail` 与
	 *        `specPath` 是两件事：前者管**载荷解释**（方差 vs 二阶矩，两路同一个值），后者只管
	 *        **名字**（六张 signal 图 + 四张历史图，两路各一份）。
	 *        ⚠ P2b（2026-11-18）起本参数**同时**决定四张跨帧历史读哪一族
	 *        （`render_graph.cppm::rtgiNrdHistNames(specPath)`）：P2a 那一档 spec 是"借用"
	 *        diffuse 那四张的描述符而从不读它们，现在两条链各有自己的四张。
	 */
	RtgiNrdTemporal(DeviceContext& device, Resources& resources, RenderTargetCache& rtCache,
		SceneDataService& sceneData, vk::Extent2D renderExtent,
		std::shared_ptr<RtgiDenoiseLive> denoiseLive, bool enabled, bool splitTail,
		bool specPath);

	/**
	 * 录一次 dispatch。
	 *
	 * 🔴 **每帧现取活值**（`denoise->value`，2026-11-17 热载这一刀）：帽子与 γ 可以在两帧之间被
	 * runtime.lua 的热载回调换掉，而本 pass 不做任何"换代/重建"动作——它们不是图门（不增删 pass、
	 * 不动附件与槽号），只是同一条算式换吃一个数。换值的物理后果（历史长度下一帧被
	 * `min(len+1, cap)` 自校正）→ `RtgiDenoiseTuning::slowHistory` 那条。
	 *
	 * 🔴 每帧读**四张**历史（本路那四张：`hist` / `hist2` / `hist_len` / `hist_fast`，名字来自
	 *   成员 `histNames` = `rtgiNrdHistNames(specPath)`）的 generation 判换代：**任一枚**变了 =
	 *   那张图被重建（resize 的 extent 漂移路径），新图内容未定义 ⟹ 本帧历史不可用，push 里的
	 *   `historyValid` 置 0，shader 走「只用本帧」那条分支（第六刀起那条分支同时把帧数记成 1，
	 *   于是下一帧的累积从头开始）。首帧（frameIndex 0）同理。
	 * ⚠ **第一张的内容自递归那一刀（2026-11-15）起 = 上一帧 à-trous 第 0 轮的输出**，不再 = 上一帧
	 *   的 `rtgi_nrd_accum`（理由与判据 → `rtgi_atrous.comp.slang` 文件头「递归历史」那节 +
	 *   `docs/denoiser_mechanism_spec.md` §2）。本类**一个字没改**：三张历史的名单/格式/换代判据
	 *   与"那张图由谁写"无关，变的只有帧末哪条 blit 喂它。所以"换代三枚同生同死"这条不变式在本刀
	 *   之后仍逐字成立（没有引进第四张历史，也没有把任何一张换成两张）。
	 * 🔴 第三条**同样置 0** 的形态 = **相机跳切 / 瞬移**（读 `sceneData.nrdCamera().historyValid`，
	 *   CPU 侧一位，不占描述符）。缺它的现场不是"画面糊一下"：本帧的屏幕系与上一帧根本不是同一个
	 *   视图，而 temporal 只吃 pack 的 velocity 做重投影，跳切那一帧的 velocity 里没有这个位移量
	 *   ⟹ 另一个视图的历史被按"同一视图的上一帧"混进来（能量叠加 / 拖影）。真 NRD 那条路一直有
	 *   这一条（`resetHistory = firstFrame || !cam.historyValid`），本尾是补齐它，不是新语义。
	 *   ⚠ 这一位**不门控 `aa`**：`nrdHistoryValid` 走 `taaHistoryUsable(enabled=true, …)`
	 *   （`rgl/frame/ecs_impl.cppm`），aa=off 下照样逐帧算，所以静止机位下它恒 true（除首帧）。
	 * 为什么三枚必须一起判：shader 里两条矩共用同一个 `if` 块、而第六刀的 n 也在同一个块里读，
	 * 只判两枚的话第三枚换代那一帧会把 m1 与 m2（同帧）和一个来自已作废旧图的 n 混进同一个 alpha。
	 * @param cmd     本帧命令缓冲（录制期）
	 * @param pass    编译 pass 计划（本实现不读它）
	 * @param groups  逐轴组数（口径 = `computeDispatchGroups`）
	 * @param sizeExtent 本帧**自己输出**的 extent（半分辨率；sizeFrom = `rtgi_nrd_accum`，
	 *                    三条输出同 extent，precheck 只要求命中其一）
	 * @param renderExtent 本帧渲染网格（本类不读它——temporal 不碰全分辨率，push 里只有半尺寸）
	 */
	void record(vk::raii::CommandBuffer& cmd, const RgPassPlan& pass,
		const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
		vk::Extent2D renderExtent) override;

private:
	/**
	 * RT 缓存（`record` 每帧读 `rtgi_nrd_hist` 的 generation 判历史是否换代）。
	 * 🔴 引用成员在**成员初始化列表**里绑，早退之前就已绑好——那只是绑一个引用，
	 * 不发任何 Vulkan 调用，「门关 = 零设备调用」这条判据不受影响（逐字同 `RtgiTemporal`）。
	 */
	RenderTargetCache& rtCache;
	/**
	 * scene data 服务（`record` 每帧只读 `nrdCamera().historyValid` 这一位 CPU 侧布尔）。
	 * 🔴 **不是**描述符来源：本类不领 `headerSlot()`，SPV 里也没有 `sceneHeader`（类注释那条 🔴）。
	 * 引用成员在成员初始化列表里绑，早退之前就已绑好——与上面 `rtCache` 同一句理由，
	 * 「门关 = 零设备调用」这条判据不受影响。
	 */
	SceneDataService& sceneData;
	/** 半分辨率输出尺寸（= dispatch 覆盖的像素数，进 push 的越界守卫）。 */
	vk::Extent2D halfExtent{};
	/**
	 * 构造期领到的**三张**历史图（accum 的、accum2 的、len 的）各自的 generation（`record` 每帧
	 * 比对后**就地更新**）。下标 = `kRtgiNrdHistNames` 的下标，两边共用那张名单，不另抄一份顺序。
	 * 🔴 换代判据是**四枚一起判**（任一变都算 `historyValid = 0`；M2 起四枚，此前三枚）：shader
	 *   里两条矩与两条帧数计数共用同一个 `if` 块，任何一张新而其余旧 = 让 m1 / m2 / A_s / A_f
	 *   来自不同帧。M2 之后第四枚比第三枚更要紧：快历史同时是**慢历史裁剪的界来源**，界读到
	 *   未定义内容时被污染的是整段慢历史，而画面照动、VVL 照静默。本尾只有四张
	 *   （`RtgiRestirTemporal` 要六枚），但判据的**形态**与那边逐字相同 —— 枚数不是重点，
	 *   "分叉了会响"才是。
	 */
	std::array<uint64_t, kRtgiNrdHistNames.size()> histGenerations{};
	/**
	 * 帧号（只用来判「首帧没有上一帧」）。⚠ 与同链其余节点体的 frameIndex 各自独立计数，
	 * 本类比 restir 少一个用途：temporal 的哈希流不住在这里（shader 里没随机数），
	 * 所以这个数**不进**任何数值路径，只在 `historyValid` 里当一次「是不是第 0 帧」。
	 */
	uint32_t frameIndex = 0;
	/**
	 * 降噪尾九枚调参的**活值**载体（配置 `rtgi.denoise`；本类只读其中三枚 + P4c 那一枚 push 填值）。
	 * 🔴 **构造期不拷值**（2026-11-17 之前拷的是一份 `RtgiDenoiseTuning`）：拷值 = 热载改不到它，
	 *    扫一档就得重启进程。这里只持 shared_ptr ⟹ 唯一那份住在 `registry.ctx()`，`record()`
	 *    每帧现取（线程与生命周期契约 → `RtgiDenoiseLive` 声明处）。
	 * 🔴 **不在这里填默认值、不在这里判值域**：这九枚的唯一声明处 = `RtgiDenoiseTuning`
	 *    成员初始化，唯一判点 = 解析期（`readRtgiDenoiseBlock`）。本类与 `record` 之间只有
	 *    「抄进 push」这一件事——把 12/6/2 抄进这里 = 同一物理量第二份真相，而它会盖掉配置
	 *    （症状与 2026-11-17 之前"常量在 shader 里"完全同族：配置改了、跑的还是那个数）。
	 * ⚠ 存整个结构体而不是三枚 float 是刻意的：push 填值处写 `denoise.slowHistory` 这种
	 *    **按名**的形式，九枚里挑错一枚（把 `sigmaLuma` 当帽子填）当场编不过。
	 */
	std::shared_ptr<RtgiDenoiseLive> denoise;
	/**
	 * P2a 第 2 步的档位（构造期定，逐帧原样进 push）。
	 * 🔴 它与 `g_moments` 那枚**槽**同生同死（两侧都来自同一个 bool，判点 =
	 * `rtgiNrdMomentsName`）：位说"这格是方差"而槽里是二阶矩（或反之）= 拼出来的 m2 差一个
	 * `m1²`，σ_l 当场失真，而启动日志那行照打（它回声的是槽号，不是解释方式）。
	 * ⚠ 声明位置排在 `denoise` 之后 = 与构造函数的初始化列表同序（`-Wreorder` 在本构建是错）。
	 */
	bool splitTail = false;
	/**
	 * P2a 第 2 步：本实例是哪一路（true = specular）。它决定领哪一批**图**（六张 signal 图经
	 * `rtgiNrdSignalNames`、四张历史图经 `rtgiNrdHistNames`），不参与任何数值判点 —— 两路共用
	 * 同一份 SPV 与同一份 push 解释方式，所以这个 bool 不进 push。图侧
	 * `rtgiNrdTemporalPassDesc` 的 `specPath` 吃的是**同一个值**。
	 * ⚠ 声明位置排在 `splitTail` 之后 = 与构造函数的初始化列表同序（`-Wreorder` 在本构建是错）。
	 */
	bool specPath = false;
	/**
	 * 本实例那一路的**四张**跨帧历史名（P2b，2026-11-18；构造期由 `rtgiNrdHistNames(specPath)`
	 * 一次定死，`record` 每帧读 generation 时吃的就是这份）。
	 * 🔴 为什么存成员、而 `record` 里不直接写 `kRtgiNrdHistNames`：P2b 起两条链**各有**四张历史，
	 *    读错一族 = spec 那一路的换代判据去比 diffuse 的图 ⟹ spec 的历史被重建那一帧它照旧认为
	 *    "有历史"，而读到的内容是另一条链的（同一组 alpha 混两个来源）。这类"比错对象"不崩、
	 *    不报错，正是本文件反复点名的形态，所以名字与 generation 必须同源同序。
	 * ⚠ 下标与 `histGenerations` 同一个序（两侧都由那张表推出来，不各写一份顺序）。
	 * ⚠ P2a 那一档这里存的是"借用"的 diffuse 四张而从不读它们（`withHistory` 恒 0）；
	 *    那枚 bool 随 P2b 一起删掉了 —— 两条路现在**都**有历史，留一枚恒真的门位 =
	 *    给一个不可达状态写静默语义。
	 */
	std::array<std::string_view, kRtgiNrdHistNames.size()> histNames{kRtgiNrdHistNames};
	/** rtgi_nrd_temporal.comp 的 compute shader object（raii 无默认构造 ⟹ optional；门关 = 空）。 */
	std::optional<vk::raii::ShaderEXT> shader;
};

/**
 * `rtgi_nrd_unpack` 的节点体：把三轮 à-trous 的输出 `rtgi_diffuse` **逐字节**抄进
 * `rtgi_nrd_diffuse`（四格全带，含 `.w`），`rtgi_upsample` 的 `g_diffuse` 读它。
 *
 * 三个类里**只有它今天还保持恒等**（pack 的另三张输出是新数据、temporal 有跨帧状态），
 * 所以第一刀那条「不许偷偷改值」的红线对它**仍然成立**：乘 albedo / 钳下限 / 把 `.w` 从 1
 * 改成 0.5 / 走一遍 `nrdToIncident` 都会让「demodulation 那一刀有自己的判据」这件事失去起点——
 * 届时它有自己的判据（对 GT 的能量读数），但起点必须是今天的逐字节拷贝。
 */
export class RtgiNrdUnpack final : public ComputePassBody {
public:
	/**
	 * @param device       设备层（raii device）
	 * @param resources    资源层（descriptor heap 尺寸 + compute 访问日志）
	 * @param rtCache      RT 缓存（`rtgi_diffuse` 采样槽 + `rtgi_nrd_diffuse` 的 ensure/存储槽
	 *                     + 分通道档多取的 `rtgi_diffuse_spec` 采样槽）
	 * @param albedoSlot   `gbuffer_albedo` 的 SAMPLED_IMAGE 堆槽（分通道档的重建式要它）。
	 *                     🔴 与 pack 吃的是**同一对**槽（装配层按契约表序 `[0]`/`[3]` 领），
	 *                     各自 ensure 一份 = 给同一张图造两个规格（`checkSpec` 那条红线）。
	 * @param metalroughSlot `gbuffer_metalrough` 的 SAMPLED_IMAGE 堆槽（`.r = metallic`）。
	 * @param renderExtent **渲染**网格（半分辨率由 `resolvedRtExtent` 现算）
	 * @param enabled      门位（= 图事实，同 `RtgiNrdPack`）。false = 首行早退，零分配
	 * @param splitTail    门合取（同上，由 `assembleRtgiTrace` 折好）。它同时决定三件事，
	 *                     必须一起决定：取不取那三枚输入槽、`g_out` 写恒等拷贝还是重建出射、
	 *                     push 位 `splitTail`。门关档那三枚描述符**别名**到 `g_diffuse` 自己的
	 *                     采样槽（SPV 无条件声明 binding 2/3/4 ⟹ mapping 必须覆盖它，手法逐字同
	 *                     `RtgiAtrous` 的 `g_len` 与 `RtgiRestirResolve` 的 binding 15/16），
	 *                     靠 push 位 0 保证 shader 那一支根本不进。
	 * @throw std::runtime_error 门开时：RT ensure 失败、输出无 storage 槽、
	 *                           `makeMappedCompute` 的三类构造期抛
	 */
	RtgiNrdUnpack(DeviceContext& device, Resources& resources, RenderTargetCache& rtCache,
		uint32_t albedoSlot, uint32_t metalroughSlot, vk::Extent2D renderExtent, bool enabled,
		bool splitTail, bool wetSpecFilter);

	/**
	 * 录一次 dispatch（逐字同 `RtgiNrdPack::record`，只是不读 renderExtent）。
	 * @param cmd     本帧命令缓冲（录制期）
	 * @param pass    编译 pass 计划（本实现不读它）
	 * @param groups  逐轴组数（口径 = `computeDispatchGroups`）
	 * @param sizeExtent 本帧**自己输出**的 extent（半分辨率；sizeFrom = `rtgi_nrd_diffuse`）
	 * @param renderExtent 本帧渲染网格（本类不读它）
	 */
	void record(vk::raii::CommandBuffer& cmd, const RgPassPlan& pass,
		const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
		vk::Extent2D renderExtent) override;

private:
	/** 半分辨率输出尺寸（= dispatch 覆盖的像素数，进 push 的越界守卫）。 */
	vk::Extent2D halfExtent{};
	/** 渲染网格（push 里 fullW/fullH：重建式的块左上材质取点与夹边，逐字同 pack 那两格）。 */
	vk::Extent2D fullExtent{};
	/** rtgi_nrd_unpack.comp 的 compute shader object（raii 无默认构造 ⟹ optional；门关 = 空）。 */
	std::optional<vk::raii::ShaderEXT> shader;
	/** P2a 第 2 步的档位（构造期定，逐帧原样进 push；与那三枚输入槽同生同死）。 */
	bool splitTail = false;
};

}  // namespace RGL
