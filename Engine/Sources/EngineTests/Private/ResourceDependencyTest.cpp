#include <ZnEngine/Assets/Resource.h>
#include <cstdint>
#include <ZnCore/Misc/Guid.h>
#include <ZnEngine/Assets/ResourceId.h>
#include <ZnEngine/Assets/ResourceLoadRequest.h>
#include <gtest/gtest.h>

#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnAsset/AssetFile.h>

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

// ResourceManager v2(行状態機械)の解決/寿命/Reload の検証(実 .znasset を temp へ書いてロードする)。
// - 正本は Guid キー・Reload → 再ロードで新インスタンス(旧世代は残った参照が生かす)
// - Reload は対象+import する全ロード済み Resource を 1 トランザクションで detach+再キュー
// - AddProcedural は合成 Guid 採番+依存なし Ready
namespace
{
	struct TestResA final : zen::Resource
	{
		ZN_ASSET_TYPE(u8"Test.DepResA");
		static inline int liveCount{ 0 };
		TestResA() { ++liveCount; }
		// dtor 定義で暗黙 move が消える(copy にフォールバック)ため、コピーも数える(AddProcedural の値運搬経路)。
		TestResA(const TestResA& other) : Resource(other) { ++liveCount; }
		~TestResA() override { --liveCount; }
		bool LoadProduct(zen::ResourceLoadContext&) override { return true; }
	};

	struct TestResB final : zen::Resource
	{
		ZN_ASSET_TYPE(u8"Test.DepResB");
		bool LoadProduct(zen::ResourceLoadContext&) override { return true; }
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
		[[nodiscard]] std::u8string WriteAsset(const char* name, const zen::Guid& guid, zen::AssetTypeId typeId,
			std::vector<zen::Guid> imports = {})
		{
			zen::AssetFileHeader header{};
			header.assetGuid = guid;
			header.assetTypeId = typeId;
			for (const zen::Guid& import : imports)
			{
				header.imports.push_back(zen::AssetImportRow{ .guid = import, .kind = zen::AssetRefKind::Hard });
			}
			const std::byte payload[4]{}; // 中身はテスト型が読まない(Serialize は常に成功)
			const std::u8string path{ (_dir / name).u8string() };
			EXPECT_TRUE(zen::SaveAssetFile(path.c_str(), header, zen::Span<const std::byte>{ payload, sizeof(payload) }));
			return path;
		}

		std::filesystem::path _dir{};
		zen::ResourceManager _manager{};
	};

	TEST_F(ResourceDependencyTest, LoadSyncSharesCanonicalAndChecksType)
	{
		const zen::ResourceId guidA{ zen::Guid::Generate() };
		_manager.RegisterAssetPath(guidA, WriteAsset("a.znasset", guidA.value, TestResA::kTypeId));

		const zen::TResourcePtr<TestResA> first{ _manager.LoadSync<TestResA>(guidA) };
		ASSERT_TRUE(first.IsValid());
		EXPECT_EQ(_manager.GetState(guidA), zen::ResourceState::ReadyWithHardDeps);

		// 正本共有(再ロードしない)+ TryGet は状態観測と分離した純参照。
		EXPECT_EQ(_manager.LoadSync<TestResA>(guidA).Get(), first.Get());
		EXPECT_EQ(_manager.TryGet<TestResA>(guidA).Get(), first.Get());

		// 型不一致は空(TypeId 照合)。
		EXPECT_FALSE(_manager.TryGet<TestResB>(guidA).IsValid());
	}

	TEST_F(ResourceDependencyTest, ReloadDetachesAndLoadsNewGeneration)
	{
		const zen::ResourceId guidA{ zen::Guid::Generate() };
		_manager.RegisterAssetPath(guidA, WriteAsset("a.znasset", guidA.value, TestResA::kTypeId));

		zen::TResourcePtr<TestResA> old{ _manager.LoadSync<TestResA>(guidA) };
		ASSERT_TRUE(old.IsValid());

		// Reload = detach(型不問)+新世代の再ロード投入(1 トランザクション)。
		const auto reloaded{ _manager.Reload(guidA) };
		ASSERT_EQ(reloaded.size(), 1u);
		EXPECT_EQ(reloaded[0].id, guidA);
		EXPECT_EQ(reloaded[0].typeId, TestResA::kTypeId);

		_manager.Load(zen::Span<const zen::ResourceId>{ &guidA, 1 })->Wait();
		const zen::TResourcePtr<TestResA> fresh{ _manager.TryGet<TestResA>(guidA) };
		ASSERT_TRUE(fresh.IsValid());
		EXPECT_NE(fresh.Get(), old.Get()); // 新インスタンス(ホットリロード)

		// 旧世代は参照を放すと dead row → CollectGarbage で回収される。
		const int liveBefore{ TestResA::liveCount };
		old = zen::TResourcePtr<TestResA>{};
		_manager.CollectGarbage();
		EXPECT_EQ(TestResA::liveCount, liveBefore - 1);
	}

	TEST_F(ResourceDependencyTest, LatePathRegistrationHealsDependencyClosure)
	{
		const zen::ResourceId guidA{ zen::Guid::Generate() };
		const zen::ResourceId guidB{ zen::Guid::Generate() };
		const std::u8string pathA{ WriteAsset("a.znasset", guidA.value, TestResA::kTypeId) };
		// B は A を import する。A のパスは未登録のまま B をロードする(パス後着のシナリオ)。
		_manager.RegisterAssetPath(guidB, WriteAsset("b.znasset", guidB.value, TestResB::kTypeId, { guidA.value }));

		const auto request{ _manager.Load(zen::Span<const zen::ResourceId>{ &guidB, 1 }) };
		request->Wait();
		// B 自身は decode 済み(正本あり)だが、Hard 閉包に FailedSelf(A 未登録)がいる。
		EXPECT_TRUE(request->HasFailures());
		EXPECT_EQ(_manager.GetState(guidB), zen::ResourceState::FailedDependency);
		EXPECT_FALSE(_manager.TryGet<TestResB>(guidB).IsValid()); // 既定 TryGet は閉包 Ready をゲート
		const zen::TResourcePtr<TestResB> firstB{
			_manager.TryGet<TestResB>(guidB, zen::LoadPolicy::SelfOnly) };
		ASSERT_TRUE(firstB.IsValid());
		EXPECT_FALSE(_manager.TryGet<TestResA>(guidA, zen::LoadPolicy::SelfOnly).IsValid());

		// A のパス後着 → 登録だけで自動回復する: RegisterAssetPath が FailedSelf の A を再キューし、
		// A の Ready 昇格(SettleRow ④)が「A を import して FailedDependency で止まった B」を
		// 連鎖的に再キューする(手動 Reload も消費者の再 Prefetch も不要)。
		_manager.RegisterAssetPath(guidA, pathA);
		_manager.Load(zen::Span<const zen::ResourceId>{ &guidA, 1 })->Wait(); // A Ready まで(④ はこの中で発火)
		_manager.Load(zen::Span<const zen::ResourceId>{ &guidB, 1 })->Wait(); // 再キュー済み B の合流待ち
		const zen::TResourcePtr<TestResB> freshB{ _manager.TryGet<TestResB>(guidB) };
		ASSERT_TRUE(freshB.IsValid());
		EXPECT_NE(freshB.Get(), firstB.Get());
		EXPECT_EQ(_manager.GetState(guidB), zen::ResourceState::ReadyWithHardDeps);
		EXPECT_TRUE(_manager.TryGet<TestResA>(guidA).IsValid()); // Hard 閉包が fan-out でロード済み
	}

	TEST_F(ResourceDependencyTest, ReloadOfDetachedTargetLeavesNoStaleDependents)
	{
		const zen::ResourceId guidA{ zen::Guid::Generate() };
		const zen::ResourceId guidB{ zen::Guid::Generate() };
		_manager.RegisterAssetPath(guidA, WriteAsset("a.znasset", guidA.value, TestResA::kTypeId));
		_manager.RegisterAssetPath(guidB, WriteAsset("b.znasset", guidB.value, TestResB::kTypeId, { guidA.value }));

		ASSERT_TRUE(_manager.LoadSync<TestResB>(guidB).IsValid());
		// B を Reload すると旧 B の imports は逆引きから外れる。直後の Reload(A) が返すのは
		// A 自身+新 B(ロード完了後)の 2 件で、stale(旧 B)が重複して出ない。
		(void)_manager.Reload(guidB);
		_manager.Load(zen::Span<const zen::ResourceId>{ &guidB, 1 })->Wait();

		const auto detached{ _manager.Reload(guidA) };
		ASSERT_EQ(detached.size(), 2u);
		const size_t bCount{ static_cast<size_t>(std::count_if(detached.begin(), detached.end(),
			[&](const auto& entry) { return entry.id == guidB; })) };
		EXPECT_EQ(bCount, 1u); // 旧 B が二重に出ない
		EXPECT_EQ(detached[0].id, guidA); // 対象自身が先頭
	}

	TEST_F(ResourceDependencyTest, AddProceduralAssignsGuidAndIsReady)
	{
		// Guid 未設定の AddProcedural は合成 Guid を採番し、正本キー/ResourceId/TryGet の identity が揃う。
		const zen::TResourcePtr<TestResA> added{ _manager.AddProcedural<TestResA>(TestResA{}) };
		ASSERT_TRUE(added.IsValid());
		EXPECT_TRUE(added.GetResourceId().IsValid());
		EXPECT_EQ(_manager.TryGet<TestResA>(zen::ResourceId{ added.GetResourceId() }).Get(), added.Get());
		EXPECT_EQ(_manager.GetState(zen::ResourceId{ added.GetResourceId() }), zen::ResourceState::ReadyWithHardDeps);
	}

	TEST_F(ResourceDependencyTest, ManagerShutdownLeavesZombiesToLastRelease)
	{
		zen::TResourcePtr<TestResA> pinned{};
		{
			zen::ResourceManager local{};
			local.RegisterResourceType<TestResA>();
			TestResA fixed{};
			fixed.SetSourceGuid(zen::Guid::Generate());
			pinned = local.AddProcedural<TestResA>(std::move(fixed));
			ASSERT_TRUE(pinned.IsValid());
		}
		// マネージャ破棄後も参照が生かす(zombie)。最後の Release が delete する。
		const int liveBefore{ TestResA::liveCount };
		pinned = zen::TResourcePtr<TestResA>{};
		EXPECT_EQ(TestResA::liveCount, liveBefore - 1);
	}
	// 参照の使われ方の宣言(VideoMemoryBudget.md §8.2 段階 4): ImportMap 行の使われ方は、参照元をデコードした時点
	// (依存の fan-out = 参照先のロードより前)で宣言される。参照先の Ready 通知の時点では宣言済み。
	TEST_F(ResourceDependencyTest, ImportUsageIsDeclaredBeforeDependencyIsReady)
	{
		const zen::ResourceId guidA{ zen::Guid::Generate() };
		const zen::ResourceId guidB{ zen::Guid::Generate() };
		{
			zen::AssetFileHeader header{};
			header.assetGuid = guidA.value;
			header.assetTypeId = TestResA::kTypeId;
			header.imports.push_back(zen::AssetImportRow{ .guid = guidB.value, .kind = zen::AssetRefKind::Hard,
				.usage = zen::AssetRefUsage::FullMipResidency });
			const std::byte payload[4]{};
			const std::u8string path{ (_dir / "a.znasset").u8string() };
			ASSERT_TRUE(zen::SaveAssetFile(path.c_str(), header, zen::Span<const std::byte>{ payload, sizeof(payload) }));
			const std::optional<zen::AssetFileHeader> reread{ zen::ReadAssetFileHeader(path.c_str()) };
			ASSERT_TRUE(reread.has_value());
			ASSERT_EQ(reread->imports.size(), 1u);
			EXPECT_EQ(reread->imports[0].usage, zen::AssetRefUsage::FullMipResidency) << "ImportMap 行の使われ方が往復しない";
			_manager.RegisterAssetPath(guidA, path);
		}
		_manager.RegisterAssetPath(guidB, WriteAsset("b.znasset", guidB.value, TestResB::kTypeId));

		bool declaredAtReady{ false };
		const uint32_t token{ _manager.AddReadyListener([&](const zen::ResourceId& id, zen::AssetTypeId)
			{
				if (id == guidB)
				{
					declaredAtReady = _manager.GetDeclaredUsage(guidB) == zen::AssetRefUsage::FullMipResidency;
				}
			}) };
		EXPECT_EQ(_manager.GetDeclaredUsage(guidB), zen::AssetRefUsage::None);
		ASSERT_TRUE(_manager.LoadSync<TestResA>(guidA).IsValid());
		_manager.RemoveReadyListener(token);
		EXPECT_TRUE(declaredAtReady) << "参照先の Ready より後に宣言された";
		EXPECT_EQ(_manager.GetDeclaredUsage(guidB), zen::AssetRefUsage::FullMipResidency);
		std::vector<zen::Guid> declared{};
		const uint64_t sequence{ _manager.CollectUsageDeclarationsSince(0, declared) };
		ASSERT_EQ(declared.size(), 1u);
		EXPECT_EQ(declared[0], guidB.value);
		// 同じ宣言の繰り返しは記録しない(ビットが増えたときだけ)。
		_manager.DeclareUsage(guidB, zen::AssetRefUsage::FullMipResidency);
		std::vector<zen::Guid> none{};
		EXPECT_EQ(_manager.CollectUsageDeclarationsSince(sequence, none), sequence);
		EXPECT_TRUE(none.empty());
	}
	// 再ロード中の旧世代(VideoMemoryBudget.md §8.2 / 再ロードの組の保持): Reload から新しい世代が Hard 閉包ごと Ready になるまで、
	// TryGet は Reload 直前の旧世代を返す(消費側が既定値へ落ちない)。Ready で新しい世代に替わり、旧世代は手放される。
	// 新しい世代が読めなければ旧世代を返し続ける。
	TEST_F(ResourceDependencyTest, ReloadServesPreviousGenerationUntilNewIsReadyAndOnFailure)
	{
		const zen::ResourceId guidA{ zen::Guid::Generate() };
		const std::u8string pathA{ WriteAsset("a.znasset", guidA.value, TestResA::kTypeId) };
		_manager.RegisterAssetPath(guidA, pathA);
		const TestResA* const old{ _manager.LoadSync<TestResA>(guidA).Get() };
		ASSERT_NE(old, nullptr);

		(void)_manager.Reload(guidA);
		EXPECT_EQ(_manager.TryGet<TestResA>(guidA).Get(), old) << "再ロード中に旧世代を返さない(既定値へ落ちる)";
		EXPECT_TRUE(_manager.IsServingPreviousGeneration(guidA));
		_manager.Load(zen::Span<const zen::ResourceId>{ &guidA, 1 })->Wait();
		const zen::TResourcePtr<TestResA> fresh{ _manager.TryGet<TestResA>(guidA) };
		ASSERT_TRUE(fresh.IsValid());
		EXPECT_NE(fresh.Get(), old);
		EXPECT_FALSE(_manager.IsServingPreviousGeneration(guidA)) << "新しい世代が Ready なのに旧世代を持ち続けた";

		// 新しい世代が読めない(ファイルが消えた): 旧世代(直前の Ready = fresh)を返し続ける。
		std::error_code error{};
		std::filesystem::remove(std::filesystem::path{ pathA }, error);
		(void)_manager.Reload(guidA);
		_manager.Load(zen::Span<const zen::ResourceId>{ &guidA, 1 })->Wait();
		EXPECT_NE(_manager.GetState(guidA), zen::ResourceState::ReadyWithHardDeps);
		EXPECT_EQ(_manager.TryGet<TestResA>(guidA).Get(), fresh.Get()) << "読み込みに失敗したら旧世代を維持する";
		EXPECT_TRUE(_manager.IsServingPreviousGeneration(guidA));
	}
	// 使われ方が宣言された Soft 参照(地形レイヤーのテクスチャ等)は、親の fan-out 時に先読みされる。親の Ready は待たせない
	// (欠けていても親は使える)。
	TEST_F(ResourceDependencyTest, SoftImportWithUsageIsPrefetchedWithoutBlockingParent)
	{
		const zen::ResourceId guidA{ zen::Guid::Generate() };
		const zen::ResourceId guidB{ zen::Guid::Generate() };
		const zen::ResourceId missing{ zen::Guid::Generate() };
		{
			zen::AssetFileHeader header{};
			header.assetGuid = guidA.value;
			header.assetTypeId = TestResA::kTypeId;
			for (const zen::ResourceId& import : { guidB, missing })
			{
				header.imports.push_back(zen::AssetImportRow{ .guid = import.value, .kind = zen::AssetRefKind::Soft,
					.usage = zen::AssetRefUsage::FullMipResidency });
			}
			const std::byte payload[4]{};
			const std::u8string path{ (_dir / "a.znasset").u8string() };
			ASSERT_TRUE(zen::SaveAssetFile(path.c_str(), header, zen::Span<const std::byte>{ payload, sizeof(payload) }));
			_manager.RegisterAssetPath(guidA, path);
		}
		_manager.RegisterAssetPath(guidB, WriteAsset("b.znasset", guidB.value, TestResB::kTypeId));

		ASSERT_TRUE(_manager.LoadSync<TestResA>(guidA).IsValid()) << "Soft 参照(欠けているものを含む)が親を待たせた/失敗させた";
		EXPECT_EQ(_manager.GetDeclaredUsage(guidB), zen::AssetRefUsage::FullMipResidency);
		EXPECT_NE(_manager.GetState(guidB), zen::ResourceState::Unknown) << "宣言付きの Soft 参照を先読みしていない";
		_manager.Load(zen::Span<const zen::ResourceId>{ &guidB, 1 })->Wait();
		EXPECT_TRUE(_manager.TryGet<TestResB>(guidB).IsValid());
	}
}
