module;
#include <doctest/doctest.h>
#include <filesystem>
#include <string>
#include <string_view>

/**
 * test_training_config —— dev-only 训练子系统配置 `training.lua` 的严格解析判据
 * （kdxbase，零设备、毫秒级）。
 *
 * ## 被测
 *
 * `loadTrainingConfig(path)`（阶段 4b 迁入独立模块 `training_config`，声明在主接口、实现在
 * `training_config:impl` 分区）：角色校验（`--!role config engine`）、根键白名单（enabled/dataset/frame_index/loss +
 * 阶段 3B-2b-4 dev-only 优化器键 optimizer/learning_rate/steps/candidate_path）、类型错与值域错
 * fail-fast 点名、`enabled=true` 时 `dataset` 必填非空、optimizer 非 none 的跨键约束
 * （enabled/lr>0/candidate_path 非空且不得指向 runtime.lua）。
 *
 * ## 期望值出处（独立于被测实现）
 *
 * 合法基线 = 手写 Lua 文本，字段期望逐项手写；非法用例都建立在基线上只改一处。
 *
 * ## 变异红线
 *  M1 删未知键 lint → 「未知键」红；
 *  M2 把 enabled 类型检查删掉 → 「enabled 非 bool」红；
 *  M3 把 dataset 空串检查删掉 → 「enabled=true 缺 dataset」红；
 *  M4 frame_index 负值不拒 → 「frame_index 负数」红；
 *  M5 loss 白名单删掉（接受任意串）→ 「不支持的 loss」红；
 *  M6 删 optimizer 策略白名单（接受任意串）→ 「optimizer 非法策略」红；
 *  M7 删 optimizer 非 none 的 learning_rate 必填/>0 检查 → 「lr 缺失/0」红；
 *  M8 删 learning_rate 有限/域检查 → 「lr 负数/NaN/超上界」红；
 *  M9 删 steps 负值/整数检查 → 「steps 负数/浮点」红；
 *  M10 删 candidate_path 空串检查 → 「candidate_path 空」红；
 *  M11 删 candidate_path 不得指向 runtime.lua 检查 → 「candidate_path=runtime.lua」红；
 *  M12 删 optimizer 需要 enabled=true 检查 → 「optimizer 而 enabled=false」红；
 *  M13 loss 白名单删掉 "l2_temporal" → 「l2_temporal 合法基线」红；
 *  M14 l2_temporal 缺省 temporal_weight 不是 0.05（如 0）→ 缺省值断言红；
 *  M15 删 temporal_weight 有限/域检查 → 「temporal_weight 负值/NaN/超上界」红；
 *  M16 删「loss=l2 时 temporal_weight 出现即拒」检查 → 该反例红；
 *  M17 把 temporal_weight 类型检查删掉 → 「temporal_weight 非 number」红。
 */
export module test_training_config;

import kdxstd;
import file_io;
import training_config;
import upscale_optimizer_contract;  // TrainingOptimizerKind
import vkerror;

namespace Knodax {
namespace {

/** 临时配置档（析构删除）。 */
class TempLua {
  public:
	TempLua(std::string_view tag, std::string_view body)
		: path_(std::filesystem::temp_directory_path()
			/ ("kdx_training_cfg_" + std::string{tag} + ".lua")) {
		REQUIRE_MESSAGE(file_io::writeText(path_, body), "写临时 training.lua 失败");
	}
	TempLua(const TempLua&) = delete;
	TempLua& operator=(const TempLua&) = delete;
	~TempLua() {
		std::error_code ec;
		std::filesystem::remove(path_, ec);
	}
	std::string path() const { return path_.string(); }

  private:
	std::filesystem::path path_;
};

std::expected<TrainingConfig, Error> parse(std::string_view tag, std::string_view body) {
	TempLua file{tag, body};
	return loadTrainingConfig(file.path());
}

void expectError(const std::expected<TrainingConfig, Error>& result,
	std::initializer_list<std::string_view> fragments) {
	REQUIRE_FALSE(result.has_value());
	CHECK(result.error().code == ErrorCode::ConfigLoadFailed);
	for (const std::string_view fragment : fragments)
		CHECK_MESSAGE(result.error().message.find(fragment) != std::string::npos,
			"错误消息缺片段 '" << fragment << "'： " << result.error().message);
}

}  // namespace

TEST_CASE("training_config：合法基线 + 缺省值（enabled 缺省 false / frame_index 0 / loss l2）") {
	auto parsed = parse("valid", R"(--!role config engine
return {
    enabled = true,
    dataset = "build/gt_dataset/seq_a",
    frame_index = 3,
    loss = "l2",
}
)");
	REQUIRE(parsed.has_value());
	CHECK(parsed->enabled);
	CHECK(parsed->dataset == "build/gt_dataset/seq_a");
	CHECK(parsed->frameIndex == 3u);
	CHECK(parsed->loss == "l2");
	CHECK(parsed->temporalWeight == 0.0f);
	CHECK(parsed->optimizer == TrainingOptimizerKind::none);
	CHECK(parsed->learningRate == 0.0f);
	CHECK(parsed->optimizerSteps == 0u);
	CHECK(parsed->candidatePath.empty());

	auto defaults = parse("defaults", R"(--!role config engine
return {}
)");
	REQUIRE(defaults.has_value());
	CHECK_FALSE(defaults->enabled);
	CHECK(defaults->dataset.empty());
	CHECK(defaults->frameIndex == 0u);
	CHECK(defaults->loss == "l2");
	CHECK(defaults->temporalWeight == 0.0f);
	CHECK(defaults->optimizer == TrainingOptimizerKind::none);
	CHECK(defaults->learningRate == 0.0f);
	CHECK(defaults->optimizerSteps == 0u);
	CHECK(defaults->candidatePath.empty());

	// 阶段 3B-2b-4：optimizer 合法基线（sgd/adam + lr + steps + candidate_path）。
	auto sgd = parse("opt_sgd", R"(--!role config engine
return {
    enabled = true,
    dataset = "build/gt_dataset/seq_a",
    optimizer = "sgd",
    learning_rate = 500,
    steps = 1,
    candidate_path = "build/candidate.lua",
}
)");
	REQUIRE(sgd.has_value());
	CHECK(sgd->optimizer == TrainingOptimizerKind::sgd);
	CHECK(sgd->learningRate == 500.0f);
	CHECK(sgd->optimizerSteps == 1u);
	CHECK(sgd->candidatePath == "build/candidate.lua");
	auto adam = parse("opt_adam", R"(--!role config engine
return {
    enabled = true,
    dataset = "build/gt_dataset/seq_a",
    optimizer = "adam",
    learning_rate = 0.1,
    candidate_path = "build/candidate.lua",
}
)");
	REQUIRE(adam.has_value());
	CHECK(adam->optimizer == TrainingOptimizerKind::adam);
	CHECK(adam->optimizerSteps == 0u);
}

TEST_CASE("training_config：未知键拒绝 + 类型错逐项点名") {
	expectError(parse("unknown", R"(--!role config engine
return { enabled = true, dataset = "x", bogus = 1 }
)"), {"unknown key", "bogus"});
	expectError(parse("enabled_type", R"(--!role config engine
return { enabled = "yes" }
)"), {"enabled", "boolean"});
	expectError(parse("dataset_type", R"(--!role config engine
return { dataset = 42 }
)"), {"dataset", "string"});
	expectError(parse("frame_type", R"(--!role config engine
return { frame_index = 1.5 }
)"), {"frame_index", "integer"});
	expectError(parse("frame_negative", R"(--!role config engine
return { frame_index = -1 }
)"), {"frame_index", ">= 0"});
	expectError(parse("loss_type", R"(--!role config engine
return { loss = 7 }
)"), {"loss", "string"});
}

TEST_CASE("training_config：阶段 4 切片 2 loss=l2_temporal + temporal_weight 合法/缺省/非法") {
	// 合法基线 + 缺省 λ_T = 0.05。
	auto def = parse("temporal_default", R"(--!role config engine
return {
    enabled = true,
    dataset = "build/gt_dataset/seq_a",
    frame_index = 1,
    loss = "l2_temporal",
}
)");
	REQUIRE(def.has_value());
	CHECK(def->loss == "l2_temporal");
	CHECK(def->temporalWeight == 0.05f);
	// 显式值（含 0 与上界）。
	auto explicitVal = parse("temporal_explicit", R"(--!role config engine
return {
    enabled = true,
    dataset = "x",
    frame_index = 1,
    loss = "l2_temporal",
    temporal_weight = 0.25,
}
)");
	REQUIRE(explicitVal.has_value());
	CHECK(explicitVal->temporalWeight == 0.25f);
	auto zero = parse("temporal_zero", R"(--!role config engine
return { enabled = true, dataset = "x", frame_index = 1, loss = "l2_temporal",
         temporal_weight = 0 }
)");
	REQUIRE(zero.has_value());
	CHECK(zero->temporalWeight == 0.0f);
	auto upper = parse("temporal_upper", R"(--!role config engine
return { enabled = true, dataset = "x", frame_index = 1, loss = "l2_temporal",
         temporal_weight = 1e6 }
)");
	REQUIRE(upper.has_value());
	CHECK(upper->temporalWeight == 1.0e6f);
	// M17 类型错。
	expectError(parse("temporal_type", R"(--!role config engine
return { loss = "l2_temporal", temporal_weight = "big" }
)"), {"temporal_weight", "number"});
	// M15 有限/域。
	expectError(parse("temporal_neg", R"(--!role config engine
return { loss = "l2_temporal", temporal_weight = -1 }
)"), {"temporal_weight", "[0, 1e6]"});
	expectError(parse("temporal_big", R"(--!role config engine
return { loss = "l2_temporal", temporal_weight = 2e6 }
)"), {"temporal_weight", "[0, 1e6]"});
	expectError(parse("temporal_nan", R"(--!role config engine
return { loss = "l2_temporal", temporal_weight = 0/0 }
)"), {"temporal_weight", "finite"});
	expectError(parse("temporal_inf", R"(--!role config engine
return { loss = "l2_temporal", temporal_weight = 1/0 }
)"), {"temporal_weight", "finite"});
	// M16 loss=l2 时 temporal_weight 出现即拒（严格白名单口径；缺省 l2 不写该键）。
	expectError(parse("temporal_with_l2", R"(--!role config engine
return { enabled = true, dataset = "x", loss = "l2", temporal_weight = 0.05 }
)"), {"temporal_weight", "l2_temporal"});
	// 未知 loss 名仍按原消息拒绝（错误文案给出两个合法值）。
	expectError(parse("bad_temporal_loss", R"(--!role config engine
return { loss = "temporal" }
)"), {"loss", "temporal", "l2_temporal"});
}

TEST_CASE("training_config：enabled=true 时 dataset 必填非空；loss 只认 l2；角色错被拒") {
	expectError(parse("missing_dataset", R"(--!role config engine
return { enabled = true }
)"), {"dataset", "enabled=true"});
	expectError(parse("empty_dataset", R"(--!role config engine
return { enabled = true, dataset = "" }
)"), {"dataset", "non-empty"});
	expectError(parse("bad_loss", R"(--!role config engine
return { loss = "mae" }
)"), {"loss", "mae", "l2"});
	// 角色声明错（文件缺 --!role 头）：loadLuaConfigFile 角色校验拒绝。
	expectError(parse("no_role", R"(return { enabled = false })"), {});
}

TEST_CASE("training_config：阶段 3B-2b-4 optimizer/lr/steps/candidate_path 非法逐项点名") {
	const std::string base = R"(--!role config engine
return {
    enabled = true,
    dataset = "x",
    optimizer = "sgd",
    learning_rate = 500,
    steps = 1,
    candidate_path = "build/candidate.lua",
}
)";
	// M6 optimizer 类型/非法策略名。
	expectError(parse("opt_type", R"(--!role config engine
return { enabled = true, dataset = "x", optimizer = 1 }
)"), {"optimizer", "string"});
	expectError(parse("opt_bad", R"(--!role config engine
return { enabled = true, dataset = "x", optimizer = "rmsprop",
         learning_rate = 1, candidate_path = "c.lua" }
)"), {"optimizer", "rmsprop", "不受支持"});
	// M12 optimizer 非 none 要求 enabled=true。
	expectError(parse("opt_disabled", R"(--!role config engine
return { enabled = false, optimizer = "sgd", learning_rate = 1,
         candidate_path = "c.lua" }
)"), {"optimizer", "enabled=true"});
	// M7 optimizer 非 none 缺 learning_rate / 0 / 负 / 超上界。
	expectError(parse("lr_missing", R"(--!role config engine
return { enabled = true, dataset = "x", optimizer = "sgd", candidate_path = "c.lua" }
)"), {"learning_rate", "required"});
	expectError(parse("lr_zero", R"(--!role config engine
return { enabled = true, dataset = "x", optimizer = "sgd", learning_rate = 0,
         candidate_path = "c.lua" }
)"), {"learning_rate", "> 0"});
	// M8 类型/负值/NaN/超上界。
	expectError(parse("lr_type", R"(--!role config engine
return { enabled = true, dataset = "x", optimizer = "sgd", learning_rate = "fast",
         candidate_path = "c.lua" }
)"), {"learning_rate", "number"});
	expectError(parse("lr_neg", R"(--!role config engine
return { enabled = true, dataset = "x", optimizer = "sgd", learning_rate = -1,
         candidate_path = "c.lua" }
)"), {"learning_rate", "[0, 1e6]"});
	expectError(parse("lr_big", R"(--!role config engine
return { enabled = true, dataset = "x", optimizer = "sgd", learning_rate = 2e6,
         candidate_path = "c.lua" }
)"), {"learning_rate", "[0, 1e6]"});
	expectError(parse("lr_nan", R"(--!role config engine
return { enabled = true, dataset = "x", optimizer = "sgd", learning_rate = 0/0,
         candidate_path = "c.lua" }
)"), {"learning_rate", "finite"});
	expectError(parse("lr_inf", R"(--!role config engine
return { enabled = true, dataset = "x", optimizer = "sgd", learning_rate = 1/0,
         candidate_path = "c.lua" }
)"), {"learning_rate", "finite"});
	// M9 steps 类型/负值。
	expectError(parse("steps_type", R"(--!role config engine
return { enabled = true, dataset = "x", optimizer = "sgd", learning_rate = 1,
         steps = 1.5, candidate_path = "c.lua" }
)"), {"steps", "integer"});
	expectError(parse("steps_neg", R"(--!role config engine
return { enabled = true, dataset = "x", optimizer = "sgd", learning_rate = 1,
         steps = -1, candidate_path = "c.lua" }
)"), {"steps", ">= 0"});
	// M10/M11 candidate_path 缺失/空/类型错/指向 runtime.lua。
	expectError(parse("cand_missing", R"(--!role config engine
return { enabled = true, dataset = "x", optimizer = "sgd", learning_rate = 1 }
)"), {"candidate_path", "required"});
	expectError(parse("cand_empty", R"(--!role config engine
return { enabled = true, dataset = "x", optimizer = "sgd", learning_rate = 1,
         candidate_path = "" }
)"), {"candidate_path", "non-empty"});
	expectError(parse("cand_type", R"(--!role config engine
return { enabled = true, dataset = "x", optimizer = "sgd", learning_rate = 1,
         candidate_path = 42 }
)"), {"candidate_path", "string"});
	expectError(parse("cand_runtime", R"(--!role config engine
return { enabled = true, dataset = "x", optimizer = "sgd", learning_rate = 1,
         candidate_path = "configs/runtime.lua" }
)"), {"candidate_path", "runtime.lua"});
	// optimizer=none 时 lr=0/缺 candidate_path 合法（默认零改动）。
	auto off = parse("opt_off_with_lr", R"(--!role config engine
return { enabled = true, dataset = "x", optimizer = "none", learning_rate = 0 }
)");
	REQUIRE(off.has_value());
	CHECK(off->optimizer == TrainingOptimizerKind::none);
	// 基线本身必须是合法的（防反例被无关错误顶成红）。
	REQUIRE(parse("opt_base_ok", base).has_value());
}

}  // namespace Knodax
