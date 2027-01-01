module;
// Vulkan C API（dev-only 夹具先例 = third_party/fsr/smoke/fsr_oracle.cpp：直接吃 C API +
// 极简设备/命令脚手架；本夹具不链 vendor 库、不调用 vendor 代码，不进交付路径）。
#include <vulkan/vulkan.h>

// fsr_own_oracle —— 阶段 3 小步 E 的 **dev-only GPU oracle 夹具**（EXCLUDE_FROM_ALL，
// 要真设备；交付 kdx 模块零 oracle 名字/符号）。
//
// ## 它回答的问题
//
// 在**同一台 GPU、同一输入/场景/参数**上，用**自家 shader SPV**（`build/kdx/generated_shaders/
// upscale_*.comp.spv`，fp32 非 LUT 排列）+ 自家 `upscale_types/upscale_params/upscale_tables/
// upscale_actions` 的常量生产/清值决策/相位绑定，按 `planUpscaleOwn` 的 8 pass 顺序跑一遍，
// 产出**与阶段 2 vendor 夹具同 schema（`fsr-oracle-v1`）的 manifest + KDXRAW01 raw**，
// 供 `imgqa fsr-oracle` 直接与 `build/fsr_oracle_fp32`（vendor fp32 非 LUT 参考表）对拍。
//
// 当前接入全部 8 个 pass 的数学（`prepare_inputs` / `luma_pyramid` /
// `shading_change_pyramid` / `shading_change` / `prepare_reactivity` / `luma_instability` /
// `accumulate_sharpen` / `rcas`，A1/A0 逐位目标）；`final/shared.upscaling_output` 亦为 A1。
// clear-state 快照来自真实 GPU 清值命令（与 vendor 清值路径同值，A0 档逐位）。
// UNVERIFIED 分档语义仍保留（未来未实现层由 imgqa 显式 SKIP、不计 PASS）。
//
// ## 场景/输入同源
//
// 与 `third_party/fsr/smoke/fsr_oracle.cpp` 同源：`contract_probe` / `spatial_static` /
// `spatial_moving` / `temporal_smoke` / `temporal_multi` 的合成 color/depth/motion 字节（同 SHA）、
// 320×180/640×360、固定 `frameTimeDelta = 16.6f`、jitter/reset 语义一致；temporal_smoke 跑 2 帧
// （frame0 reset、frame1 非 reset/奇相位）dump 第 2 帧；temporal_multi 跑 7 帧（frame0 reset、
// frame1..6 非 reset、同 jitter）dump 第 7 帧（frameIndex 6），让 prepare_reactivity 的
// accumulation 跨帧累积 >0.9 并触发 luma_instability 内层分支。每场景独立跑 run1/run2 并
// 逐文件比较（两跑逐字节自检）。
//
// ## 用法
//
//   fsr_own_oracle [--out DIR] [--device all|IDX|SUBSTR] [--scenario all|NAME]
//                  [--render WxH] [--shader-dir DIR] [--precision fp32|fp16]
//   fsr_own_oracle --tbptt --dataset DIR --window K --burnin B --sharpness S
//                  [--lambda L] [--ablate NAME] [--fixed-prev-out RAW] [--verify-replay]
//                  [--diagnostics] [--dump-dir DIR] [--memory-probe WxH] --out JSON
//                  （阶段 4 切片 3b 离线 TBPTT 执行器，见 tbptt.cppm 头注释/K 槽状态缓存合同）
//   fsr_own_oracle --train --data-root DIR --split SPLIT.json --window K --burnin B
//                  --optimizer sgd|adam --lr LR [--steps N | --epochs E]
//                  --candidate-out OUT.lua [--checkpoint-in/--checkpoint-out FILE]
//                  [--init-param key=value] [--loss l2_temporal] [--temporal-weight 0.05]
//                  [--grad-clip T] [--min-grad-norm T] [--ablate NAME]
//                  [--eval-dump DIR] [--eval-only] --out JSON
//                  （阶段 4 切片 4 离线序列训练循环 + 首次自动调参闭环，见 train.cppm 头注释）
//
// 产物：`<out>/<deviceDir>/<scenario>/run{1,2}/manifest.json` + `raw_*.bin`，
// `<out>/devices.json`。不进 `just build`；`just fsr-own-oracle-gpu` 显式构建并运行。
//
// This file is part of the Knodax upscaler contract (阶段 3 自家上采样实现).
// Pass/resource/action tables and dispatch description derive from FidelityFX SDK v1.1.4
// (commit c6efa6b) FSR3-upscaler (via `upscale_types/upscale_params/upscale_tables`).
//
// Copyright (C) 2024 Advanced Micro Devices, Inc.
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in
// all copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
// THE SOFTWARE.
export module fsr_own_oracle;

import kdxstd;
import file_io;
import kdxglm;
import upscale_types;
import upscale_params;
import upscale_tables;
import upscale_actions;
import upscale_trainable_params;  // 阶段 3B-1：UpscaleTrainableParams 打包/字节数（生成契约）
import compute_push_types_generated;
import compute_bindings_generated;
import fsr_own_oracle_common;
import fsr_own_oracle_gpu;
import fsr_own_oracle_forward;
import fsr_own_oracle_tbptt;
import fsr_own_oracle_train;

namespace Knodax {
namespace {

uint32_t parseU32(const char* s)
{
	uint32_t v = 0;
	if (s == nullptr)
		return 0;
	for (; *s >= '0' && *s <= '9'; ++s)
		v = v * 10u + static_cast<uint32_t>(*s - '0');
	return v;
}

// ── 场景/输入（同源 = vendor oracle）─────────────────────────────────────────────────
struct ScenarioCfg {
	const char* name;
	bool nonBitExact;
	OwnInputMode mode;
	float jitterX;
	float jitterY;
	int frames;
	int dumpFrame;
};

std::vector<ScenarioCfg> allScenarios()
{
	// 与 vendor `fsr_oracle.cpp::allScenarios()` 同源（帧数/dump 帧/reset 语义逐条同）：
	// spatial_* 单帧（reset=frame==0）；temporal_smoke 2 帧（frame0 reset、frame1 非 reset，
	// dump 第 2 帧 = frameIndex 1 / 奇相位 / previousFrame* 携带上帧）；temporal_multi 7 帧
	// （frame0 reset、frame1..6 非 reset，dump 第 7 帧 frameIndex 6；同 Temporal 输入/jitter，
	// accumulation 跨帧累积 >0.9、luma_instability 内层分支/4 帧历史相似度实际执行）。
	return {
		{"contract_probe", false, OwnInputMode::ContractProbe, 0.0f, 0.0f, 1, 0},
		{"spatial_static", false, OwnInputMode::Static, 0.25f, -0.25f, 1, 0},
		{"spatial_moving", false, OwnInputMode::Moving, 0.25f, -0.25f, 1, 0},
		{"temporal_smoke", true, OwnInputMode::Temporal, 0.25f, -0.25f, 2, 1},
		{"temporal_multi", true, OwnInputMode::Temporal, 0.25f, -0.25f, 7, 6},
	};
}

UpscaleDispatchDesc makeScenarioDispatch(const ScenarioCfg& scn, uint32_t renderW,
	uint32_t renderH, uint32_t upscaleW, uint32_t upscaleH, bool reset)
{
	UpscaleDispatchDesc d{};
	d.jitterOffset[0] = scn.jitterX;
	d.jitterOffset[1] = scn.jitterY;
	d.motionVectorScale[0] = 1.0f;
	d.motionVectorScale[1] = 1.0f;
	d.frameTimeDelta = 16.6f;
	d.preExposure = 1.0f;
	d.cameraNear = 0.1f;
	d.cameraFar = 1000.0f;
	d.cameraFovAngleVertical = 1.0f;
	d.viewSpaceToMetersFactor = 0.0f;
	d.renderSize = UpscaleExtent{renderW, renderH};
	d.upscaleSize = UpscaleExtent{upscaleW, upscaleH};
	d.flags = 0u;
	d.reset = reset;
	return d;
}

/** 一帧的 8 个 pass（按表序）：清值 + 自屏障 + dispatch；capture=true 时抓 A0/A1 快照。 */
void runPassesForFrame(RunState& s, const UpscaleFrame& frame, bool firstExecution,
	bool capture, const std::vector<OwnAttachmentMeta>& metas,
	std::vector<std::optional<std::vector<uint8_t>>>& snapshots,
	const std::vector<PassGpu>& gpu)
{
	VkCtx& c = *s.c;
	const auto passes = upscalePassSpecs();
	const auto findMetaFor = [&](const char* passLabel, int32_t phys, uint32_t mip,
							   const char* criterion) -> size_t {
		for (size_t i = 0; i < metas.size(); ++i) {
			const auto& m = metas[i];
			if (m.pass == passLabel && m.physBinding == phys && m.mip == mip
				&& m.criterion == criterion)
				return i;
		}
		throw std::runtime_error(std::string("fsr_own_oracle: 找不到附件 meta ")
			+ passLabel + "/" + std::to_string(phys) + "@" + std::to_string(mip));
	};
	for (const auto& ps : passes) {
		const UpscalePass pass = ps.pass;
		const std::string label = ownPassLabel(pass);
		const size_t pidx = static_cast<size_t>(pass);
		const UpscalePassDispatch groups = frame.dispatch[pidx];
		// ① owning pass 的 dispatch 前清值（纯逻辑 = upscale_actions）
		const auto clearOps = upscaleClearOpsForPass(pass, frame.parity, firstExecution,
			frame.resetAccumulation, /*depthInverted=*/false);
		issueClears(s, clearOps);
		if (capture) {
			// 清值后、dispatch 前的 clear-state 快照（A0；同 vendor 在 clear job 后抓）
			std::vector<int32_t> clearedTargets;
			for (const auto& op : clearOps)
				clearedTargets.push_back(static_cast<int32_t>(op.target));
			for (size_t i = 0; i < metas.size(); ++i) {
				const auto& m = metas[i];
				if (m.criterion != "clear-state" || snapshots[i].has_value())
					continue;
				if (std::any_of(clearedTargets.begin(), clearedTargets.end(),
						[&](int32_t t) { return t == m.physBinding; }))
					snapshots[i] = readBackMip(c, s.images[static_cast<size_t>(m.physBinding)],
						m.mip);
			}
		}
		// ② dispatch
		dispatchOnePass(s, gpu[pidx], pass, frame, groups);
		if (!capture)
			continue;
		// ③ dispatch 后内容快照（本 pass 的 UAV 绑定序）
		for (const auto& uv : ps.uav) {
			const bool isSpd = uv >= UpscaleBinding::spdMipsLevel0
				&& uv <= UpscaleBinding::spdMipsLevel5;
			const int32_t phys = upscaleResolveBindingId(uv, false, frame.parity);
			const uint32_t mip = isSpd
				? static_cast<uint32_t>(static_cast<int32_t>(uv)
					- static_cast<int32_t>(UpscaleBinding::spdMipsLevel0))
				: 0u;
			const size_t mi = findMetaFor(label.c_str(), phys, mip, "content");
			if (!snapshots[mi].has_value())
				snapshots[mi] = readBackMip(c, s.images[static_cast<size_t>(phys)], mip);
		}
	}
	if (!capture)
		return;
	// ④ final 共享图（帧后回读）
	for (size_t i = 0; i < metas.size(); ++i) {
		const auto& m = metas[i];
		if (m.pass != "final") continue;
		if (!snapshots[i].has_value())
			snapshots[i] = readBackMip(c, s.images[static_cast<size_t>(m.physBinding)], m.mip);
	}
}

bool runScenarioOnce(VkCtx& c, const ScenarioCfg& scn, uint32_t renderW, uint32_t renderH,
	uint32_t upscaleW, uint32_t upscaleH, const OwnDeviceFacts& devFacts,
	const std::string& shaderDir, const std::string& outDir, const std::string& scenarioName,
	bool fp16)
{
	const auto resources = upscaleResourceSpecs();
	const UpscaleExtent maxRender{renderW, renderH};
	const UpscaleExtent maxUpscale{upscaleW, upscaleH};

	RunState s;
	s.c = &c;
	const auto cleanup = [&]() {
		for (auto& im : s.images) destroyImage(c, im);
		destroyImage(c, s.colorImg);
		destroyImage(c, s.depthImg);
		destroyImage(c, s.motionImg);
		if (s.linearSampler != VK_NULL_HANDLE)
			vkDestroySampler(c.device, s.linearSampler, nullptr);
		s.linearSampler = VK_NULL_HANDLE;
		destroyHostBuffer(c, s.trainableParams);
	};
	try {
		// 23 枚自家资源（格式/extent/mip 唯一来源 = upscale_tables）
		for (const auto& spec : resources) {
			const UpscaleExtent ext = upscaleResolveResourceExtent(spec, maxRender, maxUpscale);
			const uint32_t mips = upscaleResolveResourceMipCount(spec, ext);
			const int32_t id = static_cast<int32_t>(spec.binding);
			if (id < 0 || static_cast<size_t>(id) >= s.images.size())
				throw std::runtime_error("fsr_own_oracle: 资源 binding 越界");
			Image& im = s.images[static_cast<size_t>(id)];
			createImage(c, im, ext.width, ext.height, vkFormatOfTag(spec.formatTag), mips);
			im.tag = spec.formatTag;
			im.bpp = ownFormatBpp(spec.formatTag);
		}
		// 外部输入（同 vendor 合成输入）
		const std::vector<uint8_t> colorBytes = ownMakeColor(renderW, renderH, scn.mode);
		const std::vector<uint8_t> depthBytes = ownMakeDepth(renderW, renderH, scn.mode);
		const std::vector<uint8_t> motionBytes = ownMakeMotion(renderW, renderH, scn.mode);
		createImage(c, s.colorImg, renderW, renderH, VK_FORMAT_R16G16B16A16_SFLOAT, 1);
		s.colorImg.tag = "rgba16_sfloat";
		s.colorImg.bpp = 8;
		createImage(c, s.depthImg, renderW, renderH, VK_FORMAT_R32_SFLOAT, 1);
		s.depthImg.tag = "r32_sfloat";
		s.depthImg.bpp = 4;
		createImage(c, s.motionImg, renderW, renderH, VK_FORMAT_R16G16_SFLOAT, 1);
		s.motionImg.tag = "rg16_sfloat";
		s.motionImg.bpp = 4;
		uploadImage(c, s.colorImg, colorBytes);
		uploadImage(c, s.depthImg, depthBytes);
		uploadImage(c, s.motionImg, motionBytes);
		clearAllResources(s);
		s.linearSampler = createVendorLinearClampSampler(c);
		s.trainableParams = createHostBuffer(c,
			static_cast<VkDeviceSize>(upscaleTrainableParamsBytes()),
			VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);

		// 常量/相位/组数生产 = 自家 upscale_params 单源（与引擎 buildFrameIfNeeded 同输入）
		const uint32_t contextFlags = static_cast<uint32_t>(UpscaleContextFlag::highDynamicRange)
			| static_cast<uint32_t>(UpscaleContextFlag::debugChecking);
		UpscaleContext ctx = upscaleCreateContext(maxRender, maxUpscale, UpscaleTunables{});

		std::vector<OwnAttachmentMeta> metas;
		std::vector<std::optional<std::vector<uint8_t>>> snapshots;
		UpscaleDispatchDesc dumpDispatch{};
		UpscaleFrame dumpFrame{};
		bool dumpFirstExecution = false;
		bool haveDump = false;

		// 多帧循环（同 vendor：同一 context 逐帧推进；frame0 reset，dump 帧按相位重建 descriptor）
		for (int frameIdx = 0; frameIdx < scn.frames; ++frameIdx) {
			const bool isDump = frameIdx == scn.dumpFrame;
			const UpscaleDispatchDesc d = makeScenarioDispatch(scn, renderW, renderH, upscaleW,
				upscaleH, frameIdx == 0);
			const bool firstExecution = ctx.firstExecution;
			const UpscaleFrame frame = upscaleBuildFrame(ctx, d, contextFlags);
			if (isDump) {
				metas = ownBuildAttachmentMetas(frame, renderW, renderH, upscaleW, upscaleH,
					firstExecution);
				snapshots.assign(metas.size(), std::nullopt);
				dumpDispatch = d;
				dumpFrame = frame;
				dumpFirstExecution = firstExecution;
				haveDump = true;
			}
			// 阶段 3B-1：把本帧 GPU 实际消费值同值写进参数缓冲（与引擎唯一写者同源）。
			const UpscaleTrainableParams params = upscaleTrainableParamsFromFrame(frame);
			std::memcpy(s.trainableParams.mapped, &params,
				static_cast<size_t>(upscaleTrainableParamsBytes()));
			FrameGpu fg = buildFrameGpu(s, frame, shaderDir);
			try {
				runPassesForFrame(s, frame, firstExecution, isDump, metas, snapshots, fg.passes);
				destroyFrameGpu(c, fg);
			} catch (...) {
				destroyFrameGpu(c, fg);
				throw;
			}
		}
		if (!haveDump)
			throw std::runtime_error("fsr_own_oracle: dumpFrame 越出帧数范围");

		// 每个附件都必须有读数（缺 = 抓取面漏了某个 layer，按 meta 名单点名）
		for (size_t i = 0; i < metas.size(); ++i)
			if (!snapshots[i].has_value())
				throw std::runtime_error("fsr_own_oracle: 附件缺快照 " + metas[i].name);

		OwnManifestParams mp;
		mp.device = devFacts;
		mp.scenario = scenarioName;
		mp.nonBitExact = scn.nonBitExact;
		mp.fp16 = fp16;
		mp.dumpFrame = static_cast<uint32_t>(scn.dumpFrame);
		mp.firstExecution = dumpFirstExecution;
		mp.renderW = renderW;
		mp.renderH = renderH;
		mp.upscaleW = upscaleW;
		mp.upscaleH = upscaleH;
		mp.dispatch = dumpDispatch;
		mp.frame = dumpFrame;
		mp.inputs = {
			{"color", "rgba16_sfloat", renderW, renderH, 8, ownSha256Hex(colorBytes)},
			{"depth", "r32_sfloat", renderW, renderH, 4, ownSha256Hex(depthBytes)},
			{"motion", "rg16_sfloat", renderW, renderH, 4, ownSha256Hex(motionBytes)}};
		mp.attachments = metas;
		mp.raws.reserve(metas.size());
		for (size_t i = 0; i < metas.size(); ++i)
			mp.raws.push_back({metas[i].name, *snapshots[i]});
		const bool wrote = ownWriteRunDir(outDir, mp);
		cleanup();
		return wrote;
	} catch (...) {
		cleanup();
		throw;
	}
}

bool compareRunDirs(const std::string& a, const std::string& b, std::string& firstDiff)
{
	std::error_code ec;
	std::map<std::string, std::string> fa, fb;
	for (const auto& e : std::filesystem::directory_iterator(a, ec))
		if (e.is_regular_file())
			fa[e.path().filename().string()] = e.path().string();
	for (const auto& e : std::filesystem::directory_iterator(b, ec))
		if (e.is_regular_file())
			fb[e.path().filename().string()] = e.path().string();
	if (fa.size() != fb.size()) {
		firstDiff = "file count " + std::to_string(fa.size()) + " vs "
			+ std::to_string(fb.size());
		return false;
	}
	for (const auto& [name, pa] : fa) {
		auto it = fb.find(name);
		if (it == fb.end()) {
			firstDiff = "missing in run2: " + name;
			return false;
		}
		auto da = file_io::readBytes(std::filesystem::path(pa));
		auto db = file_io::readBytes(std::filesystem::path(it->second));
		if (!da || !db || *da != *db) {
			firstDiff = "bytes differ: " + name;
			return false;
		}
	}
	return true;
}

struct ParsedArgs {
	std::string outRoot = "build/fsr_oracle_own_gpu";
	std::string devSel = "all";
	std::string scnSel = "all";
	std::string shaderDir = "build/kdx/generated_shaders";
	bool fp16 = false;
	uint32_t renderW = 320;
	uint32_t renderH = 180;
};

ParsedArgs parseArgs(int argc, char** argv)
{
	ParsedArgs a;
	const auto next = [&](int& i, const std::string& flag) -> std::string {
		if (i + 1 >= argc)
			throw std::runtime_error("缺少参数值: " + flag);
		return argv[++i];
	};
	for (int i = 1; i < argc; ++i) {
		const std::string arg = argv[i];
		if (arg == "--out") a.outRoot = next(i, arg);
		else if (arg == "--device") a.devSel = next(i, arg);
		else if (arg == "--scenario") a.scnSel = next(i, arg);
		else if (arg == "--shader-dir") a.shaderDir = next(i, arg);
		else if (arg == "--precision") {
			const std::string v = next(i, arg);
			if (v == "fp32") a.fp16 = false;
			else if (v == "fp16") a.fp16 = true;
			else throw std::runtime_error("--precision 只接受 fp32|fp16: " + v);
		}
		else if (arg == "--render") {
			const std::string v = next(i, arg);
			const auto x = v.find('x');
			if (x == std::string::npos)
				throw std::runtime_error("--render 需 WxH");
			a.renderW = parseU32(v.substr(0, x).c_str());
			a.renderH = parseU32(v.substr(x + 1).c_str());
		} else if (arg == "--help" || arg == "-h") {
			std::cerr << "fsr_own_oracle [--out DIR] [--device all|IDX|SUBSTR] "
						 "[--scenario all|NAME] [--render WxH] [--shader-dir DIR] "
						 "[--precision fp32|fp16]\n";
			throw std::runtime_error("__help__");
		} else {
			throw std::runtime_error("未知参数: " + arg);
		}
	}
	if (a.renderW == 0 || a.renderH == 0)
		throw std::runtime_error("--render 尺寸非法");
	return a;
}

bool isNumeric(const std::string& s)
{
	if (s.empty()) return false;
	for (char ch : s)
		if (ch < '0' || ch > '9') return false;
	return true;
}

int runMain(int argc, char** argv)
{
	// dev-only TBPTT 离线执行器（切片 3b）：同二进制第二模式，入口参数由 tbptt 模块解析。
	for (int i = 1; i < argc; ++i)
		if (std::string_view(argv[i]) == "--tbptt")
			return runTbpttMain(argc, argv);
	// dev-only 离线序列训练循环（切片 4）：第三模式，入口参数由 train 模块解析。
	for (int i = 1; i < argc; ++i)
		if (std::string_view(argv[i]) == "--train")
			return runTrainCli(argc, argv);
	const ParsedArgs args = parseArgs(argc, argv);
	const uint32_t upscaleW = args.renderW * 2;
	const uint32_t upscaleH = args.renderH * 2;
	std::cerr << "[own-oracle] render=" << args.renderW << "x" << args.renderH
			  << " upscale=" << upscaleW << "x" << upscaleH << " out=" << args.outRoot << "\n";

	// 探测实例只枚举物理设备名（真正的设备/validation 在 createDeviceContext 里建）
	VkApplicationInfo probeApp{};
	probeApp.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
	probeApp.pApplicationName = "fsr_own_oracle_probe";
	probeApp.apiVersion = VK_API_VERSION_1_3;
	VkInstanceCreateInfo probeIci{};
	probeIci.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
	probeIci.pApplicationInfo = &probeApp;
	VkInstance probeInstance = VK_NULL_HANDLE;
	checkVk(vkCreateInstance(&probeIci, nullptr, &probeInstance), "vkCreateInstance(probe)");
	uint32_t pc = 0;
	checkVk(vkEnumeratePhysicalDevices(probeInstance, &pc, nullptr), "vkEnumeratePhysicalDevices");
	std::vector<VkPhysicalDevice> pds(pc);
	vkEnumeratePhysicalDevices(probeInstance, &pc, pds.data());
	std::vector<std::string> names(pc);
	for (uint32_t i = 0; i < pc; ++i) {
		VkPhysicalDeviceProperties props{};
		vkGetPhysicalDeviceProperties(pds[i], &props);
		names[i] = props.deviceName;
	}
	vkDestroyInstance(probeInstance, nullptr);

	std::vector<ScenarioCfg> scenarios;
	for (const auto& sc : allScenarios())
		if (args.scnSel == "all" || args.scnSel == sc.name)
			scenarios.push_back(sc);
	if (scenarios.empty())
		throw std::runtime_error("--scenario 没有匹配项");

	std::string devicesJson = "[\n";
	int devicesDone = 0;
	bool determinismFail = false;
	for (uint32_t di = 0; di < pc; ++di) {
		if (args.devSel != "all") {
			if (isNumeric(args.devSel)) {
				if (args.devSel != std::to_string(di)) continue;
			} else if (names[di].find(args.devSel) == std::string::npos) {
				continue;
			}
		}
		VkCtx c{};
		createDeviceContext(c, di);
		VkPhysicalDeviceProperties props{};
		vkGetPhysicalDeviceProperties(c.phys, &props);
		OwnDeviceFacts devFacts;
		devFacts.name = props.deviceName;
		devFacts.vendorId = props.vendorID;
		devFacts.deviceId = props.deviceID;
		devFacts.deviceType = static_cast<uint32_t>(props.deviceType);
		devFacts.apiVersion = props.apiVersion;
		devFacts.driverVersion = props.driverVersion;
		devFacts.vendorIndex = di;

		const std::string deviceRoot = args.outRoot + "/dev" + std::to_string(di) + "_"
			+ ownSanitize(devFacts.name);
		std::string scnRows;
		for (size_t si = 0; si < scenarios.size(); ++si) {
			const auto& scn = scenarios[si];
			const std::string scnRoot = deviceRoot + "/" + scn.name;
			const bool ok1 = runScenarioOnce(c, scn, args.renderW, args.renderH, upscaleW,
				upscaleH, devFacts, args.shaderDir, scnRoot + "/run1", scn.name, args.fp16);
			const bool ok2 = runScenarioOnce(c, scn, args.renderW, args.renderH, upscaleW,
				upscaleH, devFacts, args.shaderDir, scnRoot + "/run2", scn.name, args.fp16);
			if (!ok1 || !ok2)
				throw std::runtime_error("fsr_own_oracle: 写盘失败 " + scnRoot);
			std::string diff;
			const bool same = compareRunDirs(scnRoot + "/run1", scnRoot + "/run2", diff);
			std::cerr << "[own-oracle]   " << scn.name << " two-run bitwise="
					  << (same ? "YES" : "NO");
			if (!same) {
				std::cerr << " (" << diff << ")";
				if (!scn.nonBitExact) determinismFail = true;
			}
			std::cerr << "\n";
			if (si != 0) scnRows += ", ";
			scnRows += "{\"scenario\": " + ownJsonStr(scn.name)
				+ ", \"nonBitExact\": " + (scn.nonBitExact ? "true" : "false")
				+ ", \"deterministic\": " + (same ? "true" : "false") + "}";
		}
		std::cerr << "[own-oracle] device[" << di << "] " << devFacts.name
				  << " validation=" << (c.validation ? "ON" : "OFF") << " vvl_errors="
				  << oracleVvlErrors() << " vvl_warnings=" << oracleVvlWarnings() << "\n";
		if (devicesDone != 0) devicesJson += ",\n";
		devicesJson += "  {\"device\": " + ownJsonStr(devFacts.name)
			+ ", \"vendorId\": " + std::to_string(devFacts.vendorId)
			+ ", \"deviceId\": " + std::to_string(devFacts.deviceId)
			+ ", \"capsOverride\": \"" + (args.fp16 ? "own-fp16-nonlut" : "own-fp32-nonlut") + "\""
			+ ", \"path\": " + ownJsonStr(deviceRoot)
			+ ", \"validation\": " + (c.validation ? "true" : "false")
			+ ", \"scenarios\": [" + scnRows + "]}";
		++devicesDone;
		destroyDeviceContext(c);
	}
	devicesJson += "\n]\n";
	if (devicesDone == 0)
		throw std::runtime_error("fsr_own_oracle: 没有匹配的设备");
	std::error_code ec;
	std::filesystem::create_directories(args.outRoot, ec);
	if (!file_io::writeText(std::filesystem::path(args.outRoot) / "devices.json", devicesJson))
		throw std::runtime_error("fsr_own_oracle: 写 devices.json 失败");
	if (determinismFail) {
		std::cerr << "[own-oracle] FAIL: 纯空间档两跑不逐位一致\n";
		return 1;
	}
	std::cerr << "[own-oracle] PASS（" << devicesDone << " 设备；devices.json = "
			  << args.outRoot << "/devices.json）\n";
	return 0;
}

}  // namespace
}  // namespace Knodax

int main(int argc, char** argv)
{
	try {
		return Knodax::runMain(argc, argv);
	} catch (const std::exception& e) {
		const std::string msg = e.what();
		if (msg == "__help__")
			return 0;
		std::cerr << "[own-oracle] ERROR: " << msg << "\n";
		return 2;
	}
}
