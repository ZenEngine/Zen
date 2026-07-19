#include <gtest/gtest.h>

#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Assets/EngineResourceTypes.h>
#include <ZnEngine/Assets/ResStaticMesh.h>
#include <ZnAsset/AssetFile.h>

#include <cstddef>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

// ResourceManager v2 の非同期ロード(Load / LoadPolicy / ResourceLoadRequest / PumpLoads)の検証。
// 完了 = policy の終端(既定: Hard 閉包の Ready)。遷移は全てゲームスレッド(Wait が自前ポンプ)。
namespace
{
	struct AsyncResA final : zen::Resource
	{
		static constexpr uint32_t kTypeId{ 0x41535241u }; // 'ASRA'
		[[nodiscard]] uint32_t TypeId() const noexcept override { return kTypeId; }
		bool Serialize(const zen::ResourceLoadContext&) override { return true; }
	};

	struct AsyncResB final : zen::Resource
	{
		static constexpr uint32_t kTypeId{ 0x41535242u }; // 'ASRB'
		[[nodiscard]] uint32_t TypeId() const noexcept override { return kTypeId; }
		bool Serialize(const zen::ResourceLoadContext&) override { return true; }
	};

	class ResourceAsyncLoadTest : public ::testing::Test
	{
	protected:
		void SetUp() override
		{
			const auto* info{ ::testing::UnitTest::GetInstance()->current_test_info() };
			_dir = std::filesystem::path{ ::testing::TempDir() } / "ZenResourceAsyncLoadTest" / info->name();
			std::filesystem::create_directories(_dir);
			_manager.RegisterResourceType<AsyncResA>();
			_manager.RegisterResourceType<AsyncResB>();
		}

		void TearDown() override
		{
			std::error_code ec{};
			std::filesystem::remove_all(_dir, ec);
		}

		[[nodiscard]] std::u8string WriteAsset(const char* name, const zen::Guid& guid, uint32_t typeId,
			std::vector<zen::Guid> imports = {})
		{
			zen::AssetFileHeader header{};
			header.assetGuid = guid;
			header.assetTypeId = typeId;
			for (const zen::Guid& import : imports)
			{
				header.imports.push_back(zen::AssetImportRow{ .guid = import, .kind = zen::AssetRefKind::Hard });
			}
			const std::byte payload[4]{};
			const std::u8string path{ (_dir / name).u8string() };
			EXPECT_TRUE(zen::SaveAssetFile(path.c_str(), header, zen::Span<const std::byte>{ payload, sizeof(payload) }));
			return path;
		}

		std::filesystem::path _dir{};
		zen::ResourceManager _manager{};
	};

	TEST_F(ResourceAsyncLoadTest, LoadCompletesAndPinsResults)
	{
		const zen::AssetId guidA{ zen::Guid::Generate() };
		const zen::AssetId guidB{ zen::Guid::Generate() };
		_manager.RegisterAssetPath(guidA, WriteAsset("a.znasset", guidA.value, AsyncResA::kTypeId));
		_manager.RegisterAssetPath(guidB, WriteAsset("b.znasset", guidB.value, AsyncResB::kTypeId));

		const zen::AssetId guids[2]{ guidA, guidB };
		const zen::ResourceLoadRequestPtr request{ _manager.Load(zen::Span<const zen::AssetId>{ guids, 2 }) };
		EXPECT_EQ(request->TotalCount(), 2u);
		request->Wait();
		EXPECT_TRUE(request->IsComplete());
		EXPECT_FALSE(request->HasFailures());

		EXPECT_TRUE(_manager.TryGet<AsyncResA>(guidA).IsValid());
		EXPECT_TRUE(_manager.TryGet<AsyncResB>(guidB).IsValid());
		EXPECT_EQ(_manager.GetState(guidA), zen::ResourceState::ReadyWithHardDeps);
		EXPECT_EQ(_manager.GetState(guidB), zen::ResourceState::ReadyWithHardDeps);
	}

	TEST_F(ResourceAsyncLoadTest, AlreadyLoadedCompletesImmediately)
	{
		const zen::AssetId guidA{ zen::Guid::Generate() };
		_manager.RegisterAssetPath(guidA, WriteAsset("a.znasset", guidA.value, AsyncResA::kTypeId));
		const zen::TResourcePtr<AsyncResA> loaded{ _manager.LoadSync<AsyncResA>(guidA) };
		ASSERT_TRUE(loaded.IsValid());

		// ロード済みは即ピンで complete(ローダを経ない)。
		const zen::ResourceLoadRequestPtr request{ _manager.Load(zen::Span<const zen::AssetId>{ &guidA, 1 }) };
		EXPECT_TRUE(request->IsComplete());
		EXPECT_FALSE(request->HasFailures());
		EXPECT_EQ(_manager.TryGet<AsyncResA>(guidA).Get(), loaded.Get());
	}

	TEST_F(ResourceAsyncLoadTest, UnregisteredIdFailsImmediately)
	{
		const zen::AssetId unknown{ zen::Guid::Generate() };
		const zen::ResourceLoadRequestPtr request{ _manager.Load(zen::Span<const zen::AssetId>{ &unknown, 1 }) };
		// 索引未登録は同期的に FailedSelf 終端(ローダに投げない)。
		EXPECT_TRUE(request->IsComplete());
		EXPECT_TRUE(request->HasFailures());
		EXPECT_EQ(request->FailedCount(), 1u);
		request->ForEachFailure([&](const zen::AssetId& id, zen::ResourceState state)
			{
				EXPECT_EQ(id, unknown);
				EXPECT_EQ(state, zen::ResourceState::FailedSelf);
			});
		EXPECT_EQ(_manager.GetState(unknown), zen::ResourceState::FailedSelf);
	}

	TEST_F(ResourceAsyncLoadTest, CorruptFileFailsAndNegativeCaches)
	{
		const zen::AssetId guidA{ zen::Guid::Generate() };
		const std::filesystem::path bad{ _dir / "broken.znasset" };
		{
			std::ofstream out{ bad, std::ios::binary };
			out << "not a znas file";
		}
		_manager.RegisterAssetPath(guidA, bad.u8string());

		const zen::ResourceLoadRequestPtr request{ _manager.Load(zen::Span<const zen::AssetId>{ &guidA, 1 }) };
		request->Wait();
		EXPECT_TRUE(request->HasFailures());
		EXPECT_EQ(_manager.GetState(guidA), zen::ResourceState::FailedSelf);

		// negative cache: 再 Load は同期失敗(ディスクを叩き続けない)。
		const zen::ResourceLoadRequestPtr again{ _manager.Load(zen::Span<const zen::AssetId>{ &guidA, 1 }) };
		EXPECT_TRUE(again->IsComplete());
		EXPECT_TRUE(again->HasFailures());

		// RegisterAssetPath 再送で解除(再試行が透過的に成功し得る)。
		_manager.RegisterAssetPath(guidA, WriteAsset("a.znasset", guidA.value, AsyncResA::kTypeId));
		EXPECT_EQ(_manager.GetState(guidA), zen::ResourceState::Unknown);
		const zen::ResourceLoadRequestPtr retry{ _manager.Load(zen::Span<const zen::AssetId>{ &guidA, 1 }) };
		retry->Wait();
		EXPECT_FALSE(retry->HasFailures());
		EXPECT_TRUE(_manager.TryGet<AsyncResA>(guidA).IsValid());
	}

	TEST_F(ResourceAsyncLoadTest, HardDependencyClosureJoins)
	{
		const zen::AssetId guidA{ zen::Guid::Generate() };
		const zen::AssetId guidB{ zen::Guid::Generate() };
		_manager.RegisterAssetPath(guidA, WriteAsset("a.znasset", guidA.value, AsyncResA::kTypeId));
		_manager.RegisterAssetPath(guidB, WriteAsset("b.znasset", guidB.value, AsyncResB::kTypeId, { guidA.value }));

		// B だけを要求 → 完了 = B+Hard 閉包(A)が全部 Ready(「使える」の意味論)。
		const zen::ResourceLoadRequestPtr request{ _manager.Load(zen::Span<const zen::AssetId>{ &guidB, 1 }) };
		request->Wait();
		EXPECT_FALSE(request->HasFailures());
		EXPECT_EQ(_manager.GetState(guidB), zen::ResourceState::ReadyWithHardDeps);
		EXPECT_EQ(_manager.GetState(guidA), zen::ResourceState::ReadyWithHardDeps);
		EXPECT_TRUE(_manager.TryGet<AsyncResA>(guidA).IsValid()); // 閉包は fan-out で自動ロード済み
	}

	TEST_F(ResourceAsyncLoadTest, DependencyFailureBecomesFailedDependency)
	{
		const zen::AssetId guidA{ zen::Guid::Generate() }; // 未登録のまま
		const zen::AssetId guidB{ zen::Guid::Generate() };
		_manager.RegisterAssetPath(guidB, WriteAsset("b.znasset", guidB.value, AsyncResB::kTypeId, { guidA.value }));

		const zen::ResourceLoadRequestPtr request{ _manager.Load(zen::Span<const zen::AssetId>{ &guidB, 1 }) };
		request->Wait();
		EXPECT_TRUE(request->HasFailures());
		request->ForEachFailure([&](const zen::AssetId& id, zen::ResourceState state)
			{
				EXPECT_EQ(id, guidB);
				EXPECT_EQ(state, zen::ResourceState::FailedDependency);
			});
		// 「Material は Ready だが Texture がまだ/失敗」は PayloadReady/FailedDependency として観測できる。
		EXPECT_EQ(_manager.GetState(guidB), zen::ResourceState::FailedDependency);
		EXPECT_TRUE(_manager.TryGet<AsyncResB>(guidB).IsValid()); // 自分の decode は成功(正本あり)
	}

	TEST_F(ResourceAsyncLoadTest, SelfOnlyPolicyCompletesWithoutClosure)
	{
		const zen::AssetId guidA{ zen::Guid::Generate() }; // 未登録のまま
		const zen::AssetId guidB{ zen::Guid::Generate() };
		_manager.RegisterAssetPath(guidB, WriteAsset("b.znasset", guidB.value, AsyncResB::kTypeId, { guidA.value }));

		// SelfOnly は自分の decode で完了(依存の失敗は完了/成否に影響しない)。
		const zen::ResourceLoadRequestPtr request{
			_manager.Load(zen::Span<const zen::AssetId>{ &guidB, 1 }, zen::LoadPolicy::SelfOnly) };
		request->Wait();
		EXPECT_TRUE(request->IsComplete());
		EXPECT_FALSE(request->HasFailures());
		EXPECT_TRUE(_manager.TryGet<AsyncResB>(guidB).IsValid());
	}

	TEST_F(ResourceAsyncLoadTest, DroppingRequestHandleDoesNotCancelLoad)
	{
		const zen::AssetId guidA{ zen::Guid::Generate() };
		_manager.RegisterAssetPath(guidA, WriteAsset("a.znasset", guidA.value, AsyncResA::kTypeId));
		(void)_manager.Load(zen::Span<const zen::AssetId>{ &guidA, 1 }); // 呼び側の参照を即破棄

		// ロードは完走して正本に残る(プリロード意味論。キャンセル API は無い)。
		const zen::ResourceLoadRequestPtr again{ _manager.Load(zen::Span<const zen::AssetId>{ &guidA, 1 }) };
		again->Wait();
		EXPECT_FALSE(again->HasFailures());
		EXPECT_TRUE(_manager.TryGet<AsyncResA>(guidA).IsValid());
	}

	// bulk eviction 対応のテスト型(payload 4B を「bulk」として保持する)。
	struct AsyncResBulk final : zen::Resource
	{
		static constexpr uint32_t kTypeId{ 0x4153524Bu }; // 'ASRK'
		std::vector<std::byte> bulk{};
		bool evicted{ false };
		[[nodiscard]] uint32_t TypeId() const noexcept override { return kTypeId; }
		bool Serialize(const zen::ResourceLoadContext& ctx) override
		{
			bulk.assign(ctx.payload.begin(), ctx.payload.end());
			evicted = false;
			return true;
		}
		[[nodiscard]] bool SupportsBulkEviction() const override { return true; }
		void EvictBulk() override { bulk.clear(); evicted = true; }
		[[nodiscard]] bool HasBulkResident() const override { return !evicted; }
		void AdoptBulk(zen::Resource& fresh) override
		{
			bulk = std::move(static_cast<AsyncResBulk&>(fresh).bulk);
			evicted = false;
		}
	};

	TEST_F(ResourceAsyncLoadTest, EvictAndEnsureCpuBulkRoundtrip)
	{
		_manager.RegisterResourceType<AsyncResBulk>();
		const zen::AssetId guid{ zen::Guid::Generate() };
		_manager.RegisterAssetPath(guid, WriteAsset("bulk.znasset", guid.value, AsyncResBulk::kTypeId));

		const zen::TResourcePtr<AsyncResBulk> loaded{ _manager.LoadSync<AsyncResBulk>(guid) };
		ASSERT_TRUE(loaded.IsValid());
		EXPECT_EQ(loaded->bulk.size(), 4u);

		// Evict: 正本・ピンは不変のまま bulk だけ落ちる。
		_manager.EvictCpuBulk(guid);
		EXPECT_FALSE(loaded->HasBulkResident());
		EXPECT_TRUE(loaded->bulk.empty());
		EXPECT_EQ(_manager.GetState(guid), zen::ResourceState::ReadyWithHardDeps); // 行状態は不変

		// Ensure: 非同期再取得 → 同じ正本インスタンスへ AdoptBulk(差し替えない)。
		const zen::ResourceLoadRequestPtr request{ _manager.EnsureCpuBulk(zen::Span<const zen::AssetId>{ &guid, 1 }) };
		request->Wait();
		EXPECT_FALSE(request->HasFailures());
		EXPECT_EQ(_manager.TryGet<AsyncResBulk>(guid).Get(), loaded.Get()); // 正本不変
		EXPECT_TRUE(loaded->HasBulkResident());
		EXPECT_EQ(loaded->bulk.size(), 4u);

		// 常駐済みの Ensure は即完了。未ロード id は失敗として数える。
		EXPECT_TRUE(_manager.EnsureCpuBulk(zen::Span<const zen::AssetId>{ &guid, 1 })->IsComplete());
		const zen::AssetId unloaded{ zen::Guid::Generate() };
		const zen::ResourceLoadRequestPtr bad{ _manager.EnsureCpuBulk(zen::Span<const zen::AssetId>{ &unloaded, 1 }) };
		EXPECT_TRUE(bad->IsComplete());
		EXPECT_TRUE(bad->HasFailures());
	}

	// 一時診断: 実プロジェクトの再 import 済みメッシュを実ランタイム経路で読む(Sponza 非表示の切り分け)。
	TEST_F(ResourceAsyncLoadTest, DiagLoadRealSponzaMesh)
	{
		const char8_t* real{ u8"E:/Zen/Samples/Sandbox/Assets/Sponza/sponza_00.znasset" };
		if (!std::filesystem::exists(std::filesystem::path{ real }))
		{
			GTEST_SKIP() << "Sponza assets not present";
		}
		zen::RegisterEngineResourceTypes(_manager);
		const zen::AssetId id{ _manager.RegisterAssetFile(real) };
		ASSERT_TRUE(id.IsValid());
		const zen::TResourcePtr<zen::ResStaticMesh> mesh{ _manager.LoadSync<zen::ResStaticMesh>(id) };
		ASSERT_TRUE(mesh.IsValid()) << "state=" << static_cast<int>(_manager.GetState(id));
		// RenderMeshData は前方宣言(MeshCook 非依存のテストなので中身は見ない)。CPU データの実在だけ確認。
		ASSERT_NE(mesh->MeshData(), nullptr);
	}

	TEST_F(ResourceAsyncLoadTest, OnCompletedFiresOnGameThreadPump)
	{
		const zen::AssetId guidA{ zen::Guid::Generate() };
		_manager.RegisterAssetPath(guidA, WriteAsset("a.znasset", guidA.value, AsyncResA::kTypeId));

		const zen::ResourceLoadRequestPtr request{ _manager.Load(zen::Span<const zen::AssetId>{ &guidA, 1 }) };
		bool fired{ false };
		request->OnCompleted([&] { fired = true; });
		request->Wait();
		EXPECT_TRUE(fired);

		// 完了済みリクエストへの設定は即時発火。
		bool immediate{ false };
		request->OnCompleted([&] { immediate = true; });
		EXPECT_TRUE(immediate);
	}
}
