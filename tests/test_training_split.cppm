module;
#include <doctest/doctest.h>
#include <filesystem>
#include <string>
#include <string_view>

/**
 * test_training_split —— 外置训练/留出列表 `gt-split-v1` 解析/归一化/隔离判据
 * （kdxbase，零设备）。
 *
 * ## 被测
 * `loadTrainingSplitList(path)` + `trainingSplitNormalize` + `trainingSplitRole` /
 * `trainingSplitContains`：schema 精确/根键白名单/非空数组/非空字符串元素/归一化后
 * 列表内去重/train-validation 重叠隔离/相对路径与越根 `..` 拒绝；查询与装载共用同一份
 * 归一化（`./`、重复/尾斜杠、`\\`、`..`）。
 *
 * ## 变异红线
 *  M1 schema 不比对 → 「坏 schema」红；
 *  M2 未知根键不拒 → 「未知根键」红；
 *  M3 缺 train/validation 键不拒 → 「缺列表」红；
 *  M4 非数组不拒 → 「非数组」红；
 *  M5 空数组不拒 → 「空数组」红；
 *  M6 空串/非字符串元素不拒 → 「空串」/「类型错」红；
 *  M7 列表内重复不拒（含归一化等价）→ 「列表内重复」红；
 *  M8 train-validation 重叠不拒 → 「重叠隔离」红；
 *  M9 归一化不判（`./`、`//`、`\\`、`..`）→ 归一化等价判重/重叠 + 查询正反锚红；
 *  M10 绝对路径/越根 `..` 不拒 → 「绝对路径」/「越根」红；
 *  M11 缺文件/坏 JSON 不报错或不点名路径 → 「缺文件」/「坏 JSON」红。
 */
export module test_training_split;

import kdxstd;
import kdxxjson;
import file_io;
import training_split;
import vkerror;

namespace Knodax {
namespace {

/** 临时 split 文件（写内容；析构删除）。 */
class TempSplitFile {
  public:
	explicit TempSplitFile(std::string_view tag)
		: path_(std::filesystem::temp_directory_path()
			/ ("kdx_training_split_" + std::string{tag} + ".json")) {
		std::error_code ec;
		std::filesystem::remove(path_, ec);
	}
	TempSplitFile(const TempSplitFile&) = delete;
	TempSplitFile& operator=(const TempSplitFile&) = delete;
	~TempSplitFile() {
		std::error_code ec;
		std::filesystem::remove(path_, ec);
	}
	void writeText(std::string_view text) const {
		REQUIRE_MESSAGE(file_io::writeText(path_, text), "写 split 文件失败");
	}
	void writeJson(const nlohmann::json& document) const { writeText(document.dump()); }
	std::string path() const { return path_.string(); }
	std::string name() const { return path_.filename().string(); }

  private:
	std::filesystem::path path_;
};

/** 合法基线文档构造器：schema 可覆写，列表项可覆写。 */
nlohmann::json splitDoc(nlohmann::json train, nlohmann::json validation) {
	return nlohmann::json{{"schema", "gt-split-v1"}, {"train", std::move(train)},
		{"validation", std::move(validation)}};
}

void expectSplitError(const std::expected<TrainingSplitList, Error>& result,
	std::initializer_list<std::string_view> fragments) {
	REQUIRE_FALSE(result.has_value());
	CHECK(result.error().code == ErrorCode::ConfigLoadFailed);
	for (const std::string_view fragment : fragments)
		CHECK_MESSAGE(result.error().message.find(fragment) != std::string::npos,
			"错误消息缺片段 '" << fragment << "'： " << result.error().message);
}

}  // namespace

TEST_CASE("training_split：合法列表解析/归一化/顺序保留 + 查询正反锚") {
	TempSplitFile file{"valid"};
	// 含归一化等价写法：`./`、重复尾斜杠、`\\`
	file.writeJson(splitDoc(
		nlohmann::json::array({"seq/a", "./seq/b//", "seq\\c"}),
		nlohmann::json::array({"holdout/x", "holdout\\y/"})));
	auto loaded = loadTrainingSplitList(file.path());
	REQUIRE(loaded.has_value());
	REQUIRE(loaded->train.size() == 3u);
	CHECK(loaded->train[0] == "seq/a");
	CHECK(loaded->train[1] == "seq/b");
	CHECK(loaded->train[2] == "seq/c");
	REQUIRE(loaded->validation.size() == 2u);
	CHECK(loaded->validation[0] == "holdout/x");
	CHECK(loaded->validation[1] == "holdout/y");

	// 阳性锚（等价的多种写法都归一到同一角色）
	CHECK(trainingSplitRole(*loaded, "seq/a") == TrainingSplitRole::kTrain);
	CHECK(trainingSplitRole(*loaded, "seq//b/") == TrainingSplitRole::kTrain);
	CHECK(trainingSplitRole(*loaded, "./seq/c") == TrainingSplitRole::kTrain);
	CHECK(trainingSplitRole(*loaded, "seq\\c") == TrainingSplitRole::kTrain);
	CHECK(trainingSplitRole(*loaded, "seq/a/../b") == TrainingSplitRole::kTrain);
	CHECK(trainingSplitRole(*loaded, "holdout/x") == TrainingSplitRole::kValidation);
	CHECK(trainingSplitRole(*loaded, "holdout//y/") == TrainingSplitRole::kValidation);
	CHECK(trainingSplitRole(*loaded, "holdout/./y") == TrainingSplitRole::kValidation);
	CHECK(trainingSplitContains(*loaded, "seq/a"));
	CHECK(trainingSplitContains(*loaded, "holdout/y"));

	// 反锚（不在表里 / 非法查询形态）
	CHECK(trainingSplitRole(*loaded, "seq/d") == TrainingSplitRole::kNone);
	CHECK(trainingSplitRole(*loaded, "holdout") == TrainingSplitRole::kNone);
	CHECK(trainingSplitRole(*loaded, "seq") == TrainingSplitRole::kNone);
	CHECK_FALSE(trainingSplitContains(*loaded, "seq/d"));
	CHECK(trainingSplitRole(*loaded, "") == TrainingSplitRole::kNone);
	CHECK(trainingSplitRole(*loaded, "/seq/a") == TrainingSplitRole::kNone);
	CHECK(trainingSplitRole(*loaded, "\\seq\\a") == TrainingSplitRole::kNone);
	CHECK(trainingSplitRole(*loaded, "../seq/a") == TrainingSplitRole::kNone);
	CHECK(trainingSplitRole(*loaded, ".") == TrainingSplitRole::kNone);
	CHECK(trainingSplitRole(*loaded, "x/../seq/a") == TrainingSplitRole::kTrain);

	// 手工构造（未归一化项）也按同一份归一化比较
	const TrainingSplitList manual{{"./seq/Z"}, {"hold/x"}};
	CHECK(trainingSplitRole(manual, "seq/Z") == TrainingSplitRole::kTrain);
	CHECK(trainingSplitRole(manual, "hold//x/") == TrainingSplitRole::kValidation);
	CHECK(trainingSplitRole(manual, "seq/z") == TrainingSplitRole::kNone);

	// 归一化纯函数自证
	CHECK(trainingSplitNormalize("./a//b/") == "a/b");
	CHECK(trainingSplitNormalize("a\\b") == "a/b");
	CHECK(trainingSplitNormalize("a/../b") == "b");
	CHECK(trainingSplitNormalize("../a") == "../a");
	CHECK(trainingSplitNormalize(".") == "");
}

TEST_CASE("training_split：schema/根结构/未知根键/缺键逐项拒绝") {
	{
		TempSplitFile file{"bad_json"};
		file.writeText("<not-json>");
		expectSplitError(loadTrainingSplitList(file.path()), {"JSON", "解析失败", file.name()});
	}
	{
		TempSplitFile file{"missing_file"};
		expectSplitError(loadTrainingSplitList(file.path()), {"文件读不到", file.name()});
	}
	{
		TempSplitFile file{"not_object"};
		file.writeJson(nlohmann::json::array({"train"}));
		expectSplitError(loadTrainingSplitList(file.path()), {"根必须是对象", file.name()});
	}
	{
		TempSplitFile file{"missing_schema"};
		file.writeJson(nlohmann::json{
			{"train", nlohmann::json::array({"a"})}, {"validation", nlohmann::json::array({"b"})}});
		expectSplitError(loadTrainingSplitList(file.path()), {"schema", file.name()});
	}
	{
		TempSplitFile file{"schema_type"};
		file.writeJson(nlohmann::json{{"schema", 1}, {"train", nlohmann::json::array({"a"})},
			{"validation", nlohmann::json::array({"b"})}});
		expectSplitError(loadTrainingSplitList(file.path()), {"schema", "string"});
	}
	{
		TempSplitFile file{"bad_schema"};
		file.writeJson(nlohmann::json{{"schema", "gt-split-v2"},
			{"train", nlohmann::json::array({"a"})},
			{"validation", nlohmann::json::array({"b"})}});
		expectSplitError(loadTrainingSplitList(file.path()),
			{"gt-split-v2", "gt-split-v1", file.name()});
	}
	{
		TempSplitFile file{"unknown_root_key"};
		nlohmann::json doc = splitDoc(nlohmann::json::array({"a"}), nlohmann::json::array({"b"}));
		doc["extra"] = 1;
		file.writeJson(doc);
		expectSplitError(loadTrainingSplitList(file.path()), {"未知根键", "extra", file.name()});
	}
	{
		TempSplitFile file{"missing_train"};
		file.writeJson(nlohmann::json{
			{"schema", "gt-split-v1"}, {"validation", nlohmann::json::array({"b"})}});
		expectSplitError(loadTrainingSplitList(file.path()), {"missing key 'train'"});
	}
	{
		TempSplitFile file{"missing_validation"};
		file.writeJson(nlohmann::json{
			{"schema", "gt-split-v1"}, {"train", nlohmann::json::array({"a"})}});
		expectSplitError(loadTrainingSplitList(file.path()), {"missing key 'validation'"});
	}
}

TEST_CASE("training_split：列表形状与元素逐项拒绝（非数组/空数组/空串/类型错）") {
	{
		TempSplitFile file{"validation_not_array"};
		file.writeJson(nlohmann::json{{"schema", "gt-split-v1"},
			{"train", nlohmann::json::array({"a"})}, {"validation", "b"}});
		expectSplitError(loadTrainingSplitList(file.path()),
			{"key 'validation' must be an array"});
	}
	{
		TempSplitFile file{"empty_train"};
		file.writeJson(
			splitDoc(nlohmann::json::array(), nlohmann::json::array({"b"})));
		expectSplitError(loadTrainingSplitList(file.path()), {"train", "不得为空数组"});
	}
	{
		TempSplitFile file{"empty_validation"};
		file.writeJson(
			splitDoc(nlohmann::json::array({"a"}), nlohmann::json::array()));
		expectSplitError(loadTrainingSplitList(file.path()), {"validation", "不得为空数组"});
	}
	{
		TempSplitFile file{"empty_element"};
		file.writeJson(
			splitDoc(nlohmann::json::array({"a", ""}), nlohmann::json::array({"b"})));
		expectSplitError(loadTrainingSplitList(file.path()), {"train", "空字符串"});
	}
	{
		TempSplitFile file{"non_string_element"};
		file.writeJson(
			splitDoc(nlohmann::json::array({"a", 3}), nlohmann::json::array({"b"})));
		expectSplitError(loadTrainingSplitList(file.path()), {"train", "必须是字符串"});
	}
}

TEST_CASE("training_split：归一化后重复 / train-validation 重叠 / 相对路径 / 越根拒绝") {
	{
		TempSplitFile file{"dup_exact"};
		file.writeJson(
			splitDoc(nlohmann::json::array({"a", "a"}), nlohmann::json::array({"b"})));
		expectSplitError(loadTrainingSplitList(file.path()), {"train", "重复项", "a"});
	}
	{
		TempSplitFile file{"dup_normalized"};
		file.writeJson(
			splitDoc(nlohmann::json::array({"a", "./a/"}), nlohmann::json::array({"b"})));
		expectSplitError(loadTrainingSplitList(file.path()),
			{"train", "重复项", "归一化后 'a'"});
	}
	{
		TempSplitFile file{"dup_backslash"};
		file.writeJson(
			splitDoc(nlohmann::json::array({"a\\b", "a/b"}), nlohmann::json::array({"c"})));
		expectSplitError(loadTrainingSplitList(file.path()), {"train", "重复项", "a/b"});
	}
	{
		TempSplitFile file{"dup_dotdot"};
		file.writeJson(
			splitDoc(nlohmann::json::array({"a", "x/../a"}), nlohmann::json::array({"b"})));
		expectSplitError(loadTrainingSplitList(file.path()),
			{"train", "重复项", "归一化后 'a'"});
	}
	{
		TempSplitFile file{"dup_validation"};
		file.writeJson(
			splitDoc(nlohmann::json::array({"a"}), nlohmann::json::array({"b", "./b/"})));
		expectSplitError(loadTrainingSplitList(file.path()), {"validation", "重复项", "b"});
	}
	{
		TempSplitFile file{"overlap_exact"};
		file.writeJson(
			splitDoc(nlohmann::json::array({"a"}), nlohmann::json::array({"a"})));
		expectSplitError(loadTrainingSplitList(file.path()),
			{"validation", "与 train 重叠", "留出隔离"});
	}
	{
		TempSplitFile file{"overlap_normalized"};
		file.writeJson(splitDoc(nlohmann::json::array({"./seq/a//"}),
			nlohmann::json::array({"seq\\a"})));
		expectSplitError(loadTrainingSplitList(file.path()),
			{"validation", "重叠", "seq/a"});
	}
	{
		TempSplitFile file{"overlap_dotdot"};
		file.writeJson(splitDoc(nlohmann::json::array({"seq/a"}),
			nlohmann::json::array({"x/../seq/a"})));
		expectSplitError(loadTrainingSplitList(file.path()),
			{"validation", "重叠", "seq/a"});
	}
	{
		TempSplitFile file{"absolute_key"};
		file.writeJson(
			splitDoc(nlohmann::json::array({"/abs/a"}), nlohmann::json::array({"b"})));
		expectSplitError(loadTrainingSplitList(file.path()), {"train", "相对路径", "/abs/a"});
	}
	{
		TempSplitFile file{"absolute_backslash"};
		file.writeJson(
			splitDoc(nlohmann::json::array({"a"}), nlohmann::json::array({"\\abs\\b"})));
		expectSplitError(loadTrainingSplitList(file.path()), {"validation", "相对路径"});
	}
	{
		TempSplitFile file{"escape_root"};
		file.writeJson(
			splitDoc(nlohmann::json::array({"../x"}), nlohmann::json::array({"b"})));
		expectSplitError(loadTrainingSplitList(file.path()),
			{"train", "越出列表根", "../x"});
	}
	{
		TempSplitFile file{"escape_mid"};
		file.writeJson(
			splitDoc(nlohmann::json::array({"a"}), nlohmann::json::array({"a/../../b"})));
		expectSplitError(loadTrainingSplitList(file.path()), {"validation", "越出列表根"});
	}
	{
		TempSplitFile file{"normalize_empty"};
		file.writeJson(
			splitDoc(nlohmann::json::array({"."}), nlohmann::json::array({"b"})));
		expectSplitError(loadTrainingSplitList(file.path()), {"train", "归一化后为空"});
	}
	{
		TempSplitFile file{"normalize_empty_dotdot"};
		file.writeJson(
			splitDoc(nlohmann::json::array({"a/.."}), nlohmann::json::array({"b"})));
		expectSplitError(loadTrainingSplitList(file.path()), {"train", "归一化后为空"});
	}
}

}  // namespace Knodax
