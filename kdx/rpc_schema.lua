--!role schema rpc
-- kdx/rpc_schema.lua —— 引擎外部调试接口的能力清单（唯一真相源）
--
-- 消费方与生成物：`docs/rpc_单源_plan.md` §2/§3。一句话——本文件决定
-- 「有哪些端点、什么方法、各自怎么超时、各收哪些请求字段、各回哪些响应字段」，生成物
-- `kdx/generated/rpc_schema_generated.cppm`（C++ 路由表）、`kdx/generated/rpc_schema.json`
-- （非 C++ 客户端）与 `kdx/generated/rpc_schema.md`（人工可读协议参考）承载它，
-- 服务端注册 / 分发 / 超时 / 路由回包 / 请求形状校验与外部客户端全部吃生成物。
-- **改本文件后必须 `just reflect`**（构建开头的输入哈希守卫会拦）。
--
-- 一条记录 = 一处事实，路由字段含义：
--   id          路由身份，直接成为生成物里 `RpcRouteId` 的枚举子 ⟹ 必须是合法 C++ 标识符
--               （拼错 = 生成物编不过，这是故意的）；
--   method      上线方法（"GET" / "POST" / "PUT" / "DELETE"）；生成物里的 `RpcRouteMethod`
--               只有这四档，写第五档 = 生成物编不过；同一路径允许多方法（REST 资源），
--               但 (path, method) 必须唯一，生成物有编译期断言；
--   path        路径（httplib 全串匹配）；表内不得重复（生成物有编译期唯一性断言）；
--   timeout_ms  该端点的等待超时（毫秒，必须 > 0）——帧边界没跑到就 504，见传输层；
--   summary     一句说明，给文档参考与客户端帮助用（不进任何应答体）。
--   manualShape 该端点的**形状检查留在处理函数**（见下"止损线"），生成物只出字段名常量；
--   manualReason 为什么表达不出来 —— manualShape = true 时必填（checks 侧强制非空）。
--
-- ── 请求字段（批 2 起）：`request = { fields = { … } }` ─────────────────────────────
-- 一条字段记录 = 处理函数**真正在查**的一条形状事实。字段含义：
--   name       字段名，同时成为生成物里的常量名（`rpc_field::<id>::<name>`）⟹ 必须是合法
--              C++ 标识符；改它 = 引用它的处理函数编译不过（这就是"单源承重"的形态）。
--   kind       类型档：`string` / `integer` / `number` / `boolean` / `vec3` / `any`。
--              `integer` = 整数（不含浮点），`number` = 任意数值，`vec3` = 三个数值组成的数组。
--              **省略 = 不查类型**（该字段的类型失效今天仍由处理函数的 `get<T>()` 抛出）。
--   required   必填（缺字段 → 报 error）。
--   min / max  数值**闭**区间（只在整数档上有意义）。
--   nonEmpty   字符串非空。
--   oneOf      取值白名单（只在值是字符串时比较；非字符串交给 kind 档或处理函数）。
--   exclusive  与另一字段互斥（两者同时出现 = 客户端 bug，响亮拒，不静默取一个）。
--   error      文案。缺字段 / 类型不符 / 越界 三条失效共用它（本项目既有文案就是这个形态：
--              `'n' must be an integer in [1, 1024]` 同时覆盖"没给/给了字符串/越界"）。
--   emptyError / oneOfError / exclusiveError
--              分别覆盖 nonEmpty / oneOf / exclusive 那一条的文案（不写 = 用 error）。
--              为什么要有覆盖档：`/shotburst` 的 `attachment` 一个字段有四条不同文案，
--              而文案是行为契约（`tests/test_burst_protocol.cppm` 逐条钉住"不同字段必须给
--              不同串"）——只给一条 = 迁移当场破契约。
--
-- 检查顺序是**契约的一部分**（同一条请求只能报一个错，谁先红就是谁的归因）：
--   端点内按 fields 的书写顺序逐条查；单字段内 fixed 顺序 =
--   exclusive → required（缺字段）→ kind → nonEmpty → oneOf → min/max。
-- 全部字段查完才查**未知字段**（未在本表声明的键 → 400；这是批 2 拍板 5 的行为变更：
-- 以前静默忽略，现在响亮拒。理由：客户端拼错字段名会拿到 200 + 一个"什么都没改"的应答，
-- 而"看起来生效了其实没生效"正是本项目反复踩的那类假绿）。
--
-- ⚠ 字符串里**别放** `"` 与 `\` 以外的控制字符：模板经 `cpp_escape` 写进 C++ 字面量，
--   引号与反斜杠会被转义（能过），换行会变成 `\n`（文案里本来也不该有换行）。
--
-- ── 响应字段（批 3 起）：`response = { fields = { … } }` 与根级 `shapes` ────────────────
-- 描述**成功回包**（失败回包是统一错误体 `{"ok":false,"error":"<一句原因>"}`，本体在
-- `rpcErrorJson`，各端点不重复登记）。消费方 = 人工参考 `rpc_schema.md` 与 `.json` 产物；
-- **C++ 侧不消费**（回包由处理函数拼装，没有运行期校验）⟹ 本段是文档面，机器对账分工：
-- rules_rpc 面 5 查本段自洽（每个端点必须有 response、kind 在词表内、shape 指得到、
-- optional 必带 absentWhen），面 6 查 `rpc_schema.md` 与本段一致，面 1 的深度对账顺带覆盖
-- `.json` 里的本段。**「schema 与处理函数实际回包一致」不在机器对账范围**（与请求侧同口径，
-- 那条靠端点冒烟；改回包字段记得同步这里，`tools/rpc_endpoints_live.py` 逐端点对拍键集）。字段含义：
--   name        回包**顶层键**（嵌套结构经 shape 引用，见下）。
--   kind        取值形态：`boolean` / `uint32` / `number` / `string` / `vec3` /
--               `string[]` / `object` / `object[]` / `json`。
--               `json` = 类型随上下文而异（如 /param 的 value 回显随目标条目 kind 变）。
--   shape       kind 为 object / object[] 时**必填**，指向根级 `shapes` 里的共享子结构名。
--               为什么用引用而不是就地展开：同一结构会被多个端点回（camera 姿态 = /state 与
--               /camera 共用），就地抄两份就是会漂的第二份副本——共享结构只登记一次。
--   optional    条件性字段（不是每个成功回包都有）。
--   absentWhen  什么时候没有它（optional = true 时**必填**——对客户端来说「能缺哪些」
--               与「有哪些」是同一份契约的两半，只登记前者不登记后者等于没登记）。
--   note        语义说明（单位、口径、读数时刻、生效时机）。
-- 根级 `shapes` = 共享响应子结构清单：`{ name = …, note = …, fields = { … } }`，
-- 字段记录与上面同构（object 类同样可以再引 shape）。只被一个端点用的结构也放这里——
-- 「放 shapes」是为了让 md 把每个结构只渲染一次，不是为了省行数。
--
-- 止损线（`docs/rpc_单源_plan.md` §4 批 2）：现有约束语言只表达**无条件**的必填/类型/范围/
-- 白名单/互斥。某端点的形状若需要条件性必填这类表达不了的形态，**该端点单独退回手写**并标
-- manualShape + manualReason——不许为了"全迁"这个数字去扩约束语言（计划风险 2）。
-- 这类端点的残余面：字段名仍有常量消费、未知字段闸门照跑，但"schema 说的必填/范围"与
-- 处理函数手写检查之间**无机器对账**。
--
-- 顺序即契约：本文件的记录顺序 = 注册顺序 = `GET /` 回包里 routes 数组的顺序。
-- 端点与字段的名单**只在本文件**（别处抄一份就会漂）——要看现状就读它，或问进程的 `GET /`。

return {
    module_name = "rpc_schema_generated",
    version = 1,
    endpoints = {
        {
            id = "routes", method = "GET", path = "/", timeout_ms = 2000,
            summary = "路由与能力发现（frame = 装配态帧计数，纯观测）",
            -- 回包本体 = rpcRoutesJson（kdxbase，单测逐条钉它逐条来自生成表）。
            response = { fields = {
                { name = "ok", kind = "boolean", note = "恒 true；失败走统一错误体" },
                { name = "frame", kind = "uint32", note = "装配态帧计数（纯观测，客户端可拿它核对读数时刻）" },
                { name = "routes", kind = "string[]",
                  note = "元素 = 方法 + 空格 + 路径（如 GET /state），顺序 = 注册顺序 = 本文件记录顺序" },
            } },
        },
        {
            id = "state", method = "GET", path = "/state", timeout_ms = 2000,
            summary = "相机姿态 + 全部参数页 + 渲染/图/能力段快照（label 发现面）",
            -- 回包本体 = rpcHandleState。三个子结构都放 shapes：camera 与 /camera 共用，
            -- render/graph 单端点用但也进 shapes（md 因此每个结构只渲染一次）。
            response = { fields = {
                { name = "ok", kind = "boolean", note = "恒 true" },
                { name = "frame", kind = "uint32", note = "装配态帧计数" },
                { name = "camera", kind = "object", shape = "camera", note = "当前相机姿态" },
                { name = "pages", kind = "object[]", shape = "statePage",
                  note = "每个参数页一条（label 发现面，/param 按 label 寻址）" },
                { name = "render", kind = "object", shape = "stateRender",
                  note = "窗口/渲染尺寸与生效倍率（像素类判据的口径记录）" },
                { name = "graph", kind = "object", shape = "stateGraph",
                  note = "渲染图快照（开关是否真的生效的唯一观测面：无选中时 highlight 零 draw，画面本来就不该变）" },
                { name = "capabilities", kind = "object", shape = "stateCapabilities",
                  note = "渲染能力快照（git:docs/archive/能力观测_plan.md 批 1）：内容一律从编译产物现算 = 「这一帧实际在画什么」；与 graph 段是两个口径（那边读声明，来源问题见 stateGraph.note 与计划 §1.1）" },
                { name = "fsr", kind = "object", shape = "stateFsr",
                  note = "FSR 生效快照（能力观测批 2）：FSR 是图外 compute、不在编译图里 ⟹ 它的判据吃不到 capabilities 段，单给一段。申报侧（gateOpen/temporalConfig）与生效侧（usable/temporalEffective/尺寸/jitter）分列，「申报了没生效」的差就是本段的读数对象" },
            } },
        },
        {
            id = "camera", method = "POST", path = "/camera", timeout_ms = 2000,
            summary = "写相机姿态（任意子集，缺字段不改；角度一律度）",
            -- 顺序 = subsystem_playground 相机命令（旧 rpcHandleCamera 已迁入）的套用顺序
            -- （position 必须先于 target：fps 下的朝向反推要用到新 position）。yaw_at_frame 的
            -- **状态**判据（frame_yaw 为 0 无从钉、锚点已过 = 409）不在这里——那是运行期快照，
            -- 不是请求形状。
            request = { fields = {
                { name = "mode", kind = "string", oneOf = { "trackball", "fps" },
                  error = "mode must be \"trackball\" or \"fps\"" },
                { name = "position", kind = "vec3", error = "position must be [x, y, z]" },
                { name = "target", kind = "vec3", error = "target must be [x, y, z]" },
                { name = "up", kind = "vec3", error = "up must be [x, y, z]" },
                { name = "yawDegrees", kind = "number", error = "yawDegrees must be a number" },
                { name = "pitchDegrees", kind = "number", error = "pitchDegrees must be a number" },
                { name = "fovDegrees", kind = "number", error = "fovDegrees must be a number" },
                -- 帧驱动推拉速率（camera.lua `frame_dolly`，米/帧；写 0 = 关掉引擎每帧补步）。
                -- 诊断激励用：推拉抵达 P 后把它写 0 再写 position=P，才是真冻结（否则
                -- 每次 /camera 写 P 都被 cameraSystem 的 applyFrameDrivenDolly 再推一步，
                -- 落帧时序抖动 ⟹ 0.167 m 振荡，见 docs/在飞帧_plan.md §4.2.9）。
                { name = "frameDolly", kind = "number", error = "'frameDolly' must be a number" },
                { name = "yaw_at_frame", kind = "integer", min = 1, max = 4294967295,
                  error = "'yaw_at_frame' must be an integer in [1, 2^32)" },
            } },
            -- 回包本体 = subsystem_playground 相机命令（成功路径）。
            response = { fields = {
                { name = "ok", kind = "boolean", note = "恒 true" },
                { name = "camera", kind = "object", shape = "camera",
                  note = "本请求套用后的姿态回显（不是应答到达时的姿态，引擎还在跑帧）" },
                { name = "yawPinnedFrame", kind = "uint32", optional = true,
                  absentWhen = "请求未带 yaw_at_frame（带了但校验失败是 400/409，没有成功回包）",
                  note = "回显自证：客户端核对锚点帧号（没回显 = 没钉）" },
            } },
        },
        {
            id = "param", method = "POST", path = "/param", timeout_ms = 2000,
            summary = "按 label 写一个面板参数（page/material 可选寻址）",
            -- `value` 的**类型**不在这里查：它随目标条目的 kind 而异（slider/int = 数值，
            -- color/drag3 = 三元数组），判据本体在 rpcWriteParamPage（它才知道 label 是什么档）。
            -- 顺序 = 处理函数 rpcHandleParam 的读取顺序（label → material → value → page）。
            request = { fields = {
                { name = "label", kind = "string", required = true,
                  error = "'label' must be a string" },
                { name = "material", kind = "integer", error = "'material' must be an integer" },
                { name = "value", required = true, error = "'value' is required" },
                { name = "page", kind = "string", error = "'page' must be a string" },
            } },
            -- 回包本体 = rpcWriteParamPage 的成功分支（label 未知 / page 未知是 404，
            -- value 类型不符是 400，都没有成功回包）。
            response = { fields = {
                { name = "ok", kind = "boolean", note = "恒 true" },
                { name = "label", kind = "string", note = "回显请求" },
                { name = "value", kind = "json",
                  note = "回显请求的 value；类型随目标条目 kind（slider/int = 数值，color/drag3 = 三元数组）" },
            } },
        },
        {
            id = "shot", method = "POST", path = "/shot", timeout_ms = 10000,
            summary = "帧捕获写盘（帧首收单、本帧回读、下帧结算，故给 10s）",
            -- attachment 与 gbuf 都是"回读哪个源"，同时给必是客户端 bug，静默取一个会拍出
            -- 用户没要的那张图。本端点的 attachment **没有**取值白名单（任意图内附件名都收，
            -- 消费方 = imgqa 的 object_id dump）——与 /shotburst 同名字段不同形状，
            -- 这正是"字段按端点声明、不按名字全局声明"的理由。
            request = { fields = {
                { name = "file", kind = "string", error = "'file' must be a string" },
                { name = "gbuf", kind = "integer", error = "'gbuf' must be an integer" },
                { name = "attachment", kind = "string", exclusive = "gbuf", nonEmpty = true,
                  error = "'attachment' must be a string",
                  exclusiveError = "'attachment' and 'gbuf' are mutually exclusive",
                  emptyError = "'attachment' must be a non-empty name" },
            } },
            -- 回包本体 = rpcSettleShot 的成功分支（跨帧兑现；409 抢槽 / 400 回读源不可用 /
            -- 500 写盘失败都没有成功回包）。
            response = { fields = {
                { name = "ok", kind = "boolean", note = "恒 true" },
                { name = "file", kind = "string",
                  note = "已写盘 PNG 的绝对路径（writeCapturePng 的返回值；gbuf 通道的名字由写盘方定为 screenshots/gbuffer_<通道>.png，不采用请求里的 file）" },
            } },
        },
        {
            id = "readback", method = "POST", path = "/readback", timeout_ms = 120000,
            summary = "同帧原始回读（固定三项 ao / gbuffer_position / gbuffer_normal，给了 attachments 再按点名顺序追加 debug 附件；免 8-bit 转换，供逐像素 AO/GI 对拍与带符号量读数；dev-only frames>1 连拍 N 帧，故超时给 120s）",
            request = { fields = {
                { name = "dir", kind = "string", required = true, nonEmpty = true,
                  error = "'dir' must be a non-empty path" },
                { name = "prefix", kind = "string", error = "'prefix' must be a string" },
                -- ⚠ **故意省略 kind**：本字段要的是「字符串数组」，而请求侧类型档只有
                --   string / integer / number / boolean / vec3 / any（本文件头部那张表）。
                --   为这一条字段去加一档就是本文件头部「止损线」要避免的形态（把字段约束语言
                --   往 OpenAPI 方向做）。⟹ **类型与取值两条检查都在处理函数**
                --   （`debug_rpc_readback.cppm::rpcHandleReadback`），失效都是 400 且点名是哪
                --   一项；本表只登记字段名 ⟹ 未知字段闸门认它、处理函数吃
                --   `rpc_field::readback::attachments`（不这样就是没人读的第二份名单）。
                -- 取值白名单的唯一来源 = `raw_image::kRawReadbackOptionalAttachments`（kdxbase）。
                -- 🔴 白名单管的是「落盘侧认不认识这枚附件的**数据语义**」（它决定 PNG 用哪条
                --   可视化映射、manifest 里写什么尺度），**不是能力**：点名的东西合法但不在
                --   编译图里 = 回读层 unresolved ⟹ **404**（与 `/shot` 的 attachment 同口径）。
                --   名单只能**追加在末尾**：固定三项的下标与顺序在任何请求下都不动，
                --   `imgqa readback` 的 J1–J4 因此不必跟着改（对账读数 → docs/denoiser_completion_plan.md §2）。
                { name = "attachments" },
                -- 绝对帧号锚，与 `/shotburst` 的 `start_frame` **同语义**：缺省/不写 = 现行为
                -- （收单当帧登记回读、下个帧边界结算，落帧随墙钟）；给了就钉在绝对帧 N 上，
                -- 锚已过（N < 收单时的 frameNow）= 409 点名，**绝不静默退回相对**。
                -- 为什么读真锚必要：`rawdiff` 要求四份采集的 manifest.frame 全相等，落帧随墙钟
                -- 漂会让"跨臂差异"里混进帧号差（债-199 第二半）。
                { name = "start_frame", kind = "integer", min = 1, max = 4294967295,
                  error = "'start_frame' must be an integer in [1, 2^32)" },
                -- dev-only 连续多帧原始回读（GT 参考采样用；缺省/1 = 现行为逐字不变）。
                -- N>1 时从首帧起连拍 N 帧（锚点只钉首帧），逐帧写到 `dir/f<帧号>/`
                -- （每帧一份 manifest），回包多一个 `frames` 数组（顺序 = 帧序）。
                { name = "frames", kind = "integer", min = 1, max = 1024,
                  error = "'frames' must be an integer in [1, 1024]" },
            } },
            response = { fields = {
                { name = "ok", kind = "boolean", note = "恒 true" },
                { name = "frame", kind = "uint32", note = "实际落帧（回显自证；带 start_frame 时恒等于锚点，客户端核对它等于请求值；多帧时 = 最后一帧）" },
                { name = "files", kind = "string[]", note = "各附件 .bin 的绝对路径，顺序 = 固定三项 ao / gbuffer_position / gbuffer_normal →（请求给了 attachments 时）按点名顺序的 debug 附件；长度 3..9，**前三项下标恒定**" },
                { name = "pngs", kind = "string[]", note = "同帧 8-bit PNG 的绝对路径，同序。⚠ HDR 附件经 convRgba16Half 的 clamp(0,1) ⟹ 负值/大于 1 的量级/NaN 全不可见，符号判据只准读 .bin。⚠ 白名单内的 debug 附件走另一条**声明了尺度**的 log 拉伸档（不自动曝光、不逐张各自归一），映射参数与裁顶底/NaN 计数在同一份 manifest 里 —— 两张图的规则不同，别拿 PNG 的字节当读数" },
                { name = "manifest", kind = "string", note = "manifest.json 绝对路径（渲染原点 / 相机 / 帧号 / 每附件元数据）；attachments 只列**实际捕获**的那几项、与 files 同序；debug 附件多带一个 pngViz 段（可视化映射档的参数与计数）；多帧时 = 最后一帧" },
                { name = "frames", kind = "json", optional = true,
                  absentWhen = "请求未给 frames 或 frames = 1（单帧回包字段逐字不变）",
                  note = "多帧模式（frames>1）的逐帧产物数组：每项 {frame, files, pngs, manifest}，顺序 = 帧序；顶层 frame/files/pngs/manifest 同义指向最后一帧" },
            } },
        },
        {
            id = "gtDirect", method = "POST", path = "/gt-direct", timeout_ms = 120000,
            summary = "从上一次 /readback 的像素几何跑 GT 逐像素直接辐照度（帧边界同步执行，故给 120s）",
            -- 无 request 段 = 一个字段都不收（POST 带任何键 = 未知字段 400）。输出路径固定
            -- `gt_pixel_direct/rt_gt_pixel_direct.bin`（不 flag 化：判据要读固定文件）。
            -- 前置：没有 /readback 缓存 / rtgi.reference 关（RtGtPixel 未构造）→ 400。
            response = { fields = {
                { name = "ok", kind = "boolean", note = "恒 true" },
                { name = "frame", kind = "uint32", note = "执行时刻的帧计数（帧边界 tick）" },
                { name = "width", kind = "uint32", note = "像素宽（来自 /readback 容器头）" },
                { name = "height", kind = "uint32", note = "像素高" },
                { name = "pixels", kind = "uint32", note = "计算的像素数 = width*height" },
                { name = "file", kind = "string", note = "rt_gt_pixel_direct.bin 的绝对路径（头 32B：magic KDXGTD1 / version / width / height / pixelCount / payloadBytes；payload = pixelCount×3 float）" },
                { name = "directGtInstalled", kind = "boolean", note = "🔴 debug-only（门 rtgi.direct_gt）：out buffer 是否已拷进 direct-GT 屏幕纹理（light.frag binding 47）。false = 纹理未创建（非 deferred 装配，门无消费者）；拷贝失败不走回包 = 500（消息明写文件已落盘）" },
            } },
        },
        {
            id = "shotburst", method = "POST", path = "/shotburst", timeout_ms = 120000,
            summary = "连续 N 帧采集（整批交齐才应答，N 上限 1024 帧 + 逐张写盘，故给 120s）",
            -- 这六条文案是**行为契约**：tests/test_burst_protocol.cppm 逐条钉住"九条反向输入
            -- 收敛到这五条、一条不多一条不少"，迁移前后逐字不变。检查顺序 = 拆分前
            -- parseBurstRequest 的顺序（n → dir → prefix → attachment → gbuf → start_frame）。
            request = { fields = {
                { name = "n", kind = "integer", required = true, min = 1, max = 1024,
                  error = "'n' must be an integer in [1, 1024]" },
                { name = "dir", kind = "string", required = true, nonEmpty = true,
                  error = "'dir' must be a non-empty path" },
                { name = "prefix", kind = "string", error = "'prefix' must be a string" },
                -- ⚠ 这里**没有**取值白名单（批 3 删了原来的 oneOf = { "swapchain", "taa_out" }）：
                -- 「哪个附件名合法」由**运行期的图与门**决定（同一份二进制，ssr 关就没有 ssr_trace），
                -- 静态白名单 = 把能力写死成请求校验，会拒掉引擎本可以服务的请求，且与
                -- /shot 同名字段两套口径。要问能力读 /state.capabilities；点名的东西真不存在
                -- ⟹ 404（引用解析失败，与未知路由同族），不是 400。
                { name = "attachment", kind = "string", exclusive = "gbuf", nonEmpty = true,
                  error = "'attachment' must be a string",
                  exclusiveError = "'attachment' and 'gbuf' are mutually exclusive",
                  emptyError = "'attachment' must be a non-empty name" },
                { name = "gbuf", kind = "integer", error = "'gbuf' must be an integer" },
                { name = "start_frame", kind = "integer", min = 1, max = 4294967295,
                  error = "'start_frame' must be an integer in [1, 2^32)" },
            } },
            -- 回包本体 = rpcSettleBurst 的交齐分支（整批交齐才兑现；锚已过 409 /
            -- 回读源不可用 400 / 写盘失败 500 都没有成功回包）。
            response = { fields = {
                { name = "ok", kind = "boolean", note = "恒 true（整批交齐才有一条应答）" },
                { name = "count", kind = "uint32", note = "采集帧数 = 请求的 n" },
                { name = "startFrame", kind = "uint32",
                  note = "首张实际落帧（回显自证：带 start_frame 的调用侧核对它等于锚点；锚帧被 acquire 跳帧时这里才是真相）" },
                { name = "files", kind = "string[]", note = "绝对路径，逐帧一条（顺序 = 帧序）" },
            } },
        },
        {
            id = "resize", method = "POST", path = "/resize", timeout_ms = 2000,
            summary = "headless 改交换链尺寸（冒烟用；窗口模式出声拒）",
            -- 两个字段共用一条文案（拆分前就是 `width == 0 || height == 0` 一条判断）：
            -- 报"哪个字段坏了"要先把两条判断拆开，那是为了文案好看而改控制流，不值。
            request = { fields = {
                { name = "width", kind = "integer", required = true, min = 1,
                  error = "resize: width/height must be > 0" },
                { name = "height", kind = "integer", required = true, min = 1,
                  error = "resize: width/height must be > 0" },
            } },
            -- 回包本体 = rpcHandleResize（窗口模式直接拒绝 = 400，没有成功回包）。
            response = { fields = {
                { name = "ok", kind = "boolean", note = "恒 true" },
                { name = "width", kind = "uint32", note = "回显请求（真正的重建由下一帧 resizeSystem 完成）" },
                { name = "height", kind = "uint32", note = "回显请求" },
                { name = "frame", kind = "uint32", note = "收单时刻的帧计数" },
            } },
        },
        {
            id = "decorate", method = "POST", path = "/decorate", timeout_ms = 2000,
            summary = "DEBUG-ONLY 能力探针（不是编辑路径；特性开关验收走 PUT /graph/state）——尝试 add/del 一个装饰，回包恒 200 = 一次尝试的结果事实",
            -- 🔴 拒绝不是错误（用户原则「渲染能力不得用错误回包表示」的正面执行）：请求合法、
            -- 引擎**试了**、没成——成与不成都是运行期事实，走正常回包。与批 3 的 404 分工：
            -- 点名一个不存在的东西 = 引用解析失败（协议层，404）；发起变更尝试 = 200 + 结果。
            -- feature 取值 = 四个 `*Decorated` 特征 + highlight / picking / shadow 三个启动期装饰
            -- （放宽理由写进 debug_rpc_decorate.cppm 特征表注释：只放四个的话矩阵全是同一堵墙）。
            request = { fields = {
                { name = "feature", kind = "string", required = true,
                  oneOf = { "highlight", "picking", "shadow", "taa", "velocity", "ao_apply", "ssr" },
                  error = "'feature' must be one of highlight|picking|shadow|taa|velocity|ao_apply|ssr" },
                { name = "op", kind = "string", required = true, oneOf = { "add", "del" },
                  error = "'op' must be \"add\" or \"del\"" },
            } },
            -- 回包本体 = debug_rpc_decorate.cppm 的 decorateResponseJson（恒 200 那条路；
            -- 409 只在会话状态冲突时出现 = 已有一发在途 / 意图被单槽覆盖，属协议不属能力）。
            response = { fields = {
                { name = "ok", kind = "boolean", note = "恒 true（拒绝不是错误，见上）" },
                { name = "feature", kind = "string", note = "回显请求" },
                { name = "op", kind = "string", note = "回显请求" },
                { name = "done", kind = "boolean",
                  note = "这次尝试做成了没有（幂等格 = true：意图本已满足、不改图，diff 为空是诚实读数）" },
                { name = "refusedAt", kind = "string", optional = true,
                  absentWhen = "done = true（成功的尝试没有失败环节可报）",
                  note = "固定词表：not-adopted | gate-off | trial-compile（每一档都有真实生产者，逐条出处 = debug_rpc_decorate.cppm 各常量注释；删档记录在同文件尾部）。决策顺序 = 分类函数 classifyDecorate：del 先查在册、add 先查在场再查门" },
                { name = "reason", kind = "string",
                  note = "一句人话；trial-compile 档带引擎事务原文（归因靠原文，不靠解析）" },
                { name = "diff", kind = "object", shape = "decorateDiff",
                  note = "尝试前后的能力快照差异（来源 = 编译产物，与 capabilities 段同口径；被拒/幂等格四数组全空）" },
                { name = "frame", kind = "uint32",
                  note = "收单时刻的帧计数（生效在之后的安全点，diff 于下帧帧边界结算后读取）" },
            } },
        },
        {
            id = "graphCatalog", method = "GET", path = "/graph/catalog", timeout_ms = 2000,
            summary = "图编辑目录：语义槽 / 实现组 / 能力快照 / 常驻快照 / base 名字（只有实现名表，不含解析结果）",
            -- 回包本体 = debug_rpc_graph.cppm 的 rpcGraphCatalog（服务只读面 catalog() 的薄适配）。
            -- S5b 第一刀起 residency 是**启动那一次装配**带出的正式 RgResidency（应用侧在
            -- assembleBackEnd 后补齐四枚它看不见的事实），不是这里现算的假快照。
            response = { fields = {
                { name = "ok", kind = "boolean", note = "恒 true" },
                { name = "basePreset", kind = "string", note = "base 预设名" },
                { name = "basePasses", kind = "string[]", note = "base 自有 pass 名（按执行序）" },
                { name = "baseAttachments", kind = "string[]", note = "base 自有附件名（按 slot 序）" },
                { name = "intentSlots", kind = "object[]", shape = "rgCatalogIntent",
                  note = "艺术语义槽逐条（choices 里的 implementations 是候选实现 id，catalog 本来就是实现名表）" },
                { name = "implementationSlots", kind = "object[]", shape = "rgCatalogImplSlot",
                  note = "技术实现组逐条（组内替代项互斥）" },
                { name = "capabilities", kind = "object[]", shape = "rgCapability",
                  note = "能力快照逐条（设备/装配能做什么，与这次启动建了什么无关）" },
                { name = "residency", kind = "object[]", shape = "rgResidency",
                  note = "本次装配真正建好的常驻资源逐条（按 RgResidencyKey 枚举全序；trial 的 requiresResidency 门查的正是这份快照）" },
            } },
        },
        {
            id = "graphState", method = "GET", path = "/graph/state", timeout_ms = 2000,
            summary = "艺术意图 + 会话 override + 快照（state 段不含实现 id）",
            -- 回包本体 = debug_rpc_graph.cppm 的 rpcGraphState。🔴 state 段只有语义档 / 正交开关 /
            -- 参数；实现名只出现在 resolution 与 override（override 单列一段，见 docs §5.1）。
            response = { fields = {
                { name = "ok", kind = "boolean", note = "恒 true" },
                { name = "state", kind = "object", shape = "rgState",
                  note = "艺术意图（不含实现 id；committed 状态，trial 不改它）" },
                { name = "overrides", kind = "object[]", shape = "rgOverride",
                  note = "会话级实现组覆盖（不落盘；实现 id 只在这一段与 resolution 出现）" },
                { name = "snapshot", kind = "object", shape = "rgSnapshot",
                  note = "committed 快照（hash / revision / pending / dirty / 图规模）" },
            } },
        },
        {
            id = "graphResolution", method = "GET", path = "/graph/resolution", timeout_ms = 2000,
            summary = "解析报告 + 特性报告 + 归属 + 快照（实现名只在这一段出现）",
            -- 回包本体 = debug_rpc_graph.cppm 的 rpcGraphResolution（服务只读面 resolution()）。
            response = { fields = {
                { name = "ok", kind = "boolean", note = "恒 true" },
                { name = "resolutions", kind = "object[]", shape = "rgResolutionEntry",
                  note = "每个语义槽一条解析结果（含实现 id / 状态 / 代价 / 两条拒绝）" },
                { name = "activeFeatures", kind = "string[]", note = "满足前置闭包后的生效 id（组实现 + 正交）" },
                { name = "selectionRefusal", kind = "object", shape = "rgRefusal",
                  note = "enabled 但能力/前置不满足的第一条（none = 合法，字段恒在）" },
                { name = "features", kind = "object[]", shape = "rgFeatureEntry",
                  note = "特性报告：目录每条 + 未知项（active/inactive/unavailable/unknown）" },
                { name = "provenance", kind = "object", shape = "rgProvenance",
                  note = "每个 pass / 附件归 base 还是某枚特性（unknownCount 必须 0）" },
                { name = "snapshot", kind = "object", shape = "rgSnapshot",
                  note = "与 /graph/state 同一份 committed 快照" },
            } },
        },
        {
            id = "graphStatePut", method = "PUT", path = "/graph/state", timeout_ms = 5000,
            summary = "整份期望状态替换（原子 apply；baseRevision 不符 = 409，语义拒绝 = 422，无写者 = 503）",
            -- 🔴 止损线：嵌套形状表达不出来（见头部"止损线"段），逐层校验全留在
            -- debug_rpc_graph_codec.cppm；顶层字段名仍吃生成常量、未知键闸门照跑。
            manualShape = true,
            manualReason = "state/intent/orthogonal/param/override 是嵌套结构，约束语言只表达扁平字段；逐层未知键/类型/必填的检查留在 handler（manualShape 只登记顶层字段名）",
            request = { fields = {
                { name = "state" },
                { name = "overrides" },
                { name = "baseRevision" },
            } },
            response = { fields = {
                { name = "ok", kind = "boolean", note = "= applied && executable（写操作成功为 true）" },
                { name = "ticket", kind = "number", note = "服务分配的凭证（>0；每 ticket 恰好兑现一次）" },
                { name = "applied", kind = "boolean", note = "状态编辑本身是否被服务接受" },
                { name = "executable", kind = "boolean", note = "试算（含 commit 写者检查）是否成功" },
                { name = "committed", kind = "boolean", note = "只有 commit 成功（含无变化提交）为真；preview 恒 false" },
                { name = "cancelled", kind = "boolean", note = "停机取消（refusal 仍只表达图的原因）" },
                { name = "refusal", kind = "object", shape = "rgRefusal",
                  note = "结构化拒绝（none = 没拒绝；字段恒在）；写操作的 409/422/503 同时带统一错误体" },
                { name = "diff", kind = "object", shape = "rgDiff",
                  note = "相对 committed 的名字序差（被拒时四数组空、两 hash 相等，键恒在）" },
                { name = "resolutions", kind = "object[]", shape = "rgResolutionEntry",
                  note = "试算的解析（被拒时空数组，键恒在）" },
                { name = "activeFeatures", kind = "string[]", note = "试算的生效 id（被拒时空数组）" },
                { name = "snapshot", kind = "object", shape = "rgSnapshot",
                  note = "committed 快照（preview 不改它；含 currentRevision 供下次 baseRevision）" },
            } },
        },
        {
            id = "graphStatePreview", method = "POST", path = "/graph/state/preview", timeout_ms = 5000,
            summary = "同一份 body 只试算，不换图；well-formed 请求恒 200（拒绝走 ok:false）",
            manualShape = true,
            manualReason = "state/intent/orthogonal/param/override 是嵌套结构，约束语言只表达扁平字段；逐层未知键/类型/必填的检查留在 handler（manualShape 只登记顶层字段名）",
            request = { fields = {
                { name = "state" },
                { name = "overrides" },
                { name = "baseRevision" },
            } },
            response = { fields = {
                { name = "ok", kind = "boolean", note = "= executable；well-formed 请求恒 200，被拒也是 200 + ok:false" },
                { name = "ticket", kind = "number", note = "服务分配的凭证（>0；每 ticket 恰好兑现一次）" },
                { name = "applied", kind = "boolean", note = "状态编辑本身是否被服务接受" },
                { name = "executable", kind = "boolean", note = "试算（含 commit 写者检查）是否成功" },
                { name = "committed", kind = "boolean", note = "恒 false：preview 是查询，不写 committed" },
                { name = "cancelled", kind = "boolean", note = "停机取消（refusal 仍只表达图的原因）" },
                { name = "refusal", kind = "object", shape = "rgRefusal",
                  note = "结构化拒绝（none = 没拒绝；字段恒在）；写操作的 409/422/503 同时带统一错误体" },
                { name = "diff", kind = "object", shape = "rgDiff",
                  note = "相对 committed 的名字序差（被拒时四数组空、两 hash 相等，键恒在）" },
                { name = "resolutions", kind = "object[]", shape = "rgResolutionEntry",
                  note = "试算的解析（被拒时空数组，键恒在）" },
                { name = "activeFeatures", kind = "string[]", note = "试算的生效 id（被拒时空数组）" },
                { name = "snapshot", kind = "object", shape = "rgSnapshot",
                  note = "committed 快照（preview 不改它；含 currentRevision 供下次 baseRevision）" },
            } },
        },
        {
            id = "graphOverridesPut", method = "PUT", path = "/graph/overrides", timeout_ms = 5000,
            summary = "整份 override 列表替换（等价于用当前 state + 新 overrides 提交一次）",
            manualShape = true,
            manualReason = "overrides 数组元素与 baseRevision 的嵌套/条件必填表达不出来（PUT 必填、preview 可省）；逐项校验留在 handler",
            request = { fields = {
                { name = "overrides" },
                { name = "baseRevision" },
            } },
            response = { fields = {
                { name = "ok", kind = "boolean", note = "= applied && executable（写操作成功为 true）" },
                { name = "ticket", kind = "number", note = "服务分配的凭证（>0；每 ticket 恰好兑现一次）" },
                { name = "applied", kind = "boolean", note = "状态编辑本身是否被服务接受" },
                { name = "executable", kind = "boolean", note = "试算（含 commit 写者检查）是否成功" },
                { name = "committed", kind = "boolean", note = "只有 commit 成功为真；trial 恒 false" },
                { name = "cancelled", kind = "boolean", note = "停机取消（refusal 仍只表达图的原因）" },
                { name = "refusal", kind = "object", shape = "rgRefusal",
                  note = "结构化拒绝（none = 没拒绝；字段恒在）；写操作的 409/422/503 同时带统一错误体" },
                { name = "diff", kind = "object", shape = "rgDiff",
                  note = "相对 committed 的名字序差（被拒时四数组空、两 hash 相等，键恒在）" },
                { name = "resolutions", kind = "object[]", shape = "rgResolutionEntry",
                  note = "试算的解析（被拒时空数组，键恒在）" },
                { name = "activeFeatures", kind = "string[]", note = "试算的生效 id（被拒时空数组）" },
                { name = "snapshot", kind = "object", shape = "rgSnapshot",
                  note = "committed 快照（preview 不改它；含 currentRevision 供下次 baseRevision）" },
            } },
        },
        {
            id = "graphOverridesDelete", method = "DELETE", path = "/graph/overrides", timeout_ms = 5000,
            summary = "清空会话 override（等价于 overrides = [] 再提交一次；baseRevision 必填）",
            manualShape = true,
            manualReason = "DELETE 允许空 body，但 baseRevision 仍必填；这条条件性必填表达不出来，检查留在 handler",
            request = { fields = {
                { name = "baseRevision" },
            } },
            response = { fields = {
                { name = "ok", kind = "boolean", note = "= applied && executable（写操作成功为 true）" },
                { name = "ticket", kind = "number", note = "服务分配的凭证（>0；每 ticket 恰好兑现一次）" },
                { name = "applied", kind = "boolean", note = "状态编辑本身是否被服务接受" },
                { name = "executable", kind = "boolean", note = "试算（含 commit 写者检查）是否成功" },
                { name = "committed", kind = "boolean", note = "只有 commit 成功为真" },
                { name = "cancelled", kind = "boolean", note = "停机取消（refusal 仍只表达图的原因）" },
                { name = "refusal", kind = "object", shape = "rgRefusal",
                  note = "结构化拒绝（none = 没拒绝；字段恒在）；写操作的 409/422/503 同时带统一错误体" },
                { name = "diff", kind = "object", shape = "rgDiff",
                  note = "相对 committed 的名字序差（被拒时四数组空、两 hash 相等，键恒在）" },
                { name = "resolutions", kind = "object[]", shape = "rgResolutionEntry",
                  note = "试算的解析（被拒时空数组，键恒在）" },
                { name = "activeFeatures", kind = "string[]", note = "试算的生效 id（被拒时空数组）" },
                { name = "snapshot", kind = "object", shape = "rgSnapshot",
                  note = "committed 快照（preview 不改它；含 currentRevision 供下次 baseRevision）" },
            } },
        },
        {
            id = "simSchedule", method = "GET", path = "/sim/schedule", timeout_ms = 2000,
            summary = "最近 N 帧的模拟调度环（frameId / stepIndex / steps / dropped）",
            -- 回包本体 = rpcHandleSimSchedule（frame/debug_rpc_sim.cppm）：只读 registry ctx
            -- 里那枚 SimSchedule，不碰 /state 等既有字段。u64 走 number 档（词表无 uint64）。
            response = { fields = {
                { name = "ok", kind = "boolean", note = "恒 true" },
                { name = "mode", kind = "string", note = "sim.lua 的时钟策略：realtime | deterministic" },
                { name = "capacity", kind = "uint32", note = "环形容量（超过则覆盖最旧）" },
                { name = "total", kind = "number", note = "累计记录帧数（可 > capacity）" },
                { name = "droppedTicks", kind = "number", note = "累计丢掉整步数" },
                { name = "entries", kind = "object[]", shape = "simScheduleEntry",
                  note = "旧→新；每条的 stepIndex 是本帧执行完后的已步数，steps=0 表示本帧没跨步" },
            } },
        },
        {
            id = "simControl", method = "GET", path = "/sim/control", timeout_ms = 2000,
            summary = "会话级模拟控制状态（暂停 / 倍速 / 排队单步；会话状态，不写项目文件）",
            -- 回包本体 = rpcHandleSimControl（frame/debug_rpc_sim.cppm）：只读 registry ctx
            -- 里那枚 SimControl（与 POST 共用一份状态投影），缺位 = 503。stepIndex 从调度环
            -- 最后一条取（环空 = 0）；u64 走 number 档，note 说明按 64 位整数读。
            response = { fields = {
                { name = "ok", kind = "boolean", note = "恒 true" },
                { name = "state", kind = "object", shape = "simControlState",
                  note = "会话控制当前状态；GET 不改任何东西" },
            } },
        },
        {
            id = "simControlSet", method = "POST", path = "/sim/control", timeout_ms = 2000,
            summary = "编辑会话级模拟控制：paused? / step? / speed?（step 与 paused=false 互斥）",
            -- 形状闸由本表生成：paused 布尔、step 整数 [1,10000]、speed 数值 [0.1,8]，
            -- 未知键 400。跨字段语义（互斥 / deterministic 拒 speed != 1）留在
            -- sim_clock::applySimControl：那是纯逻辑、也是单测判据，schema 只管字段形状。
            request = { fields = {
                { name = "paused", kind = "boolean",
                  error = "'paused' must be a boolean" },
                { name = "step", kind = "integer", min = 1, max = 10000,
                  error = "'step' must be an integer in [1, 10000]" },
                { name = "speed", kind = "number", min = 0.1, max = 8,
                  error = "'speed' must be a number in [0.1, 8]" },
            } },
            response = { fields = {
                { name = "ok", kind = "boolean", note = "恒 true" },
                { name = "state", kind = "object", shape = "simControlState",
                  note = "编辑后的状态（读回自证；被拒时无此段，走统一错误体）" },
            } },
        },
        {
            id = "quit", method = "POST", path = "/quit", timeout_ms = 2000,
            summary = "置 AppExit = 下个帧边界干净退出（自动化测试收尾用）",
            -- 无 request 段 = **一个字段都不收**：POST 带任何键都算未知字段 → 400。
            -- 调用方发的都是空对象（`{}` 或无 body），不受影响。
            response = { fields = {
                { name = "ok", kind = "boolean", note = "恒 true（应答先兑现再置位，本帧 HTTP 线程仍拿得到 200）" },
                { name = "frame", kind = "uint32", note = "收单时刻的帧计数（进程在**下个**帧边界退出）" },
            } },
        },
    },

    -- ── 共享响应子结构（批 3）─────────────────────────────────────────────────────────
    -- 被 response.fields 的 shape 键引用；md 参考把每个结构只渲染一次。
    -- 字段清单出处 = 拼装该结构的函数本体（camera → rpcCameraPoseJson，
    -- statePage/stateRender/stateGraph → rpcHandleState + rpcEntriesJson）。
    shapes = {
        {
            name = "simScheduleEntry",
            note = "一帧的调度记录。时间线的步区间 = stepIndex - steps + 1 .. stepIndex（steps=0 时为空区间）",
            fields = {
                { name = "frame", kind = "uint32", note = "绝对帧号（0 起，与 /shot manifest 的 frame 同口径）" },
                { name = "stepIndex", kind = "number",
                  note = "u64：本帧执行完后的已步数；JSON number 承载，消费方按 64 位整数读，勿当浮点" },
                { name = "steps", kind = "uint32", note = "本帧实际执行的固定步数（0 = 没跨步）" },
                { name = "dropped", kind = "uint32", note = "本帧丢掉的整步（realtime 超追步上限才非 0）" },
            },
        },
        {
            name = "simControlState",
            note = "会话控制状态（debug_rpc_sim::simControlStateJson）。会话级、不写项目文件；进程重启回默认 running / 1.0 / 0。GET 与 POST 共用同一份投影。",
            fields = {
                { name = "frame", kind = "uint32", note = "装配态帧计数（收单时刻，纯观测）" },
                { name = "mode", kind = "string", note = "sim.lua 的时钟策略：realtime | deterministic；与 SimControl 构造时钉死的同一枚" },
                { name = "paused", kind = "boolean", note = "true = 每帧 0 步（除非有排队单步）；表现层 dtSeconds=0，鼠标视角仍事件驱动" },
                { name = "speed", kind = "number", note = "只 realtime 消费；deterministic 恒视作 1（写非 1 值返回 400）" },
                { name = "pendingSteps", kind = "uint32", note = "排队单步数；每帧消费 1 步，恢复运行时清零" },
                { name = "stepIndex", kind = "number",
                  note = "u64：调度环最后一条的步号（环空 = 0）；JSON number 承载，消费方按 64 位整数读，勿当浮点" },
            },
        },
        {
            name = "camera",
            note = "相机姿态快照（rpcCameraPoseJson）。角度一律度（同 camera.lua 的 fovDegrees 语义）。生效字段随 mode 而异：trackball 看 position/target/up，fps 看 position/yaw/pitch，另一组照样回显（fps 下 target 经 cameraAimAt 与 yaw/pitch 保持一致）",
            fields = {
                { name = "mode", kind = "string", note = "trackball | fps" },
                { name = "position", kind = "vec3" },
                { name = "target", kind = "vec3" },
                { name = "up", kind = "vec3" },
                { name = "yawDegrees", kind = "number" },
                { name = "pitchDegrees", kind = "number" },
                { name = "fovDegrees", kind = "number" },
            },
        },
        {
            name = "stateRender",
            note = "像素口径（批 14.3：像素类判据读的是后缓冲截图，renderScale ≠ 1 时画面是内部网格放大来的；三个值都给，工具不必猜换算）",
            fields = {
                { name = "windowWidth", kind = "uint32", note = "窗口物理像素" },
                { name = "windowHeight", kind = "uint32", note = "窗口物理像素" },
                { name = "renderWidth", kind = "uint32", note = "渲染网格像素（= swapchain 尺寸 × scale）" },
                { name = "renderHeight", kind = "uint32", note = "渲染网格像素" },
                { name = "scale", kind = "number", note = "生效的 render_scale" },
                { name = "transparentDraws", kind = "uint32",
                  note = "透明段 draw 条数 = FrameDrawList::calls.size() − transparentStart（段口径单源 = frame_draw_list::segmentSpan 的 transparent 分支）。⚠ **取的是帧边界上 ctx 里那份 FrameDrawList**，而 RPC 的 drain 点在 system 链**之前** ⟹ 第 N 帧的读数 = 第 N−1 帧的段。首帧（frame==1）读到的是装配期 emplace 的默认空列表（恒 0），**不是**「场景没有透明图元」——消费方必须要求 frame ≥ 2（债-134 的 `imgqa blend-lit` 就按这条拒跑）。0-BLEND 场景（出厂 bistro）恒 0" },
            },
        },
        {
            name = "stateGraph",
            note = "渲染图快照（Renderer::graphStatus，现取）",
            fields = {
                { name = "passes", kind = "uint32", note = "当前 desc 里的 pass 数（插拔的直接读数）" },
                { name = "presentPasses", kind = "string[]", note = "当前在场的 pass 名（顺序 = 执行序）" },
                { name = "dynamicPasses", kind = "string[]", note = "在册可开关的 pass 名（调试视图；/pass 已退役，写面走 PUT /graph/state）" },
                { name = "recompiles", kind = "uint32", note = "累计重编译次数（出厂档判据 = 0）" },
                { name = "lastRecompileUs", kind = "number", note = "最近一次重编译耗时（微秒；0 = 还没重编译过）" },
            },
        },
        {
            name = "stateCapabilities",
            note = "渲染能力快照（rpcCapabilitiesJson 拼装，能力观测_plan 批 1）。内容一律从编译产物现算 = 「这一帧实际在画什么」；与 stateGraph 是两个口径（那边读声明 desc()，本段读编译产物，两者只在脏窗口分歧）",
            fields = {
                { name = "frame", kind = "uint32", note = "本快照属于哪一帧（运行期图可被 PUT /graph/state 热插拔，没有帧号无法复现；= 回包顶层 frame，同一次快照）" },
                { name = "dirty", kind = "boolean", note = "true = 声明侧有变更尚未落图（申报后、重编译前，或重编译失败正逐帧重试）——此时 attachments/passes 是执行器当前编译图的读数，声明侧已是另一份" },
                { name = "attachments", kind = "object[]", shape = "capabilityAttachment", note = "编译图附件逐条（顺序 = slot 下标）" },
                { name = "passes", kind = "object[]", shape = "capabilityPass", note = "编译图 pass 逐条（顺序 = 执行序）" },
            },
        },
        {
            name = "stateFsr",
            note = "FSR 生效快照（rpcFsrJson 拼装，能力观测_plan 批 2）。FSR = 图外 compute，编译图里没有它的事实（capabilities 段按 §3.1 只装图事实），故单列一段。gateOpen/temporalConfig = 申报侧（SceneEnv，装配期回填的配置原值）；usable/temporalEffective/render*/upscale*/jitter* = 生效侧（Renderer/FsrUpscaler/SceneEnv 现状）。⚠ 「velocity 附件在图」推不出「FSR 接起来了」——设备轴 shader16 降级档就是反例，两侧必须分开报",
            fields = {
                { name = "gateOpen", kind = "boolean", note = "runtime.lua aa == \"fsr\" 门开（配置事实；与有没有真的接起来无关）" },
                { name = "usable", kind = "boolean", note = "FSR context 真的构造并接进图了（= gateOpen ∧ velocity 在图 ∧ 设备 shader16 ∧ 输入附件齐备；gateOpen ∧ ¬usable = 设备轴降级，原因见启动日志「aa=\"fsr\" 开门但接不起来」行）" },
                { name = "renderWidth", kind = "uint32", optional = true,
                  absentWhen = "usable = false（context 未构造，没有「vendor 实收尺寸」这个事实可报；报 0 会把「没构造」与「构造在 0 宽上」塌成同一个值）",
                  note = "FsrUpscaler 构造/重建时实收的渲染宽（像素；与 render 段 renderWidth 相等是「接线没错」的交叉判据，两条读数来自不同代码路径）" },
                { name = "renderHeight", kind = "uint32", optional = true,
                  absentWhen = "usable = false（同 renderWidth）",
                  note = "vendor 实收渲染高" },
                { name = "upscaleWidth", kind = "uint32", optional = true,
                  absentWhen = "usable = false（同 renderWidth）",
                  note = "vendor 实收上屏宽（= 构造入参 swapchain extent）" },
                { name = "upscaleHeight", kind = "uint32", optional = true,
                  absentWhen = "usable = false（同 renderWidth）",
                  note = "vendor 实收上屏高" },
                { name = "temporalEffective", kind = "boolean", note = "vendor 时域累积历史真的在跑（= usable ∧ 互斥裁决通过；¬usable 恒 false——FSR 没跑就没有时域）" },
                { name = "temporalConfig", kind = "boolean", note = "配置键 fsr.temporal 原值（申报侧；与 temporalEffective 的差 = 「静默换臂」的窗口，判据读生效侧）" },
                { name = "jitterWired", kind = "boolean", note = "Halton 亚像素抖动接进了投影并申报给 FSR（= usable ∧ 配置 fsr.jitter，wireFsrJitter 的裁决结果）" },
                { name = "jitterPhase", kind = "uint32", note = "抖动序列周期（相位计数；0 = 未接。口径 = fsrJitterPhaseCount(渲染宽, 上屏宽)，与 vendor 内部自算的 JitterSequenceLength 必须同值）" },
                { name = "tunables", kind = "object", shape = "stateFsrTunables",
                  note = "阶段 5/3B-2b-1：运行期旋钮（sharpness + 五枚）的**生效值**（来源 = registry ctx 的 FsrTunablesLive 活值载体，与自家上采样 runtime 每帧消费同一份 shared_ptr；缺键 = FsrTuning{} 默认 = vendor 基线）。申报值 = 生效值；usable=false 也恒在（配置/活值事实与 FSR 有没有接起来无关）" },
            },
        },
        {
            name = "stateFsrTunables",
            note = "FSR 六枚运行期旋钮（舞台/字段名与 UpscaleTunables 对齐；配置键为 fsr.tunables 表内 snake_case：sharpness / velocity_factor / reactiveness_scale / shading_change_scale / accumulation_added_per_frame / min_disocclusion_accumulation（表结构可直接序列化/反序列化））。默认值唯一真相源 = FsrTuning 成员初始化（sharpness 0.2 + vendor 基线 1/1/1/1/3/-1/3）",
            fields = {
                { name = "sharpness", kind = "number", note = "RCAS 锐度（配置键 fsr.tunables.sharpness；默认 0.2，合法域 [0,1]；主机 exp2 单源进 rcasConfig，交付默认不变）" },
                { name = "velocityFactor", kind = "number", note = "速度场权重（配置键 fsr.tunables.velocity_factor；vendor configure key FVELOCITYFACTOR，默认 1.0，合法域 [0,1]）" },
                { name = "reactivenessScale", kind = "number", note = "反应性缩放（配置键 fsr.tunables.reactiveness_scale；vendor FREACTIVENESSSCALE，默认 1.0，合法域 ≥ 0）" },
                { name = "shadingChangeScale", kind = "number", note = "明暗变化缩放（配置键 fsr.tunables.shading_change_scale；vendor FSHADINGCHANGESCALE，默认 1.0，合法域 ≥ 0）" },
                { name = "accumulationAddedPerFrame", kind = "number", note = "每帧累积增量（配置键 fsr.tunables.accumulation_added_per_frame；vendor FACCUMULATIONADDEDPERFRAME，默认 1/3，合法域 [0,1]）" },
                { name = "minDisocclusionAccumulation", kind = "number", note = "遮挡下限（配置键 fsr.tunables.min_disocclusion_accumulation；vendor FMINDISOCCLUSIONACCUMULATION，默认 -1/3，合法域 [-1,1]）" },
            },
        },
        {
            name = "capabilityAttachment",
            note = "能力段的一条附件（来源 = CompiledRenderGraph::attachments；名单唯一来自图，rtBuilt 只是逐个问缓存，缓存不反向提供名单）",
            fields = {
                { name = "name", kind = "string", note = "附件名（= RT 缓存的键；/shot 的 attachment 按它寻址）" },
                { name = "kind", kind = "string", note = "swapchain | depth | offscreen | depthOffscreen | buffer（拼写 = Knodax::kindName(RgAttachmentKind) 枚举名，不是 Lua 配置词表）" },
                { name = "format", kind = "string", note = "声明拼写原样：『inherit』（随 swapchain/depth 现有格式）或具名格式词（rgba16_sfloat 等）；解析后的 vk::Format 是另一件事，本段不报" },
                { name = "width", kind = "uint32", note = "宽（像素）：图属 RT = resolvedRtExtent（独立 extent 优先，跟随档 = 渲染网格 × extentScale，与执行器同一函数）；swapchain/depth = 渲染网格；buffer 档无图像尺寸恒 0" },
                { name = "height", kind = "uint32", note = "高（像素），口径同 width" },
                { name = "rtBuilt", kind = "boolean", optional = true,
                  absentWhen = "kind ∈ swapchain | depth | buffer（这三档不占 RT 缓存，没有『建没建』可问）",
                  note = "这张 RT 今天实际建了没有 = RenderTargetCache 活动表在不在（稳态图内图属 RT 每帧 ensure，应 true；false = 首帧前或退役窗口）" },
                { name = "reserved", kind = "boolean", optional = true,
                  absentWhen = "false（只有预规划占位且本帧没有任何 pass 引用时出现）",
                  note = "S4.5：运行期资源表预建的附件占位。工具的门关判据必须忽略它——资源常驻不等于特性开启；一旦被某个 pass 引用，编译会把本字段去掉" },
            },
        },
        {
            name = "capabilityPass",
            note = "能力段的一条 pass（来源 = CompiledRenderGraph::passes，不是 desc()——两来源的分歧只有脏窗口可观测，机器判据 = tests/test_rpc_capabilities.cppm 的脏窗口用例）",
            fields = {
                { name = "name", kind = "string", note = "pass 名" },
                { name = "kind", kind = "string", note = "drawMesh | blit | drawLight（拼写 = kindName(RgPassKind) 枚举名；Lua 配置表里 drawMesh 档拼 draw，那是配置别名，不是本表）" },
                { name = "state", kind = "string", note = "动态状态名（同时是 ShaderRegistry 固定条目名）；blit 档恒空串（blit 无动态状态）" },
                { name = "entryState", kind = "string", optional = true,
                  absentWhen = "空（基础条目：条目名 = state）",
                  note = "S4.5：条目变体名（如 tonemap_taa / taa_ssr）。执行器用 state 取动态状态、用 entryState 取全屏条目；两者分开是为了不让 StateKit/图外锚点认识每个变体名" },
                { name = "order", kind = "uint32", note = "执行序 = 编译产物下标（骨架版编译器不重排、不消除死 pass）" },
            },
        },
        {
            name = "decorateDiff",
            note = "一次 /decorate 尝试前后的能力快照差异（能力观测批 4）。名单来源 = CompiledRenderGraph（与 stateCapabilities 同一口径 = 「这一帧实际在画什么」），不是 desc()。del 成功时 disappearedAttachments **恒空**是既有语义：附件不跟着 pass 撤（构造期缓存 slot 的模块在那儿），留孤儿 RT 不改任何 pass 的命令数——append-only 这个事实的观测面就在这一列",
            fields = {
                { name = "appearedPasses", kind = "string[]", note = "尝试后新增的 pass 名（按执行序）" },
                { name = "disappearedPasses", kind = "string[]", note = "尝试后消失的 pass 名（按尝试前执行序）" },
                { name = "appearedAttachments", kind = "string[]", note = "尝试后新增的附件名（按 slot 序）" },
                { name = "disappearedAttachments", kind = "string[]", note = "尝试后消失的附件名（今天结构性恒空，见 note 头）" },
            },
        },
        {
            name = "statePage",
            note = "一个参数页。粗粒度登记（docs/rpc_单源_plan.md §1「三条边界」第一条）：entries 的细目归 param_semantics 生成管线与面板控件，本表不抄 label 词表",
            fields = {
                { name = "name", kind = "string", note = "页名（/param 的 page 字段的寻址值）" },
                { name = "entries", kind = "json",
                  note = "条目数组，元素形状随 kind ∈ slider | int | color | drag3 | text 而异（text 无 label；min/max/speed 随 kind 出现与否）；value 经条目 get 回调现读源头 = 当前真实值（判据本体 = rpcEntriesJson）" },
            },
        },
        -- ── S5a-4 图编辑四路由的共享子结构 ─────────────────────────────────────────────
        -- 字段拼装唯一出处 = kdx/frame/debug/debug_rpc_graph.cppm（本段是文档面，C++ 不消费）；
        -- 拒绝码 / 状态 / 代价 / 能力键 / 归属的字符串一律取既有 name 函数，不在这里抄词表。
        {
            name = "rgRefusal",
            note = "结构化拒绝（RgRefusal）。code 用 refusalCodeName，none = \"none\"；四个字段恒在",
            fields = {
                { name = "code", kind = "string", note = "拒绝码可读名（unknown-slot / capability-missing / compile-failed …）" },
                { name = "feature", kind = "string", note = "哪个特性/槽" },
                { name = "anchor", kind = "string", note = "哪个能力/依赖没命中" },
                { name = "message", kind = "string", note = "一句人话 + 怎么修" },
            },
        },
        {
            name = "rgSnapshot",
            note = "committed 图快照（RgGraphSnapshot）；trial 不改它，但 lastTrialNs 会更新",
            fields = {
                { name = "stateHash", kind = "string", note = "rgStateHash(意图 + 能力 + 解析) 的 16 位十六进制" },
                { name = "revision", kind = "uint32", note = "提交修订号（trial 不动，S5a 恒 1）" },
                { name = "pendingEdits", kind = "uint32", note = "队列中未 drain 的条数" },
                { name = "lastTrialNs", kind = "number", note = "最近一次 trial 的 CPU 耗时（纳秒；0 = 还没有）" },
                { name = "passCount", kind = "uint32", note = "基线图 pass 数" },
                { name = "attachmentCount", kind = "uint32", note = "基线图附件数" },
                { name = "dirty", kind = "boolean", note = "pendingEdits > 0" },
                { name = "activeGraphHash", kind = "string", note = "rgActiveGraphHash(committedDesc)，16 位十六进制" },
                { name = "attachmentTableHash", kind = "string", note = "rgAttachmentTableHash(committedDesc)，16 位十六进制" },
            },
        },
        {
            name = "rgParam",
            note = "一个节点参数值（RgParamValue）。number/boolean/text 按 schema 类型恰好一项有意义，其余回显默认值",
            fields = {
                { name = "name", kind = "string", note = "参数名" },
                { name = "number", kind = "number", note = "integer/floating 值（其余档恒 0）" },
                { name = "boolean", kind = "boolean", note = "boolean 值（其余档恒 false）" },
                { name = "text", kind = "string", note = "enumeration 值（其余档恒空串）" },
            },
        },
        {
            name = "rgDiff",
            note = "trial 相对基线的按序差（RgGraphDiff）：pass 按执行序、附件按 slot 序；三段变化只比两侧都有的对象",
            fields = {
                { name = "appearedPasses", kind = "string[]", note = "trial 后新增的 pass 名" },
                { name = "disappearedPasses", kind = "string[]", note = "trial 后消失的 pass 名" },
                { name = "appearedAttachments", kind = "string[]", note = "trial 后新增的附件名" },
                { name = "disappearedAttachments", kind = "string[]", note = "trial 后消失的附件名" },
                { name = "redirectChanges", kind = "object[]", shape = "rgRedirectChange", note = "同名 pass 输入按位改道（长度差不算）" },
                { name = "storeOpChanges", kind = "object[]", shape = "rgStoreOpChange", note = "同名输出附件 storeOp 变化；输入侧不比" },
                { name = "reservedChanges", kind = "object[]", shape = "rgReservedChange", note = "同名附件 reserved 占位变化" },
                { name = "stateHashBefore", kind = "string", note = "committed 状态哈希" },
                { name = "stateHashAfter", kind = "string", note = "trial 状态哈希（被拒 = 与 before 相等）" },
                { name = "activeGraphHashBefore", kind = "string", note = "committed 活动图哈希（16 位十六进制）" },
                { name = "activeGraphHashAfter", kind = "string", note = "trial 活动图哈希（被拒 = 与 before 相等）" },
                { name = "attachmentTableHashBefore", kind = "string", note = "committed 附件表哈希（16 位十六进制）" },
                { name = "attachmentTableHashAfter", kind = "string", note = "trial 附件表哈希（被拒 = 与 before 相等）" },
            },
        },
        {
            name = "rgRedirectChange",
            note = "一条输入附件被改道（RgRedirectChange）：index = 输入列表下标",
            fields = {
                { name = "pass", kind = "string", note = "pass 名（两侧都存在）" },
                { name = "index", kind = "uint32", note = "输入列表下标" },
                { name = "before", kind = "string", note = "改道前的输入附件名" },
                { name = "after", kind = "string", note = "改道后的输入附件名" },
            },
        },
        {
            name = "rgStoreOpChange",
            note = "一条同名输出附件的 storeOp 变化（RgStoreOpChange）：before/after 为可读名",
            fields = {
                { name = "pass", kind = "string", note = "pass 名（两侧都存在）" },
                { name = "attachment", kind = "string", note = "输出附件名（两侧同名）" },
                { name = "before", kind = "string", note = "store | dontCare" },
                { name = "after", kind = "string", note = "store | dontCare" },
            },
        },
        {
            name = "rgReservedChange",
            note = "一个同名附件的 reserved 占位变化（RgReservedChange）",
            fields = {
                { name = "attachment", kind = "string", note = "附件名（两侧同名）" },
                { name = "before", kind = "boolean", note = "改道前的 reserved" },
                { name = "after", kind = "boolean", note = "改道后的 reserved" },
            },
        },
        {
            name = "rgResolutionEntry",
            note = "一条语义槽的解析结果（RgResolution）。status 写 resolved / unavailable 的可读名，不写数字",
            fields = {
                { name = "intentSlot", kind = "string", note = "来源语义槽 id" },
                { name = "implementationSlot", kind = "string", note = "技术实现组 id" },
                { name = "implementation", kind = "string", note = "解析出的实现 id（unavailable 时空串）" },
                { name = "status", kind = "string", note = "resolved | unavailable（穷尽 switch 的可读名）" },
                { name = "switchCost", kind = "string", note = "switchCostName：hot | graph | device | reload" },
                { name = "refusal", kind = "object", shape = "rgRefusal", note = "为什么不可用（可用时 none）" },
                { name = "overrideRefusal", kind = "object", shape = "rgRefusal", note = "会话 override 被拒的原因（无 override = none）" },
            },
        },
        {
            name = "rgFeatureEntry",
            note = "特性报告一条（RgFeatureReportEntry）：面板据此显示 active / 灰掉 / 不可用 / 未知",
            fields = {
                { name = "id", kind = "string", note = "特性/实现 id" },
                { name = "status", kind = "string", note = "featureStatusName：active | inactive | unavailable | unknown" },
                { name = "legacy", kind = "boolean", note = "是否尚未迁移到逐名 provides" },
                { name = "refusal", kind = "object", shape = "rgRefusal", note = "不可用原因（其余档 none）" },
            },
        },
        {
            name = "rgProvenanceEntry",
            note = "一个 pass / 附件的归属（RgProvenanceEntry）",
            fields = {
                { name = "name", kind = "string", note = "pass / 附件名" },
                { name = "owner", kind = "string", note = "base | feature | unknown（穷尽 switch 的可读名）" },
                { name = "feature", kind = "string", note = "owner = feature 时的特性 id（其余空串）" },
                { name = "reserved", kind = "boolean", note = "S4.5 资源表预建占位（可能在场但没有被 pass 引用）" },
            },
        },
        {
            name = "rgProvenance",
            note = "归属表（RgProvenance）：每个 pass / 附件都要有主；unknownCount 必须为 0",
            fields = {
                { name = "unknownCount", kind = "uint32", note = "unknown 的 pass + 附件数" },
                { name = "passes", kind = "object[]", shape = "rgProvenanceEntry", note = "按 pass 执行序" },
                { name = "attachments", kind = "object[]", shape = "rgProvenanceEntry", note = "按附件 slot 序" },
            },
        },
        {
            name = "rgCatalogChoice",
            note = "一个语义档与它的候选实现（RgIntentChoice）",
            fields = {
                { name = "choice", kind = "string", note = "语义档名（艺术编辑器可见）" },
                { name = "implementations", kind = "string[]", note = "候选实现 id（按优先序）" },
            },
        },
        {
            name = "rgCatalogIntent",
            note = "艺术语义槽的目录条目（RgIntentSlot）",
            fields = {
                { name = "id", kind = "string", note = "语义槽 id" },
                { name = "implementationSlot", kind = "string", note = "对应的技术实现组 id" },
                { name = "defaultChoice", kind = "string", note = "启动缺省语义档" },
                { name = "choices", kind = "object[]", shape = "rgCatalogChoice", note = "语义档 → 候选实现" },
            },
        },
        {
            name = "rgCatalogImplSlot",
            note = "技术实现组的目录条目（RgImplementationSlot）",
            fields = {
                { name = "id", kind = "string", note = "实现组 id" },
                { name = "defaultAlternative", kind = "string", note = "启动缺省替代项" },
                { name = "alternatives", kind = "string[]", note = "替代项 feature id（按显示序）" },
            },
        },
        {
            name = "rgCapability",
            note = "一项设备/装配能力（key = capabilityKeyName，available = 是否可用）",
            fields = {
                { name = "key", kind = "string", note = "能力键可读名（rayTracing / accelerationStructure / …）" },
                { name = "available", kind = "boolean", note = "是否可用" },
            },
        },
        {
            name = "rgResidency",
            note = "一项本次装配的常驻资源（key = residencyKeyName，available = 这次装配有没有真建好）",
            fields = {
                { name = "key", kind = "string", note = "常驻键可读名（taaChain / tlas / fsrModule / …）" },
                { name = "available", kind = "boolean", note = "本次装配是否已建好" },
            },
        },
        {
            name = "rgState",
            note = "艺术意图（RgGraphState）：只有语义档 + 参数 + 正交开关，**不含实现 id**",
            fields = {
                { name = "preset", kind = "string", note = "base 预设名" },
                { name = "intent", kind = "object[]", shape = "rgIntentSlotState", note = "语义槽状态（持久）" },
                { name = "orthogonal", kind = "object[]", shape = "rgFeatureState", note = "正交特性状态（diagnostics.* 为例外，不落盘）" },
            },
        },
        {
            name = "rgIntentSlotState",
            note = "一条语义槽的持久状态（RgIntentSlotState）",
            fields = {
                { name = "slot", kind = "string", note = "语义槽 id" },
                { name = "choice", kind = "string", note = "语义档名（不是实现 id）" },
                { name = "params", kind = "object[]", shape = "rgParam", note = "节点/槽参数值" },
            },
        },
        {
            name = "rgFeatureState",
            note = "一条正交特性的持久状态（RgFeatureState）",
            fields = {
                { name = "id", kind = "string", note = "正交特性 id" },
                { name = "enabled", kind = "boolean", note = "开关" },
                { name = "params", kind = "object[]", shape = "rgParam", note = "参数值" },
            },
        },
        {
            name = "rgOverride",
            note = "会话级实现组覆盖（RgResolutionOverride）：不改状态、不落盘",
            fields = {
                { name = "implementationSlot", kind = "string", note = "实现组 id" },
                { name = "implementation", kind = "string", note = "想切的实现 id" },
            },
        },
    },
}
