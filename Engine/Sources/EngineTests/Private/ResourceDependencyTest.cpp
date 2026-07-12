#include <gtest/gtest.h>

#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnAsset/AssetFile.h>

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// ResourceManager の解決/寿命/依存逆引きの検証(実 .znasset を temp へ書いてロードする)。
// - 正本は Guid キー(path は副索引)・Invalidate → 再ロードで新インスタンス
// - imports 逆引き(DetachDependents): 被参照は未ロードでもよい(パス後着の再解決)、
//   detach 済み Resource の imports は索引に残らない(stale dependent 防止)
namespace
{
	struct TestResA final : zen::Resource
	{
		static constexpr uint32_t kTypeId{ 0x54525341u }; // 'TRSA'
		static inline int liveCount{ 0 };
		TestResA() { ++liveCount; }
		// dtor 定義で暗黙 move が消える(copy にフォールバック)ため、コピーも数える(Add の値運搬経路)。
		TestResA(const TestResA& other) : Resource(other) { ++liveCount; }
		~TestResA() override { --liveCount; }
		[[nodiscard]] uint32_t TypeId() const noexcept override { return kTypeId; }
		bool Serialize(const zen::ResourceLoadContext&) override { return true; }
	};

	struct TestResB final : zen::Resource
	{
		static constexpr uint32_t kTypeId{ 0x54525342u }; // 'TRSB'
		[[nodiscard]] uint32_t TypeId() const noexcept override { return kTypeId; }
		bool Serialize(const zen::ResourceLoadContext&) override { return true; }
	};

	class ResourceDependencyTest : public ::testing::Test
	{
	protected:
		void SetUp() override
		{
			const auto* info{ ::testing::UnitTest::GetInstance()->current_test_info() };
			ASSERT_EQ(TestResA::liveCount, 0); // 前テストの取りこぼし検出(隔離)
			_dir = std::filesystem::path{ ::testing::TempDir() } / "ZenResourceDependencyTest" / info->name();
			std::filesystem::create_directories(_dir);
			_manager.RegisterResourceType<TestResA>();
			_manager.RegisterResourceType<TestResB>();
		}

		void TearDown() override
		{
			std::error_code ec{};
			std::filesystem::remove_all(_dir, ec); // 失敗しても他テストへ影響なし(temp 配下)
		}

		/** imports 宣言付きの最小 .znasset を書き、絶対パスを返す。 */
		[[nodiscard]] std::u8string WriteAsset(const char* name, const zen::Guid& guid, uint32_t typeId,
			std::vector<zen::Guid> imports = {})
		{
			zen::AssetFileHeader header{};
			header.assetGuid = guid;
			header.assetTypeId = typeId;
			header.imports = std::move(imports);
			const std::byte payload[4]{}; // 中身はテスト型が読まない(Serialize は常に成功)
			const std::u8string path{ (_dir / name).u8string() };
			EXPECT_TRUE(zen::SaveAssetFile(path.c_str(), header, zen::Span<const std::byte>{ payload, sizeof(payload) }));
			return path;
		}

		std::filesystem::path _dir{};
		zen::ResourceManager _manager{};
	};

	TEST_F(ResourceDependencyTest, GuidKeyedCanonicalSharesAcrossPathAndGuid)
	{
		const zen::Guid guidA{ 0x11u, 0x1u };
		const std::u8string path{ WriteAsset("a.znasset", guidA, TestResA::kTypeId) };
		_manager.RegisterGuidPath(guidA, path);

		const zen::TResourcePtr<TestResA> byGuid{ _manager.LoadByGuid<TestResA>(guidA) };
		ASSERT_TRUE(byGuid.IsValid());
		EXPECT_EQ(byGuid.AssetId(), guidA);

		// path 経由・Guid 経由とも同一正本を共有する(path は副索引)。
		const zen::TResourcePtr<TestResA> byPath{ _manager.Load<TestResA>(path.c_str()) };
		EXPECT_EQ(byPath.Get(), byGuid.Get());
		EXPECT_EQ(_manager.LoadByGuid<TestResA>(guidA).Get(), byGuid.Get());

		// 型不一致は空(正本は生きたまま)。
		EXPECT_FALSE(_manager.LoadByGuid<TestResB>(guidA).IsValid());
		EXPECT_EQ(TestResA::liveCount, 1);
	}

	TEST_F(ResourceDependencyTest, InvalidateDetachesAndReloadsNewInstance)
	{
		const zen::Guid guidA{ 0x22u, 0x1u };
		_manager.RegisterGuidPath(guidA, WriteAsset("a.znasset", guidA, TestResA::kTypeId));

		zen::TResourcePtr<TestResA> old{ _manager.LoadByGuid<TestResA>(guidA) };
		ASSERT_TRUE(old.IsValid());

		EXPECT_TRUE(_manager.Invalidate(guidA).detached);
		EXPECT_EQ(_manager.Invalidate(guidA).detached, false); // 冪等(2回目は no-op)

		// 再ロード = 新インスタンス。旧世代は参照が生かす。
		const zen::TResourcePtr<TestResA> fresh{ _manager.LoadByGuid<TestResA>(guidA) };
		ASSERT_TRUE(fresh.IsValid());
		EXPECT_NE(fresh.Get(), old.Get());
		EXPECT_EQ(TestResA::liveCount, 2);

		// 旧参照を放す → dead row → drain で回収(正本 fresh は残る)。
		old = zen::TResourcePtr<TestResA>{};
		_manager.DrainDeadResources();
		EXPECT_EQ(TestResA::liveCount, 1);
	}

	TEST_F(ResourceDependencyTest, DetachDependentsResolvesLateArrivingImport)
	{
		// B(material 相当)が A(texture 相当)を imports 宣言。A のパスは未登録のままロードする。
		const zen::Guid guidA{ 0x33u, 0x1u };
		const zen::Guid guidB{ 0x33u, 0x2u };
		const std::u8string pathA{ WriteAsset("a.znasset", guidA, TestResA::kTypeId) };
		_manager.RegisterGuidPath(guidB, WriteAsset("b.znasset", guidB, TestResB::kTypeId, { guidA }));

		const zen::TResourcePtr<TestResB> firstB{ _manager.LoadByGuid<TestResB>(guidB) };
		ASSERT_TRUE(firstB.IsValid()); // import 未解決でもロード自体は成功(preload は失敗しても続行)
		EXPECT_FALSE(_manager.LoadByGuid<TestResA>(guidA).IsValid());

		// A のパス後着 → A を import するロード済み B が detach される(A 自体は未ロードでも逆引きが効く)。
		_manager.RegisterGuidPath(guidA, pathA);
		const auto detached{ _manager.DetachDependents(guidA) };
		ASSERT_EQ(detached.size(), 1u);
		EXPECT_EQ(detached[0].guid, guidB);
		EXPECT_EQ(detached[0].typeId, TestResB::kTypeId);

		// 再解決: B の再ロードは新インスタンスで、今度は A の preload も成功している。
		const zen::TResourcePtr<TestResB> freshB{ _manager.LoadByGuid<TestResB>(guidB) };
		ASSERT_TRUE(freshB.IsValid());
		EXPECT_NE(freshB.Get(), firstB.Get());
		EXPECT_TRUE(_manager.LoadByGuid<TestResA>(guidA).IsValid());
	}

	TEST_F(ResourceDependencyTest, InvalidateRemovesStaleDependents)
	{
		// detach/reload 時に旧 imports が逆引きから外れないと、無関係の再ロードが誘発される(regression)。
		const zen::Guid guidA{ 0x44u, 0x1u };
		const zen::Guid guidB{ 0x44u, 0x2u };
		_manager.RegisterGuidPath(guidB, WriteAsset("b.znasset", guidB, TestResB::kTypeId, { guidA }));

		ASSERT_TRUE(_manager.LoadByGuid<TestResB>(guidB).IsValid());
		EXPECT_TRUE(_manager.Invalidate(guidB).detached);

		// B は detach 済み → A の dependents に stale で残っていないこと。
		EXPECT_TRUE(_manager.DetachDependents(guidA).empty());

		// 再ロードで逆引きが張り直される。
		ASSERT_TRUE(_manager.LoadByGuid<TestResB>(guidB).IsValid());
		const auto detached{ _manager.DetachDependents(guidA) };
		ASSERT_EQ(detached.size(), 1u);
		EXPECT_EQ(detached[0].guid, guidB);
	}

	TEST_F(ResourceDependencyTest, ProceduralAddGetsSyntheticIdentity)
	{
		// Guid 未設定の Add は合成 Guid を採番し、正本キー/AssetId/LoadByGuid の identity が揃う。
		const zen::TResourcePtr<TestResA> added{ _manager.Add<TestResA>(TestResA{}) };
		ASSERT_TRUE(added.IsValid());
		EXPECT_TRUE(added.AssetId().IsValid());
		EXPECT_EQ(_manager.LoadByGuid<TestResA>(added.AssetId()).Get(), added.Get());

		// 明示 Guid はそのまま(DevContent の固定 Guid fallback 経路)。
		TestResA fixed{};
		fixed.SetSourceGuid(zen::Guid{ 0x55u, 0x1u });
		const zen::TResourcePtr<TestResA> pinned{ _manager.Add<TestResA>(std::move(fixed)) };
		EXPECT_EQ(pinned.AssetId(), (zen::Guid{ 0x55u, 0x1u }));
	}

	TEST_F(ResourceDependencyTest, PayloadReadFailureFailsLoad)
	{
		// payload が読めないファイル(切り詰め)は空 payload で Serialize へ進まず、ロード失敗になる。
		const zen::Guid guidA{ 0x66u, 0x1u };
		const std::u8string path{ WriteAsset("a.znasset", guidA, TestResA::kTypeId) };
		const std::optional<zen::AssetFileHeader> header{ zen::ReadAssetFileHeader(path.c_str()) };
		ASSERT_TRUE(header.has_value());
		ASSERT_GT(header->payloadLength, 0u);
		std::filesystem::resize_file(std::filesystem::path{ path }, header->payloadOffset);

		EXPECT_FALSE(_manager.Load<TestResA>(path.c_str()).IsValid());
	}
}
