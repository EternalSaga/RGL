module;

#include <slang.h>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

export module slang_reflect;
import kdxfmt;

import kdxstd;
import kdxlogger;

namespace Knodax {

// Slang C API 反射封装（替代 slangc CLI → JSON 中间层）。
// 调研结论见 git:docs/archive/slang_api_reflection_research.md。核心能力：查非资源 struct 的
// 编译器**实际**布局（size/align/字段偏移/字段类型，含跨模块）+ push constant 元素
// struct + 全局资源 binding + 自由函数签名（mathOps，阶段 1 第 4 小步：参数名/类型、
// 返回类型、out/inOut、Differentiable/NoDiff、泛型判据）。flags 与 kdx/CMakeLists.txt SLANG_FLAGS 逐字一致
//（-fvk-use-scalar-layout 是布局关键，经 processCommandLineArguments 原样传入）。

// 单字段：name + C++ 类型 + 编译器实际偏移/尺寸
export struct SlangField {
	std::string name;
	std::string cppType;
	uint32_t offset = 0;
	uint32_t size = 0;
};

// struct 布局（编译器实际算的，非 schema 声明）
export struct SlangStruct {
	std::string name;
	uint32_t size = 0;
	uint32_t align = 0;
	std::vector<SlangField> fields;
};

// 全局资源参数（对应现 JSON descriptorSlots 段，用于 binding 交叉校验）
export struct SlangGlobalParam {
	std::string name;
	uint32_t binding = 0;
	uint32_t space = 0;
	std::string cppType;
	// 读写方向（"read" / "readWrite" / "none" / …，见 accessToString）。
	// 立论：图外 compute 的同步对账要回答「这个 dispatch 会写哪些资源」，而人工申报的
	// 申报者与被判者同源（git:docs/compute_调研.md §7.10）——本字段是那条问题的**独立机器来源**。
	std::string access;
	// 参数类别是否 = descriptor-table-slot（compute-bindings 产物的收录判据）。
	// 🔴 判别子只能走 `getTypeLayout()->getParameterCategory()`，与 queryPushConstParamNames
	// 同一个理由：类型判体（"是不是 ConstantBuffer"）分不开 push 常量块与真 CB。本字段为真
	// 的参数才需要 descriptor heap 映射条目；push constant 由 vkCmdPushDataEXT 自动供给，
	// 给它建映射条目是无意义的（shader.cppm 的 makeMappedCompute 头注释同口径）。
	bool descriptorTableSlot = false;
};

// 入口点反射（compute-push 执行元数据面）：入口名 + stage + compute `numthreads` 三轴。
// 非 compute stage（如 rt_gt 的 raygen `main`）没有 `[numthreads]` ⟹ hasThreadGroup=false，
// 三轴填 0；调用方必须按 stage 判，不许把 0 当默认值用。
export struct SlangEntryPoint {
	std::string name;
	std::string stage;  // "compute" / "raygeneration" / ... / "unknown"
	bool computeStage = false;
	bool hasThreadGroup = false;
	std::array<uint32_t, 3> threadGroup{0u, 0u, 0u};
};

// 自由函数参数（mathOps 反射面）：参数名 + C++ 类型 + out/inOut 修饰符。
// out/inOut 是 Slang `Out`/`InOut` 修饰符的原样转述（见 functionFromReflection）：
// mathOps 只收纯值参数，消费者（reflection_tool mathops）对 out/inOut 直接拒绝。
export struct SlangFunctionParam {
	std::string name;
	std::string cppType;
	bool out = false;
	bool inOut = false;
};

// 自由函数签名（mathOps 反射面）。`returnCppType`/参数的 `cppType` 不可映射时给**空串**
// （复用 typeToCppType 的既有失败口径）——调用方必须失败，不许兜底成别的类型。
export struct SlangFunction {
	std::string name;  // = 调用方传入的查找名（命名空间函数 `ns::fn` 的 getName() 只回短名）
	std::string returnCppType;
	std::vector<SlangFunctionParam> params;
	bool noDiff = false;
	bool differentiable = false;
	// 泛型候选（参数/返回类型是未特化的类型参数，或不可映射且非已知 struct/enum）。
	// 生成期须显式拒绝：泛型函数没有唯一签名，签名对账不能靠猜特化。
	bool generic = false;
};

// SlangResourceAccess → 产物里的人读字符串（口径 → git:docs/compute_调研.md §7.11 的八种声明
// 映射表）。文件内 static：它是本模块的**编码细节**，导出它等于给下游一份第二口径，而下游
// 要判的是「可写集合」——那份集合归 tools/checks/config.py 登记，不在这里复制。
// 🔴 未识别的枚举值落 "unknown"，绝不映射成任何已知值：slang 升级新增 access 种类时，
// "unknown" 在产物里看得见、规则侧按非可写跳过（保守 = 少报同步边，但漂移可归因）；
// 猜成 readWrite 会凭空造边，猜成 read 会静默漏边——两个猜测都比「承认不知道」更坏。
static std::string accessToString(SlangResourceAccess a)
{
	switch (a) {
	case SLANG_RESOURCE_ACCESS_NONE: return "none";
	case SLANG_RESOURCE_ACCESS_READ: return "read";
	case SLANG_RESOURCE_ACCESS_READ_WRITE: return "readWrite";
	case SLANG_RESOURCE_ACCESS_RASTER_ORDERED: return "rasterOrdered";
	case SLANG_RESOURCE_ACCESS_APPEND: return "append";
	case SLANG_RESOURCE_ACCESS_CONSUME: return "consume";
	case SLANG_RESOURCE_ACCESS_WRITE: return "write";
	case SLANG_RESOURCE_ACCESS_FEEDBACK: return "feedback";
	default: return "unknown";
	}
}

	// 持有 slang 全局 session + ISession + 编译请求 + 反射（RAII，release 在析构）。
	// 仅 reflection_tool 一个 importer，且它链接 libslang.so——查询函数内联无妨。
	// 经 ISession::createCompileRequest（非 deprecated）而非 IGlobalSession 版
	//（IGlobalSession::createCompileRequest 已标 [[deprecated]]，2026.16）。
	export class SlangContext {
	public:
		SlangContext() = default;
		~SlangContext() {
			if (request)
				request->release();
			if (session)
				session->release();
			if (globalSession)
				globalSession->release();
		}
		SlangContext(const SlangContext&) = delete;
		SlangContext& operator=(const SlangContext&) = delete;

		// 编译 files（slang 源）+ flags（SLANG_FLAGS 同款）。失败 = false + diag 填诊断文本。
		// 反射在 compile 后即可用（query* 前须先 compile 成功）。
		bool compile(const std::vector<std::string>& files, const std::vector<std::string>& flags,
			std::string& diag)
		{
			auto* logger = KDXLogger::getInstance();
			if (request) {
				logger->error("SlangContext::compile called twice");
				return false;
			}
			if (slang_createGlobalSession(SLANG_API_VERSION, &globalSession) != SLANG_OK) {
				diag = "slang_createGlobalSession failed";
				return false;
			}
			// 默认 SessionDesc（structureSize 由默认成员初始化器填）——与 spike 走
			// IGlobalSession::createCompileRequest 前的隐式默认会话等价
			slang::SessionDesc sessionDesc{};
			if (globalSession->createSession(sessionDesc, &session) != SLANG_OK) {
				diag = "createSession failed";
				return false;
			}
			if (session->createCompileRequest(reinterpret_cast<SlangCompileRequest**>(&request)) != SLANG_OK) {
				diag = "createCompileRequest failed";
				return false;
			}
		// CLI 参数 = files + flags，喂 processCommandLineArguments（与 slangc CLI 等价）
		cliArgs.clear();
		for (const auto& f : files)
			cliArgs.push_back(f.c_str());
		for (const auto& fl : flags)
			cliArgs.push_back(fl.c_str());
		std::string cliDiag;
		if (request->processCommandLineArguments(cliArgs.data(), (int)cliArgs.size()) != SLANG_OK) {
			cliDiag = request->getDiagnosticOutput() ? request->getDiagnosticOutput() : "";
			diag = "processCommandLineArguments failed: " + cliDiag;
			return false;
		}
		if (request->compile() != SLANG_OK) {
			cliDiag = request->getDiagnosticOutput() ? request->getDiagnosticOutput() : "";
			diag = "compile failed: " + cliDiag;
			return false;
		}
		reflection = slang::ShaderReflection::get(request);
		if (!reflection) {
			diag = "getReflection returned null";
			return false;
		}
		return true;
	}

	// 按名查 struct（跨模块可用）；未找到 = nullopt
	std::optional<SlangStruct> queryStruct(const std::string& name) const
	{
		if (!reflection)
			return std::nullopt;
		slang::TypeReflection* type = reflection->findTypeByName(name.c_str());
		if (!type || type->getKind() != slang::TypeReflection::Kind::Struct)
			return std::nullopt;
		return structFromLayout(reflection->getTypeLayout(type));
	}

	// 查 push constant（全局资源参数 varName）的元素 struct；非 CB/PB 或无元素 = nullopt
	std::optional<SlangStruct> queryPushConst(const std::string& varName) const
	{
		if (!reflection)
			return std::nullopt;
		for (unsigned i = 0; i < reflection->getParameterCount(); i++) {
			slang::VariableLayoutReflection* p = reflection->getParameterByIndex(i);
			if (std::string(p->getName()) != varName)
				continue;
			slang::TypeReflection* t = p->getTypeLayout()->getType();
			auto kind = t->getKind();
			if (kind != slang::TypeReflection::Kind::ConstantBuffer &&
				kind != slang::TypeReflection::Kind::ParameterBlock)
				return std::nullopt;
			slang::TypeReflection* elem = t->getElementType();
			if (!elem || elem->getKind() != slang::TypeReflection::Kind::Struct)
				return std::nullopt;
			return structFromLayout(reflection->getTypeLayout(elem));
		}
		return std::nullopt;
	}

	// 全局参数里 push constant 的**变量名**清单（compute-push 管线的提取判据）。
	// 🔴 判别子只能走 `getTypeLayout()->getParameterCategory()`：`VariableLayoutReflection`
	// 自己没有 getParameterCategory()（slang.h 里它只在 TypeLayoutReflection 上），而
	// 「类型是不是 ConstantBuffer」也**不能**当判别子——slang 把 push 常量块的类型同样报成
	// ConstantBuffer，category 才是把 `[[vk::push_constant]] push` 与 `sceneHeader` 这类真
	// CB 分开的那一位。用类型判体会把真 CB 一起捞进产物 = 生成一份 shader 里不存在的布局。
	std::vector<std::string> queryPushConstParamNames() const
	{
		std::vector<std::string> out;
		if (!reflection)
			return out;
		for (unsigned i = 0; i < reflection->getParameterCount(); i++) {
			slang::VariableLayoutReflection* p = reflection->getParameterByIndex(i);
			slang::TypeLayoutReflection* tl = p->getTypeLayout();
			if (tl && tl->getParameterCategory() == slang::ParameterCategory::PushConstantBuffer)
				out.push_back(p->getName());
		}
		return out;
	}

	// 按名查入口点（compute-push 执行元数据面）；未找到 / 未编译 = nullopt。
	// 入口点反射拿不到 `[numthreads]` 时 computeStage 为真但 hasThreadGroup=false，由调用方报错。
	std::optional<SlangEntryPoint> queryEntryPoint(const std::string& name) const
	{
		if (!reflection)
			return std::nullopt;
		slang::EntryPointReflection* ep = reflection->findEntryPointByName(name.c_str());
		if (!ep) {
			for (SlangUInt i = 0; i < reflection->getEntryPointCount(); ++i) {
				slang::EntryPointReflection* cand = reflection->getEntryPointByIndex(i);
				if (cand && cand->getName() && name == cand->getName()) {
					ep = cand;
					break;
				}
			}
		}
		if (!ep)
			return std::nullopt;
		SlangEntryPoint out;
		out.name = (ep->getName() && ep->getName()[0]) ? ep->getName() : name;
		const SlangStage stage = ep->getStage();
		out.stage = stageToString(stage);
		out.computeStage = stage == SLANG_STAGE_COMPUTE;
		if (out.computeStage) {
			SlangUInt dims[3] = {0, 0, 0};
			ep->getComputeThreadGroupSize(3, dims);
			out.threadGroup = { static_cast<uint32_t>(dims[0]), static_cast<uint32_t>(dims[1]),
				static_cast<uint32_t>(dims[2]) };
			out.hasThreadGroup
				= dims[0] > 0 && dims[1] > 0 && dims[2] > 0;
		}
		return out;
	}

	// 按名查自由函数（mathOps 反射面）；未找到 / 未编译 = nullopt。
	// 重载：遍历 getOverloadCount() 的 getOverload(i)（下标不保证声明序，调用方按签名匹配）；
	// 非重载：用 base `FunctionReflection*` 本身——实测 `getOverload(0)` 在非重载时返回 null
	//（git:docs/数学视图_plan.md 阶段 1 spike 日志），拿它会把每个普通函数误判成"没签名"。
	std::optional<std::vector<SlangFunction>> queryFunctions(const std::string& name) const
	{
		if (!reflection)
			return std::nullopt;
		slang::FunctionReflection* fn = reflection->findFunctionByName(name.c_str());
		if (!fn)
			return std::nullopt;
		std::vector<SlangFunction> out;
		if (fn->isOverloaded()) {
			for (unsigned i = 0; i < fn->getOverloadCount(); i++) {
				slang::FunctionReflection* ov = fn->getOverload(i);
				if (ov)
					out.push_back(functionFromReflection(ov, name));
			}
		} else {
			out.push_back(functionFromReflection(fn, name));
		}
		if (out.empty())
			return std::nullopt;
		return out;
	}

	// 全局资源参数（binding/space，用于 descriptorSlots 交叉校验）
	std::vector<SlangGlobalParam> queryGlobalParams() const
	{
		std::vector<SlangGlobalParam> out;
		if (!reflection)
			return out;
		for (unsigned i = 0; i < reflection->getParameterCount(); i++) {
			slang::VariableLayoutReflection* p = reflection->getParameterByIndex(i);
			SlangGlobalParam g;
			g.name = p->getName();
			g.binding = p->getBindingIndex();
			g.space = p->getBindingSpace();
			// 🔴 getTypeLayout()/getType() 任一为空 → 填 "unknown"，**不解引用**：本产物是
			// 「哪个 dispatch 会写哪块资源」的唯一机器来源，一条空指针崩在 just reflect 里
			// 只留下一个栈回溯，而 "unknown" 会留在产物里被规则侧和人都看见。
			slang::TypeLayoutReflection* tl = p->getTypeLayout();
			slang::TypeReflection* t = tl ? tl->getType() : nullptr;
			g.access = accessToString(t ? t->getResourceAccess() : SLANG_RESOURCE_ACCESS_UNKNOWN);
			// 判空同 access：拿不到 layout 就判"不是 table slot"（保守 = 少收一条，
			// 而产物少一条会让消费端"名字不在表里"直接抛——比多收一条静默更安全）
			g.descriptorTableSlot =
				tl && tl->getParameterCategory() == slang::ParameterCategory::DescriptorTableSlot;
			// 复用上面那个**已判空**的 t：`typeToCppType` 第一行就 `t->getKind()`，而本函数原先
			// 是 `p->getTypeLayout()->getType()` 裸取——同一个循环里新字段判空、旧字段不判，
			// 等于把崩溃路径留在自己刚立完护栏的旁边。（`queryPushConst` 等处的同型裸取是
			// 既有形态，不在本函数路径上，未一并改。）
			g.cppType = t ? typeToCppType(t) : std::string{};
			out.push_back(std::move(g));
		}
		return out;
	}

private:
	static std::string stageToString(SlangStage stage)
	{
		switch (stage) {
		case SLANG_STAGE_NONE: return "none";
		case SLANG_STAGE_VERTEX: return "vertex";
		case SLANG_STAGE_HULL: return "hull";
		case SLANG_STAGE_DOMAIN: return "domain";
		case SLANG_STAGE_GEOMETRY: return "geometry";
		case SLANG_STAGE_FRAGMENT: return "fragment";
		case SLANG_STAGE_COMPUTE: return "compute";
		case SLANG_STAGE_RAY_GENERATION: return "raygeneration";
		case SLANG_STAGE_INTERSECTION: return "intersection";
		case SLANG_STAGE_ANY_HIT: return "anyhit";
		case SLANG_STAGE_CLOSEST_HIT: return "closesthit";
		case SLANG_STAGE_MISS: return "miss";
		case SLANG_STAGE_CALLABLE: return "callable";
		case SLANG_STAGE_MESH: return "mesh";
		case SLANG_STAGE_AMPLIFICATION: return "amplification";
		case SLANG_STAGE_DISPATCH: return "dispatch";
		case SLANG_STAGE_NODE: return "node";
		default: return "unknown";
		}
	}

	// 一个函数声音 → SlangFunction（唯一编码点：out/inOut 与 Differentiable/NoDiff 修饰符
	// 的读取只住这里，不导出第二套判据；未知修饰符不存在，绝不猜值）。
	static SlangFunction functionFromReflection(slang::FunctionReflection* fn,
		const std::string& lookupName)
	{
		SlangFunction f;
		f.name = lookupName;
		f.noDiff = fn->findModifier(slang::Modifier::ID::NoDiff) != nullptr;
		f.differentiable = fn->findModifier(slang::Modifier::ID::Differentiable) != nullptr;
		slang::TypeReflection* ret = fn->getReturnType();
		f.returnCppType = ret ? typeToCppType(ret) : std::string{};
		if (isGenericType(ret))
			f.generic = true;
		for (unsigned i = 0; i < fn->getParameterCount(); i++) {
			slang::VariableReflection* p = fn->getParameterByIndex(i);
			SlangFunctionParam param;
			if (!p) {
				// 反射拿不到参数 = 不可对账（空名/空类型让签名匹配必失败，不静默跳过）
				f.generic = true;
				f.params.push_back(std::move(param));
				continue;
			}
			param.name = p->getName() ? p->getName() : "";
			param.out = p->findModifier(slang::Modifier::ID::Out) != nullptr;
			param.inOut = p->findModifier(slang::Modifier::ID::InOut) != nullptr;
			slang::TypeReflection* pt = p->getType();
			param.cppType = pt ? typeToCppType(pt) : std::string{};
			if (isGenericType(pt))
				f.generic = true;
			f.params.push_back(std::move(param));
		}
		return f;
	}

	// 泛型/不可映射判据（唯一编码点）：
	//  · 未特化泛型参数实测 Kind==None（spike：`T x` → kind=0 name=T；None=0）；
	//  · Kind::GenericTypeParameter 是 C++ 枚举里同名档（两值都认，防版本漂移）；
	//  · 可映射类型之外的类型（typeToCppType 空且非 struct/enum 名）按泛型拒收——
	//    空类型进不了签名对账，归类为"不能收"比让它掉到"签名不匹配"更可归因。
	static bool isGenericType(slang::TypeReflection* t)
	{
		if (!t)
			return true;
		const auto kind = t->getKind();
		if (kind == slang::TypeReflection::Kind::None
			|| kind == slang::TypeReflection::Kind::GenericTypeParameter)
			return true;
		if (typeToCppType(t).empty()
			&& kind != slang::TypeReflection::Kind::Struct
			&& kind != slang::TypeReflection::Kind::Enum)
			return true;
		return false;
	}

	static std::optional<SlangStruct> structFromLayout(slang::TypeLayoutReflection* layout)
	{
		slang::TypeReflection* t = layout->getType();
		if (!t || t->getKind() != slang::TypeReflection::Kind::Struct)
			return std::nullopt;
		SlangStruct s;
		s.name = t->getName();
		s.size = (uint32_t)layout->getSize();
		s.align = (uint32_t)layout->getAlignment();
		for (unsigned i = 0; i < layout->getFieldCount(); i++) {
			slang::VariableLayoutReflection* f = layout->getFieldByIndex(i);
			slang::TypeLayoutReflection* ftl = f->getTypeLayout();
			SlangField fd;
			fd.name = f->getName();
			// 材质类别收敛刀 A：字段**类型**走 TypeReflection 的 field（声明类型），否则
			// enum 经 getTypeLayout()->getType() 会被扁平化成 int32（实测 probe5: kind=5/
			// name=int），拿不到 enum 身份。TypeReflection::getFieldByIndex()->getType()
			// 报 kind=Enum/name=MaterialClass（probe2 实测），case Enum 才命中。
			// 偏移与尺寸仍走 layout（布局真值），两者分工不变。
			slang::VariableReflection* fv = t->getFieldByIndex(i);
			slang::TypeReflection* declaredType = fv ? fv->getType() : nullptr;
			fd.cppType = typeToCppType(declaredType ? declaredType : ftl->getType());
			fd.offset = (uint32_t)f->getOffset();
			fd.size = (uint32_t)ftl->getSize();
			s.fields.push_back(std::move(fd));
		}
		return s;
	}

	static std::string typeToCppType(slang::TypeReflection* t)
	{
		switch (t->getKind()) {
		case slang::TypeReflection::Kind::Scalar: {
			switch (t->getScalarType()) {
			// `void` 返回类型（阶段 1 第 5 小步）：Slang 把它报成 Kind::Scalar +
			// ScalarType::Void（spike 实测：`void f(float)` →
			// Scalar(scalarType=1, name=void)）。不认它会落 default 返回空串 ⟹
			// isGenericType 把 void 函数误判成泛型（"不可映射且非 struct/enum"）。void 不可能
			// 是 struct 字段类型（Slang 编译器禁止），所以字段/vertexLayout 路径不受影响。
			case slang::TypeReflection::ScalarType::Void: return "void";
			case slang::TypeReflection::ScalarType::Float32: return "float";
			case slang::TypeReflection::ScalarType::Int32: return "int32_t";
			case slang::TypeReflection::ScalarType::UInt32: return "uint32_t";
			case slang::TypeReflection::ScalarType::Bool: return "bool";
			default: return "";
			}
		}
		case slang::TypeReflection::Kind::Vector: {
			std::string prefix;
			switch (t->getScalarType()) {
			case slang::TypeReflection::ScalarType::Int32: prefix = "i"; break;
			case slang::TypeReflection::ScalarType::UInt32: prefix = "u"; break;
			default: break;
			}
			return fmt::format("glm::{}vec{}", prefix, (unsigned)t->getColumnCount());
		}
		case slang::TypeReflection::Kind::Matrix: {
			unsigned rc = t->getRowCount(), cc = t->getColumnCount();
			if (rc == cc)
				return fmt::format("glm::mat{}", rc);
			return fmt::format("glm::mat{}x{}", rc, cc);
		}
		// 定长数组字段（★1-a2-i：cullPush.planes = float4[6]）→ std::array<元素, N>。
		// 元素类型**递归**走本函数；元素不可映射、或元素数拿不到（SLANG_UNBOUNDED_SIZE /
		// SLANG_UNKNOWN_SIZE）一律返回空串，让调用方既有的 unmappable 失败路径继续生效——
		// 🔴 不静默兜底成别的类型：兜底 = 生成物按错布局发字段而 [FAIL] 永远不响（本函数
		// default: return "" 存在的全部理由）。字符串形态与 schema 侧
		// schema_loader.cppm::vertexAttrCppType 的 "T[N]" 分支逐字符一致，交叉校验才成立。
		case slang::TypeReflection::Kind::Array: {
			const size_t n = t->getElementCount();
			if (n == SLANG_UNBOUNDED_SIZE || n == SLANG_UNKNOWN_SIZE)
				return "";
			const std::string elem = typeToCppType(t->getElementType());
			if (elem.empty())
				return "";
			return fmt::format("std::array<{}, {}>", elem, n);
		}
		// 批 R（迁移计划 §9.4 推论）：**嵌套契约 struct 字段** → C++ 类型名 = struct 名直出
		// （ObjectMatrix / GpuLight 这类惯用法的矩阵与灯都靠它嵌进 UBO 契约）。生成物与
		// 被依赖 struct 同文件发射，"依赖先出"由 generator.cppm::generateCppmFromSlang 校验。
		// 名字直取自 TypeReflection::getName()——**跨模块的 struct 也走这条路**（字段类型
		// 是已解析的 TypeReflection，不经过 findTypeByName 的名字查找；跨文件可用性实测 →
		// git:docs/archive/constantbuffer_迁移计划.md §9.8 批 R 行）。拿不到名字（匿名 struct / 空名）
		// = 空串走既有 unmappable 失败路径——🔴 不兜底成别的类型：兜底 = 生成物按错布局
		// 发字段而 [FAIL] 永远不响（本函数 default: return "" 存在的全部理由）。
		case slang::TypeReflection::Kind::Struct: {
			const char* name = t->getName();
			return name ? std::string(name) : std::string();
		}
		// 材质类别收敛刀 A：契约 enum 名 → C++ 类型名 = enum 名直出（与 Struct 同形）。
		// 实测（refl_probe2.cpp + slangc 2026.16）：enum 字段 getKind()==Kind::Enum、
		// getScalarType()==NONE，但 getName()=="MaterialClass" 拿得到。
		// schema 侧 vertexAttrCppType 用 enums 名单认同名 → 两侧交叉校验逐字相等。
		case slang::TypeReflection::Kind::Enum: {
			const char* name = t->getName();
			return name ? std::string(name) : std::string();
		}
		default:
			return "";
		}
	}

		slang::IGlobalSession* globalSession = nullptr;
		slang::ISession* session = nullptr;
		slang::ICompileRequest* request = nullptr;
		slang::ShaderReflection* reflection = nullptr;
		mutable std::vector<const char*> cliArgs; // 须活过 processCommandLineArguments 调用
};

} // namespace Knodax
