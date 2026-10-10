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

	/**
	* 結び付けが要る型(MaterialInstance.md §2-2 の検証用)。Hard import の全部(TestResA / TestResB)に結び付く。
	* `failLink` で結び付けを失敗させる。結び付けた相手のポインタを記録する。
	*/
	struct TestResLinked final : zen::Resource
	{
		ZN_ASSET_TYPE(u8"Test.DepResLinked");
		static inline bool failLink{ false };
		std::vector<zen::Guid> imports{};
		std::vector<const zen::Resource*> linked{};

		bool LoadProduct(zen::ResourceLoadContext& ctx) override
		{
			for (const zen::AssetImportRow& import : ctx.header.imports)
			{
				imports.push_back(import.guid);
			}
			return true;
		}

		[[nodiscard]] bool RequiresLink() const noexcept override { return true; }

		[[nodiscard]] bool Link(zen::ResourceLinkContext& context) override
		{
			if (failLink)
			{
				return false;
			}
			for (const zen::Guid& import : imports)
			{
				const zen::Resource* target{ context.FindLinked(import) };
				if (target == nullptr)
				{
					return false;
				}
				linked.push_back(target);
			}
			return true;
		}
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
			_manager.RegisterResourceType<TestResLinked>();
			TestResLinked::failLink = false;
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

	//--- 結び付け(Resource::RequiresLink / Link。Docs/Design/MaterialInstance.md §2-2/§2-3)----------------

	// Hard 依存が揃った後に結び付き、結び付けた相手は依存先の現世代。完了コールバックの時点で結び付け済み。
	TEST_F(ResourceDependencyTest, LinkRunsAfterHardDependenciesAndBeforeCompletion)
	{
		const zen::ResourceId guidA{ zen::Guid::Generate() };
		const zen::ResourceId guidL{ zen::Guid::Generate() };
		_manager.RegisterAssetPath(guidA, WriteAsset("a.znasset", guidA.value, TestResA::kTypeId));
		_manager.RegisterAssetPath(guidL, WriteAsset("l.znasset", guidL.value, TestResLinked::kTypeId, { guidA.value }));

		bool linkedAtCallback{ false };
		const zen::ResourceLoadRequestPtr request{ _manager.Load(zen::Span<const zen::ResourceId>{ &guidL, 1 }) };
		request->OnCompleted([&]
		{
			const zen::TResourcePtr<TestResLinked> linked{ _manager.TryGet<TestResLinked>(guidL) };
			linkedAtCallback = linked.IsValid() && linked->linked.size() == 1;
		});
		request->Wait();
		EXPECT_TRUE(linkedAtCallback) << "完了コールバックが結び付け前の半完成を見た";
		const zen::TResourcePtr<TestResLinked> linked{ _manager.TryGet<TestResLinked>(guidL) };
		ASSERT_TRUE(linked.IsValid());
		ASSERT_EQ(linked->linked.size(), 1u);
		EXPECT_EQ(linked->linked[0], _manager.TryGet<TestResA>(guidA).Get());
	}

	// 結び付けが済んでいない正本は SelfOnly でも公開しない: 依存が読めない(FailedDependency)なら SelfOnly の要求も失敗し、
	// TryGet(SelfOnly)も返さない(結び付けの要らない型は、従来どおり依存の失敗でも SelfOnly で返る)。
	TEST_F(ResourceDependencyTest, UnlinkedResourceIsNeverPublishedEvenSelfOnly)
	{
		const zen::ResourceId missing{ zen::Guid::Generate() };
		const zen::ResourceId guidL{ zen::Guid::Generate() };
		_manager.RegisterAssetPath(guidL, WriteAsset("l.znasset", guidL.value, TestResLinked::kTypeId, { missing.value }));

		const zen::ResourceLoadRequestPtr request{
			_manager.Load(zen::Span<const zen::ResourceId>{ &guidL, 1 }, zen::LoadPolicy::SelfOnly) };
		request->Wait();
		EXPECT_TRUE(request->HasFailures()) << "結び付けていない正本で SelfOnly の要求を成功させた";
		EXPECT_FALSE(_manager.TryGet<TestResLinked>(guidL, zen::LoadPolicy::SelfOnly).IsValid());
		EXPECT_EQ(_manager.GetState(guidL), zen::ResourceState::FailedDependency);
		// 後から来た SelfOnly の要求も(既に FailedDependency の行に対して)成功させない。
		EXPECT_TRUE(_manager.Load(zen::Span<const zen::ResourceId>{ &guidL, 1 }, zen::LoadPolicy::SelfOnly)->HasFailures())
			<< "後着の SelfOnly の要求が結び付けを待たずに成功した";

		// 対照: 結び付けの要らない型は、依存の失敗でも SelfOnly で返る(既存の契約を変えていない)。
		const zen::ResourceId guidA{ zen::Guid::Generate() };
		_manager.RegisterAssetPath(guidA, WriteAsset("a.znasset", guidA.value, TestResA::kTypeId, { missing.value }));
		_manager.Load(zen::Span<const zen::ResourceId>{ &guidA, 1 }, zen::LoadPolicy::SelfOnly)->Wait();
		EXPECT_TRUE(_manager.TryGet<TestResA>(guidA, zen::LoadPolicy::SelfOnly).IsValid());
	}

	// 結び付けの失敗 = 自分の失敗(FailedSelf)。それを Hard import する依存元は FailedDependency(Ready にならない)。
	TEST_F(ResourceDependencyTest, LinkFailureFailsSelfAndDependents)
	{
		const zen::ResourceId guidA{ zen::Guid::Generate() };
		const zen::ResourceId guidL{ zen::Guid::Generate() };
		const zen::ResourceId guidB{ zen::Guid::Generate() };
		_manager.RegisterAssetPath(guidA, WriteAsset("a.znasset", guidA.value, TestResA::kTypeId));
		_manager.RegisterAssetPath(guidL, WriteAsset("l.znasset", guidL.value, TestResLinked::kTypeId, { guidA.value }));
		_manager.RegisterAssetPath(guidB, WriteAsset("b.znasset", guidB.value, TestResB::kTypeId, { guidL.value }));
		TestResLinked::failLink = true;

		const zen::ResourceLoadRequestPtr request{ _manager.Load(zen::Span<const zen::ResourceId>{ &guidB, 1 }) };
		request->Wait();
		EXPECT_TRUE(request->HasFailures());
		EXPECT_EQ(_manager.GetState(guidL), zen::ResourceState::FailedSelf);
		EXPECT_EQ(_manager.GetState(guidB), zen::ResourceState::FailedDependency);
		EXPECT_FALSE(_manager.TryGet<TestResLinked>(guidL, zen::LoadPolicy::SelfOnly).IsValid());

		// 失敗行の再試行(パスの再登録 = 正本は detach しない)の間も、残っている未結び付けの正本を返さない。
		_manager.RegisterAssetPath(guidL, WriteAsset("l.znasset", guidL.value, TestResLinked::kTypeId, { guidA.value }));
		EXPECT_FALSE(_manager.TryGet<TestResLinked>(guidL, zen::LoadPolicy::SelfOnly).IsValid())
			<< "再試行の開始で未結び付けの正本が公開された";
		TestResLinked::failLink = false;
		_manager.Load(zen::Span<const zen::ResourceId>{ &guidL, 1 })->Wait();
		EXPECT_TRUE(_manager.TryGet<TestResLinked>(guidL).IsValid()) << "再試行で結び付けが成功しない";
	}

	// 再読み込みは結び付けを推移的にたどる: T を読み直すと、T を import する R(従来どおり)と、R に結び付いた L も読み直される。
	// R を import するだけ(結び付けない)の M は読み直されない(テクスチャ 1 枚の更新で全メッシュを読み直さない)。
	TEST_F(ResourceDependencyTest, ReloadFollowsLinksTransitivelyButNotPlainImports)
	{
		const zen::ResourceId guidT{ zen::Guid::Generate() };
		const zen::ResourceId guidR{ zen::Guid::Generate() };
		const zen::ResourceId guidL{ zen::Guid::Generate() };
		const zen::ResourceId guidM{ zen::Guid::Generate() };
		const zen::ResourceId guidM2{ zen::Guid::Generate() };
		_manager.RegisterAssetPath(guidT, WriteAsset("t.znasset", guidT.value, TestResB::kTypeId));
		_manager.RegisterAssetPath(guidR, WriteAsset("r.znasset", guidR.value, TestResA::kTypeId, { guidT.value }));
		_manager.RegisterAssetPath(guidL, WriteAsset("l.znasset", guidL.value, TestResLinked::kTypeId, { guidR.value }));
		_manager.RegisterAssetPath(guidM, WriteAsset("m.znasset", guidM.value, TestResB::kTypeId, { guidR.value }));
		_manager.RegisterAssetPath(guidM2, WriteAsset("m2.znasset", guidM2.value, TestResB::kTypeId, { guidM.value }));
		const zen::ResourceId roots[]{ guidL, guidM2 };
		_manager.Load(zen::Span<const zen::ResourceId>{ roots, 2 })->Wait();
		const zen::TResourcePtr<TestResLinked> oldL{ _manager.TryGet<TestResLinked>(guidL) };
		ASSERT_TRUE(oldL.IsValid());

		const auto reloaded{ _manager.Reload(guidT) };
		auto contains = [&](const zen::ResourceId& id)
		{
			return std::any_of(reloaded.begin(), reloaded.end(), [&](const auto& entry) { return entry.id == id; });
		};
		EXPECT_TRUE(contains(guidT));
		EXPECT_TRUE(contains(guidR)) << "直接の依存元(従来の 1 段)";
		EXPECT_TRUE(contains(guidL)) << "結び付いた資産を読み直さない = 旧世代の R を持ち続ける";
		EXPECT_FALSE(contains(guidM)) << "T を import していない(R を import するだけの)資産を読み直した";
		EXPECT_FALSE(contains(guidM2)) << "import だけの依存元へ推移的に広げた";

		_manager.Load(zen::Span<const zen::ResourceId>{ roots, 2 })->Wait();
		const zen::TResourcePtr<TestResLinked> newL{ _manager.TryGet<TestResLinked>(guidL) };
		ASSERT_TRUE(newL.IsValid());
		EXPECT_NE(newL.Get(), oldL.Get());
		ASSERT_EQ(newL->linked.size(), 1u);
		EXPECT_EQ(newL->linked[0], _manager.TryGet<TestResA>(guidR).Get()) << "新しい世代の R に結び付いていない";
	}

	/**
	* 使われていない資産の解放(World Partition のセル単位の解放): 親(A)を外すと、親だけが使っていた依存(B)も閉包ごと外れる。
	* 外したことは Unload リスナーへ届き、外した後の Load は新しい実体を読み直す。
	*/
	TEST_F(ResourceDependencyTest, UnloadUnreferencedReleasesClosureTopDown)
	{
		const zen::ResourceId guidA{ zen::Guid::Generate() };
		const zen::ResourceId guidB{ zen::Guid::Generate() };
		_manager.RegisterAssetPath(guidB, WriteAsset("b.znasset", guidB.value, TestResB::kTypeId));
		_manager.RegisterAssetPath(guidA, WriteAsset("a.znasset", guidA.value, TestResA::kTypeId, { guidB.value }));
		std::vector<zen::Guid> notified{};
		const uint32_t token{ _manager.AddUnloadListener([&](const zen::ResourceId& id, zen::AssetTypeId) { notified.push_back(id.value); }) };
		{
			const zen::TResourcePtr<TestResA> a{ _manager.LoadSync<TestResA>(guidA) };
			ASSERT_TRUE(a.IsValid());
			std::vector<zen::Guid> closure{};
			_manager.CollectHardClosure(guidA.value, closure);
			ASSERT_EQ(closure.size(), 1u);
			EXPECT_EQ(closure[0], guidB.value);
			EXPECT_TRUE(_manager.UnloadUnreferenced({ &guidA.value, 1 }).empty()) << "参照(ピン)があるのに外した";
		}
		const auto unloaded{ _manager.UnloadUnreferenced({ &guidA.value, 1 }) };
		ASSERT_EQ(unloaded.size(), 2u) << "依存先 B も閉包として外れる";
		EXPECT_EQ(unloaded[0].id, guidA) << "依存元(A)が先";
		EXPECT_EQ(unloaded[1].id, guidB);
		EXPECT_EQ(notified.size(), 2u);
		EXPECT_FALSE(_manager.TryGet<TestResA>(guidA).IsValid());
		EXPECT_EQ(_manager.GetState(guidB), zen::ResourceState::Unknown);
		_manager.CollectGarbage();
		EXPECT_EQ(TestResA::liveCount, 0) << "外した実体が回収されていない";

		const zen::TResourcePtr<TestResA> again{ _manager.LoadSync<TestResA>(guidA) };
		EXPECT_TRUE(again.IsValid()) << "外した後に読み直せない";
		EXPECT_EQ(_manager.GetState(guidB), zen::ResourceState::ReadyWithHardDeps);
		_manager.RemoveUnloadListener(token);
	}

	/** 依存元が残っている資産は外さない(常時常駐のマテリアル C も使うテクスチャ B は、A を外しても残る)。 */
	TEST_F(ResourceDependencyTest, UnloadUnreferencedKeepsDependencyStillImportedByOthers)
	{
		const zen::ResourceId guidA{ zen::Guid::Generate() };
		const zen::ResourceId guidB{ zen::Guid::Generate() };
		const zen::ResourceId guidC{ zen::Guid::Generate() };
		_manager.RegisterAssetPath(guidB, WriteAsset("b.znasset", guidB.value, TestResB::kTypeId));
		_manager.RegisterAssetPath(guidA, WriteAsset("a.znasset", guidA.value, TestResA::kTypeId, { guidB.value }));
		_manager.RegisterAssetPath(guidC, WriteAsset("c.znasset", guidC.value, TestResA::kTypeId, { guidB.value }));
		(void)_manager.LoadSync<TestResA>(guidA);
		(void)_manager.LoadSync<TestResA>(guidC); // ピンは外れても正本と依存の辺は残る
		const zen::Guid candidates[2]{ guidA.value, guidB.value };
		const auto unloaded{ _manager.UnloadUnreferenced(candidates) };
		ASSERT_EQ(unloaded.size(), 1u);
		EXPECT_EQ(unloaded[0].id, guidA);
		EXPECT_EQ(_manager.GetState(guidB), zen::ResourceState::ReadyWithHardDeps) << "C が使う B を外した";
		EXPECT_TRUE(_manager.TryGet<TestResA>(guidC).IsValid());
	}

	/**
	* payload の読み込みは IoService で複数を同時に読む(上限あり)。上限を超える数を一度に要求しても詰まらず、全部が Ready になる。
	* 依存の閉包(Hard)を要求に平らに含めても(親と子を同じ要求に入れても)正しく合流する。
	*/
	TEST_F(ResourceDependencyTest, ManyLoadsAtOnceAllCompleteThroughIoService)
	{
		std::vector<zen::ResourceId> ids{};
		const zen::ResourceId shared{ zen::Guid::Generate() };
		_manager.RegisterAssetPath(shared, WriteAsset("shared.znasset", shared.value, TestResB::kTypeId));
		ids.push_back(shared);
		for (int32_t i{ 0 }; i < 80; ++i)
		{
			const zen::ResourceId id{ zen::Guid::Generate() };
			const std::string name{ "many" + std::to_string(i) + ".znasset" };
			_manager.RegisterAssetPath(id, WriteAsset(name.c_str(), id.value, TestResA::kTypeId, { shared.value }));
			ids.push_back(id);
		}
		const zen::ResourceLoadRequestPtr request{ _manager.Load(zen::Span<const zen::ResourceId>{ ids.data(), ids.size() }) };
		request->Wait();
		EXPECT_TRUE(request->IsComplete());
		EXPECT_FALSE(request->HasFailures());
		for (const zen::ResourceId& id : ids)
		{
			EXPECT_EQ(_manager.GetState(id), zen::ResourceState::ReadyWithHardDeps);
		}
		EXPECT_EQ(_manager.CountInFlightLoads(), 0u);
	}
}
