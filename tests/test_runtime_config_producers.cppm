module;
#include <doctest/doctest.h>
#include <initializer_list>
#include <string>
#include <string_view>

/**
 * test_runtime_config_producers —— 运行配置的三枚 producer 单源解析器与派生字段重算判据
 * （kdxbase，纯 CPU 零设备）。
 *
 * ## 被测面
 *   ① `parseAoProducer` / `parseGiProducer` / `parseDiProducer`：各自合法值原样返回；
 *      非法值返回 `ConfigLoadFailed` 且错误消息点名键名与非法输入；
 *   ② `refreshRuntimeDerivedFields`：按当前 `aa` / `rtgi.denoise_shape` / `gi_producer`
 *      重算 `velocityField`（覆盖 profile 事后改写 gi_producer 的真实场景）。
 *
 * ## 期望值出处（独立于被测实现）
 *   - 合法值清单 = 各 producer 在 docs/raster_di_plan.md / ssgi_gtao_plan.md 的契约与
 *     configs/runtime.lua 键语义（auto/baked/realtime/ssgi、ray/gtao、auto/raster/restir）；
 *   - velocity 派生规则 = 三消费者并集（FSR / 去噪尾 / SSGI），只有显式 `"ssgi"` 拉起
 *     SSGI 消费者。
 *
 * ## 🔴 变异红线声明（哪个变异让我红）
 *   M1 `parse*Producer` 删任一合法值 / 放行非法值 / 错误消息不点名键名或输入 → 对应用例红；
 *   M2 `refreshRuntimeDerivedFields` 变成空操作 → 「先铺哨兵再刷新」的 velocity 断言红；
 *   M3 刷新不读 `aa` / `rtgiDenoiseShape` / `gi_producer` 任一项 → 对应来源的 true 断言红；
 *   M4 把 `gi_producer == "auto"` 误当 SSGI → auto 不拉起速度场的反向断言红。
 */
export module test_runtime_config_producers;

import kdxstd;
import runtime_config;
import vkerror;

namespace Knodax {
namespace {

/** 断言解析失败、错误码正确且消息点名键名与输入值。 */
void expectParseError(const std::expected<std::string, Error>& result, std::string_view key,
	std::string_view value) {
	REQUIRE_FALSE(result.has_value());
	CHECK(result.error().code == ErrorCode::ConfigLoadFailed);
	CHECK(result.error().message.find(key) != std::string::npos);
	const std::string got = "got \"" + std::string(value) + "\"";
	CHECK_MESSAGE(result.error().message.find(got) != std::string::npos,
		"错误消息缺 " << got << "：" << result.error().message);
}

}  // namespace

TEST_CASE("runtime_config：parseAoProducer 合法值原样返回 / 非法值点名") {
	for (const std::string_view legal : {"ray", "gtao"}) {
		const auto parsed = parseAoProducer(legal);
		REQUIRE(parsed.has_value());
		CHECK(*parsed == legal);
	}
	for (const std::string_view illegal : {"ssao", "GTAO", "ray ", ""})
		expectParseError(parseAoProducer(illegal), "ao_producer", illegal);
}

TEST_CASE("runtime_config：parseGiProducer 合法值原样返回 / 非法值点名") {
	for (const std::string_view legal : {"auto", "baked", "realtime", "ssgi"}) {
		const auto parsed = parseGiProducer(legal);
		REQUIRE(parsed.has_value());
		CHECK(*parsed == legal);
	}
	for (const std::string_view illegal : {"gtao", "SSGI", "realtime ", ""})
		expectParseError(parseGiProducer(illegal), "gi_producer", illegal);
}

TEST_CASE("runtime_config：parseDiProducer 合法值原样返回 / 非法值点名") {
	for (const std::string_view legal : {"auto", "raster", "restir"}) {
		const auto parsed = parseDiProducer(legal);
		REQUIRE(parsed.has_value());
		CHECK(*parsed == legal);
	}
	for (const std::string_view illegal : {"gtao", "ray", "raster ", ""})
		expectParseError(parseDiProducer(illegal), "di_producer", illegal);
}

TEST_CASE("runtime_config：refreshRuntimeDerivedFields 按三来源重算 velocityField") {
	// 阳性锚点：先把哨兵铺成 false，再让 ssgi 把它翻成 true。
	RuntimeConfig cfg;
	cfg.aa = AaMode::off;
	cfg.rtgiDenoiseShape = false;
	cfg.giProducer = "ssgi";
	cfg.velocityField = false;
	REQUIRE_FALSE(cfg.velocityField);
	refreshRuntimeDerivedFields(cfg);
	CHECK(cfg.velocityField);

	// 反向：先把哨兵铺成 true，再让 baked 把它翻回 false（证明不是只置真）。
	cfg.giProducer = "baked";
	cfg.velocityField = true;
	REQUIRE(cfg.velocityField);
	refreshRuntimeDerivedFields(cfg);
	CHECK_FALSE(cfg.velocityField);

	// auto 不是 SSGI（只有显式 "ssgi" 走 SSGI 消费者）。
	cfg.giProducer = "auto";
	cfg.velocityField = true;
	refreshRuntimeDerivedFields(cfg);
	CHECK_FALSE(cfg.velocityField);

	// 另两个消费者同样经刷新函数生效：aa=fsr 与 rtgi.denoise_shape 各自单独拉起。
	cfg.aa = AaMode::fsr;
	cfg.velocityField = false;
	refreshRuntimeDerivedFields(cfg);
	CHECK(cfg.velocityField);
	cfg.aa = AaMode::off;
	cfg.rtgiDenoiseShape = true;
	cfg.velocityField = false;
	refreshRuntimeDerivedFields(cfg);
	CHECK(cfg.velocityField);
}

}  // namespace Knodax
