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
 * `loadTrainingConfig(path)`（声明在 runtime_config 主接口、实现在 `runtime_config:training`
 * 分区）：角色校验（`--!role config engine`）、根键白名单（enabled/dataset/frame_index/loss）、
 * 类型错与值域错 fail-fast 点名、`enabled=true` 时 `dataset` 必填非空。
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
 *  M5 loss 白名单删掉（接受任意串）→ 「不支持的 loss」红。
 */
export module test_training_config;

import kdxstd;
import file_io;
import runtime_config;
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

	auto defaults = parse("defaults", R"(--!role config engine
return {}
)");
	REQUIRE(defaults.has_value());
	CHECK_FALSE(defaults->enabled);
	CHECK(defaults->dataset.empty());
	CHECK(defaults->frameIndex == 0u);
	CHECK(defaults->loss == "l2");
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

}  // namespace Knodax
