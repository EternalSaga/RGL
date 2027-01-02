/**
 * test_editor_channel —— 编辑器 → 引擎通道的**所有权与合并语义**判据（纯 CPU，零设备）。
 *
 * 被测 = kdx/game/editor/protocol/editor_channel.cppm。这里不接 Vulkan / registry / UI，也不实现真 doc；
 * 撤销、拾取都在编辑器侧本地完成，通道只负责把「最新」快照交给引擎帧首取走。
 *
 * 契约：generation 是编辑器分配的**单调递增发布序号（消息 id）**，不是 doc 内容版本。
 * 撤销重放旧内容必须领新序号（本文件：原版 1..100，重放 101..180）；压力用例的单调
 * 断言就是这条契约的阳性锚点。view 带 docGeneration，适用性由引擎侧裁决，通道不做。
 *
 * 变异红线（每条用例要抓住什么变异）：
 *   1. 覆盖写改成保留旧快照 → 1000 版用例的 gen=1000 红；
 *   2. take 不消费槽 → 「第二次 take 为空」红；
 *   3. publishView 顺手推进 doc → view/doc 独立用例红；
 *   4. 撤销走通道（而不是编辑器本地 pop）→ 撤销用例里「内核仍见序号 100」红；
 *   5. 重放沿用旧序号 1..80 → 撤销用例的「序号 101..180 / gen=180」红；
 *   6. pickLocal 多接一个 EditorChannel 参数 → 函数指针类型的 static_assert 编译红；
 *   7. 队满阻塞或扩容 → 队满用例红；
 *   8. viewIsApplicable 改成 < 或反向比较 → view 适用性用例的正反两半红；
 *   9. 跨线程丢失/撕裂 → 压力用例的单调 + payload 自洽 + 最终 gen 红（对无锁实现是
 *      概率性红，不是确定性红；确定性判据来自 1/2/3/5/7/8，无锁靠代码审查排除）。
 */
module;
#include <doctest/doctest.h>
export module test_editor_channel;

import kdxstd;
import editor_channel;

using namespace Knodax;

namespace {

/** FNV-1a（测试侧独立实现的哈希，不读被测模块的任何函数）。 */
uint64_t fnv1a(std::string_view bytes) {
	uint64_t hash = 14695981039346656037ull;
	for (const char c : bytes) {
		hash ^= static_cast<uint8_t>(c);
		hash *= 1099511628211ull;
	}
	return hash;
}

/** 玩具 doc：4×4 网格，cellId[y][x]，0 = 空格。拾取完全在编辑器内存里完成。 */
struct ToyDoc {
	uint64_t cellId[4][4]{};
};

/** 一条 2D 射线（起点 + 方向），测试用的最小拾取输入。 */
struct Ray {
	double ox = 0.0;
	double oy = 0.0;
	double dx = 0.0;
	double dy = 0.0;
};

ToyDoc makeToyDoc() {
	ToyDoc doc{};
	for (int y = 0; y < 4; ++y)
		for (int x = 0; x < 4; ++x)
			doc.cellId[y][x] = static_cast<uint64_t>(100 + y * 4 + x);
	doc.cellId[0][2] = 0;  // 特意留一个空格：射线打中它必须返回空
	return doc;
}

/**
 * 本地拾取纯函数：给 doc 和射线，返回命中的格子 id（空格/脱靶为空）。
 * 参数表里没有 EditorChannel —— 拾取不需要引擎见过这一版 doc。
 */
std::optional<uint64_t> pickLocal(const ToyDoc& doc, const Ray& ray) {
	double tEnter = 0.0;
	double tExit = std::numeric_limits<double>::infinity();
	const double origin[2] = {ray.ox, ray.oy};
	const double direction[2] = {ray.dx, ray.dy};
	for (int axis = 0; axis < 2; ++axis) {
		if (direction[axis] == 0.0) {
			if (origin[axis] < 0.0 || origin[axis] > 4.0)
				return std::nullopt;
			continue;
		}
		double t0 = (0.0 - origin[axis]) / direction[axis];
		double t1 = (4.0 - origin[axis]) / direction[axis];
		if (t0 > t1) {
			const double swap = t0;
			t0 = t1;
			t1 = swap;
		}
		tEnter = std::max(tEnter, t0);
		tExit = std::min(tExit, t1);
		if (tEnter > tExit)
			return std::nullopt;
	}
	const double px = ray.ox + ray.dx * std::max(tEnter, 0.0);
	const double py = ray.oy + ray.dy * std::max(tEnter, 0.0);
	const int ix = std::clamp(static_cast<int>(px), 0, 3);
	const int iy = std::clamp(static_cast<int>(py), 0, 3);
	const uint64_t id = doc.cellId[iy][ix];
	return id == 0 ? std::nullopt : std::optional<uint64_t>{id};
}

// 函数指针类型逐字钉住：拾取的签名里不存在通道，想加第三参必须先改这行断言。
using PickFn = std::optional<uint64_t> (*)(const ToyDoc&, const Ray&);
static_assert(std::is_same_v<decltype(&pickLocal), PickFn>,
	"pickLocal 只吃 (doc, ray)：拾取不依赖 EditorChannel");

/**
 * 引擎侧裁决的纯函数镜像：这份 view 所依据的 doc 必须已经应用才可用（含等号）。
 * 通道本体不调用它（哑通道），只把 docGeneration 随 view 原样送过去。
 */
bool viewIsApplicable(const ViewSnapshot& view, uint64_t lastAppliedDocGeneration) {
	return view.docGeneration <= lastAppliedDocGeneration;
}

using ApplicableFn = bool (*)(const ViewSnapshot&, uint64_t);
static_assert(std::is_same_v<decltype(&viewIsApplicable), ApplicableFn>,
	"viewIsApplicable 只吃 (view, 已应用 doc 序号)：裁决不经过 EditorChannel");

std::string payloadOf(uint64_t version) {
	return std::string("v") + std::to_string(version) + std::string("-body");
}

}  // namespace

TEST_CASE("editor_channel：覆盖写 1000 版，第一次 take 拿 gen=1000，第二次为空") {
	EditorChannel channel;
	uint64_t dropped = 0;
	for (uint64_t generation = 1; generation <= 1000; ++generation) {
		dropped += channel.publishDoc(DocSnapshot{.generation = generation,
			.payload = std::string("payload-") + std::to_string(generation)});
	}
	// 期望值独立于实现：单槽覆盖写，每次覆盖一个未取走的旧版 ⇒ 1000-1 次丢弃。
	CHECK(dropped == 999);
	std::cout << "editor_channel: 1000 次发布丢弃的旧 generation = " << dropped << "\n";
	const auto taken = channel.takeDoc();
	REQUIRE(taken.has_value());
	CHECK(taken->generation == 1000);
	CHECK(taken->payload == "payload-1000");
	CHECK_FALSE(channel.takeDoc().has_value());  // 反向：取走后不重复给
}

TEST_CASE("editor_channel 反向：后发布的覆盖先发布的（按调用顺序，不比较 generation）") {
	EditorChannel channel;
	channel.publishDoc(DocSnapshot{.generation = 7, .payload = "old"});
	channel.publishDoc(DocSnapshot{.generation = 8, .payload = "new"});
	const auto taken = channel.takeDoc();
	REQUIRE(taken.has_value());
	CHECK(taken->generation == 8);
	CHECK(taken->payload == "new");
	CHECK_FALSE(channel.takeDoc().has_value());

	// 不要给 publishDoc 加 generation 守卫：撤销重放是「旧内容 + 新序号」。
	// 例如把序号当作内容版本并要求内容递增，下面这条 9 号（内容是 "old"）就会被拒，
	// 撤销用例的重放 101..180 也会跟着被拒。
	channel.publishDoc(DocSnapshot{.generation = 9, .payload = "old"});
	const auto replay = channel.takeDoc();
	REQUIRE(replay.has_value());
	CHECK(replay->generation == 9);
	CHECK(replay->payload == "old");
}

TEST_CASE("editor_channel：publishView 不推进 doc 发布序号，两槽各自覆盖") {
	EditorChannel channel;
	uint64_t viewDropped = 0;
	for (uint64_t generation = 1; generation <= 100; ++generation) {
		ViewSnapshot view;
		view.generation = generation;
		view.docGeneration = generation;  // 编辑器先 publishDoc(generation) 再发布这份 view
		view.camera.eye[0] = static_cast<double>(generation);
		view.selection.push_back(1);
		view.selection.push_back(2);
		view.hover = generation;
		viewDropped += channel.publishView(std::move(view));
	}
	CHECK(viewDropped == 99);
	CHECK_FALSE(channel.takeDoc().has_value());  // view 的 100 次发布没碰 doc 槽
	const auto view = channel.takeView();
	REQUIRE(view.has_value());
	CHECK(view->generation == 100);
	CHECK(view->docGeneration == 100);  // 关联字段随快照一起送，通道不改它
	CHECK(viewIsApplicable(*view, 100));
	CHECK(view->camera.eye[0] == 100.0);
	REQUIRE(view->selection.size() == 2);
	CHECK(view->selection[0] == 1);
	CHECK(view->selection[1] == 2);
	REQUIRE(view->hover.has_value());
	CHECK(*view->hover == 100);
	CHECK_FALSE(channel.takeView().has_value());
	// 反向半边：doc 发布也不会搅动 view 槽
	channel.publishDoc(DocSnapshot{.generation = 500, .payload = "doc"});
	CHECK_FALSE(channel.takeView().has_value());
}

TEST_CASE("editor_channel：view 适用性纯函数（docGeneration <= 已应用 doc 序号）") {
	ViewSnapshot view;
	view.generation = 7;
	view.docGeneration = 41;
	CHECK(viewIsApplicable(view, 41));   // 边界含等号：刚应用完它依据的那版，可用
	CHECK(viewIsApplicable(view, 100));  // 引擎已更新到更新版，旧 view 仍可用
	CHECK_FALSE(viewIsApplicable(view, 40));  // 反向：view 引用比已应用更新的 doc，不可用

	// 引擎落后时不靠 channel 问：view 自己带着 docGeneration，裁决是纯函数。
	EditorChannel channel;
	channel.publishView(view);
	const auto taken = channel.takeView();
	REQUIRE(taken.has_value());
	CHECK(taken->docGeneration == 41);
	CHECK_FALSE(viewIsApplicable(*taken, 40));
}

TEST_CASE("editor_channel：撤销在编辑器侧完成，重放序号 101..180，哈希 = 第 80 版") {
	EditorChannel channel;
	std::vector<std::string> history;
	for (uint64_t version = 1; version <= 100; ++version) {
		history.push_back(payloadOf(version));
		channel.publishDoc(DocSnapshot{.generation = version, .payload = history.back()});
	}

	// 阳性锚点自证：先铺一个被测动作绝不可能产出的哨兵，铺完立刻回读并断言它与期望不同。
	const std::string sentinel = "IMPOSSIBLE-ANCHOR";
	const uint64_t sentinelHash = fnv1a(sentinel);
	const uint64_t expectedHash = fnv1a(payloadOf(80));
	REQUIRE(sentinelHash != expectedHash);

	for (int i = 0; i < 20; ++i)
		history.pop_back();  // 纯编辑器侧：这里一行通道 API 都没有
	REQUIRE(history.size() == 80);
	CHECK(fnv1a(history.back()) == expectedHash);

	// 内核没见过撤销：槽里仍是编辑器最后一次发布（序号 100）。
	const auto stale = channel.takeDoc();
	REQUIRE(stale.has_value());
	CHECK(stale->generation == 100);

	// 重放的是旧内容，但必须领新序号：接着 100 往后排，101..180（消息 id，不是内容版本）。
	const uint64_t replayBase = stale->generation + 1;
	REQUIRE(replayBase == 101);
	uint64_t replayDropped = 0;
	for (size_t i = 0; i < history.size(); ++i) {
		replayDropped += channel.publishDoc(DocSnapshot{
			.generation = replayBase + static_cast<uint64_t>(i), .payload = history[i]});
	}
	CHECK(replayDropped == 79);  // 槽已空，第一版不丢弃旧值，其余 79 版各覆盖一次
	std::cout << "editor_channel: 撤销重放发布序号 = " << replayBase << ".."
	          << (replayBase + static_cast<uint64_t>(history.size()) - 1)
	          << "，丢弃的旧序号 = " << replayDropped << "\n";
	const auto replayed = channel.takeDoc();
	REQUIRE(replayed.has_value());
	CHECK(replayed->generation == 180);
	CHECK(fnv1a(replayed->payload) == expectedHash);
	CHECK(fnv1a(replayed->payload) != sentinelHash);
	CHECK(fnv1a(payloadOf(100)) != expectedHash);  // 区分力：第 100 版不能也通过
}

TEST_CASE("editor_channel 本地拾取：点中期望格子，脱靶与空格返回空") {
	const ToyDoc doc = makeToyDoc();
	const auto hit00 = pickLocal(doc, Ray{.ox = -1.0, .oy = 0.5, .dx = 1.0, .dy = 0.0});
	REQUIRE(hit00.has_value());
	CHECK(*hit00 == 100);  // cellId[0][0]
	const auto hit20 = pickLocal(doc, Ray{.ox = -1.0, .oy = 2.5, .dx = 1.0, .dy = 0.0});
	REQUIRE(hit20.has_value());
	CHECK(*hit20 == 108);  // cellId[2][0]
	CHECK_FALSE(pickLocal(doc, Ray{.ox = 5.0, .oy = 2.5, .dx = 1.0, .dy = 0.0}).has_value());
	CHECK_FALSE(pickLocal(doc, Ray{.ox = 2.5, .oy = -1.0, .dx = 0.0, .dy = 1.0}).has_value());
}

TEST_CASE("editor_channel：试玩生命周期 Start → Running → Stop → Stopped，doc 发布序号不变") {
	EditorChannel channel;
	channel.publishDoc(DocSnapshot{.generation = 41, .payload = "scene"});
	REQUIRE(channel.pushRunCommand(
		RunCommand{.kind = RunCommandKind::Start, .docGeneration = 41}));
	const auto start = channel.takeRunCommand();
	REQUIRE(start.has_value());
	CHECK(start->kind == RunCommandKind::Start);
	CHECK(start->docGeneration == 41);
	CHECK_FALSE(channel.takeRunCommand().has_value());  // 命令取走即消费

	channel.publishStatus(RunStatus{.kind = RunStatusKind::Running, .reason = ""});
	const auto running = channel.latestStatus();
	REQUIRE(running.has_value());
	CHECK(running->kind == RunStatusKind::Running);
	CHECK(channel.latestStatus()->kind == RunStatusKind::Running);  // 窥视不消费

	REQUIRE(channel.pushRunCommand(
		RunCommand{.kind = RunCommandKind::Stop, .docGeneration = 41}));
	const auto stop = channel.takeRunCommand();
	REQUIRE(stop.has_value());
	CHECK(stop->kind == RunCommandKind::Stop);

	channel.publishStatus(RunStatus{.kind = RunStatusKind::Stopped, .reason = ""});
	CHECK(channel.latestStatus()->kind == RunStatusKind::Stopped);
	channel.publishApplyReport(ApplyReport{
		.generation = 41, .ok = true, .failedDocId = "", .reason = ""});
	const auto report = channel.latestApplyReport();
	REQUIRE(report.has_value());
	CHECK(report->generation == 41);
	CHECK(report->ok);
	CHECK(channel.latestApplyReport()->ok);  // 窥视不消费

	const auto doc = channel.takeDoc();
	REQUIRE(doc.has_value());
	CHECK(doc->generation == 41);  // 生命周期没有推进 doc
	CHECK_FALSE(channel.takeDoc().has_value());
}

TEST_CASE("editor_channel 反向：命令队满返回 false，不阻塞也不扩容") {
	EditorChannel channel;
	for (size_t i = 0; i < EditorChannel::kRunCommandCapacity; ++i) {
		REQUIRE(channel.pushRunCommand(RunCommand{
			.kind = RunCommandKind::Start, .docGeneration = static_cast<uint64_t>(i)}));
	}
	CHECK_FALSE(channel.pushRunCommand(
		RunCommand{.kind = RunCommandKind::Stop, .docGeneration = 999}));
	CHECK(channel.takeRunCommand().has_value());
	CHECK(channel.pushRunCommand(
		RunCommand{.kind = RunCommandKind::Stop, .docGeneration = 1000}));

	std::vector<uint64_t> generations;
	while (const auto command = channel.takeRunCommand())
		generations.push_back(command->docGeneration);
	CHECK(generations.size() == EditorChannel::kRunCommandCapacity);
	CHECK(generations.front() == 1);     // FIFO：被拒的 999 没混进队列
	CHECK(generations.back() == 1000);
}

TEST_CASE("editor_channel 双线程压力：1 生产者 ×10000 / 1 消费者，最终 gen 必见且单调不减") {
	constexpr uint64_t kFinal = 10000;
	constexpr uint64_t kMaxEmptySpins = 5000000;  // 兜底：绝不无限等（不是耗时断言）
	EditorChannel channel;
	std::atomic<bool> producerDone{false};
	std::atomic<uint64_t> lastSeen{0};
	std::atomic<bool> monotonic{true};
	std::atomic<bool> coherent{true};
	std::atomic<uint64_t> takenCount{0};
	std::atomic<uint64_t> emptySpins{0};
	std::atomic<bool> spinOut{false};

	std::thread producer([&] {
		for (uint64_t generation = 1; generation <= kFinal; ++generation) {
			channel.publishDoc(DocSnapshot{.generation = generation,
				.payload = std::string("p") + std::to_string(generation)});
		}
		producerDone.store(true);
	});
	std::thread consumer([&] {
		while (!producerDone.load() || lastSeen.load() < kFinal) {
			const auto doc = channel.takeDoc();
			if (!doc) {
				if (++emptySpins > kMaxEmptySpins) {
					spinOut.store(true);
					break;
				}
				std::this_thread::yield();  // 不 sleep、不耗时断言
				continue;
			}
			emptySpins.store(0);
			const uint64_t generation = doc->generation;
			const uint64_t previous = lastSeen.load();  // 单一消费者：不会有并发写
			if (generation < previous)
				monotonic.store(false);
			// generation 与 payload 必须来自同一次 publish（mutex 不得撕裂快照）
			if (doc->payload != std::string("p") + std::to_string(generation))
				coherent.store(false);
			lastSeen.store(generation);
			++takenCount;
		}
	});
	producer.join();
	consumer.join();  // 有限循环 + 兜底计数 ⇒ join 有界

	std::cout << "editor_channel: 压力测试最终 generation = " << lastSeen.load()
	          << "，取走次数 = " << takenCount.load() << "\n";
	CHECK_FALSE(spinOut.load());
	// 契约阳性锚点：generation 是发布序号，consumer 见到的必须单调不减；
	// 撤销重放旧内容也只领新序号，不会让序号倒退（见撤销用例 101..180）。
	CHECK(monotonic.load());
	CHECK(coherent.load());
	CHECK(lastSeen.load() == kFinal);
	CHECK(takenCount.load() > 0);
	CHECK_FALSE(channel.takeDoc().has_value());  // 终版被取走后不重复给
}
