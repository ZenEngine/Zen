#include <gtest/gtest.h>

#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnAsset/AssetFile.h>

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

// ResourceManager の非同期ロード(RequestLoad / ResourceLoadRequest / DrainCompletedLoads)の検証。
// decode はローダスレッド・適用はゲームスレッド(このテストスレッド)。Wait() が適用をポンプする。
namespace
{
	struct AsyncResA final : zen::Resource
	{
		static constexpr uint32_t kTypeId{ 0x41525341u }; // 'ARSA'
		[[nodiscard]] uint32_t TypeId() const noexcept override { return kTypeId; }
		bool Serialize(const zen::ResourceLoadContext&) override { return true; }
	};

	struct AsyncResB final : zen::Resource
	{
		static constexpr uint32_t kTypeId{ 0x41525342u }; // 'ARSB'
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
			header.imports = std::move(imports);
			const std::byte payload[4]{};
			const std::u8string path{ (_dir / name).u8string() };
			EXPECT_TRUE(zen::SaveAssetFile(path.c_str(), header, zen::Span<const std::byte>{ payload, sizeof(payload) }));
			return path;
		}

		std::filesystem::path _dir{};
		zen::ResourceManager _manager{};
	};

	TEST_F(ResourceAsyncLoadTest, BatchWaitCompletesAndPins)
	{
		const zen::Guid guidA{ 0x71u, 0x1u };
		const zen::Guid guidB{ 0x71u, 0x2u };
		_manager.RegisterGuidPath(guidA, WriteAsset("a.znasset", guidA, AsyncResA::kTypeId));
		_manager.RegisterGuidPath(guidB, WriteAsset("b.znasset", guidB, AsyncResB::kTypeId));

		const zen::Guid guids[]{ guidA, guidB };
		const zen::ResourceLoadRequestPtr request{ _manager.RequestLoad(zen::Span<const zen::Guid>{ guids, 2 }) };
		bool fired{ false };
		request->OnCompleted([&fired] { fired = true; });

		request->Wait(); // 適用をポンプしながら全件完了まで待つ
		EXPECT_TRUE(request->IsComplete());
		EXPECT_FALSE(request->HasFailures());
		EXPECT_TRUE(fired); // コールバックは適用時(ゲームスレッド)に発火済み

		// 結果は正本ヒット(同期コスト無し)。
		EXPECT_TRUE(_manager.LoadByGuid<AsyncResA>(guidA).IsValid());
		EXPECT_TRUE(_manager.LoadByGuid<AsyncResB>(guidB).IsValid());
	}

	TEST_F(ResourceAsyncLoadTest, AlreadyLoadedCompletesAtIssue)
	{
		const zen::Guid guidA{ 0x72u, 0x1u };
		_manager.RegisterGuidPath(guidA, WriteAsset("a.znasset", guidA, AsyncResA::kTypeId));
		const zen::TResourcePtr<AsyncResA> loaded{ _manager.LoadByGuid<AsyncResA>(guidA) };
		ASSERT_TRUE(loaded.IsValid());

		// ロード済みは発行時点で終端(即ピン)。正本の差し替えは起きない。
		const zen::ResourceLoadRequestPtr request{ _manager.RequestLoad(zen::Span<const zen::Guid>{ &guidA, 1 }) };
		EXPECT_TRUE(request->IsComplete());
		EXPECT_FALSE(request->HasFailures());
		bool fired{ false };
		request->OnCompleted([&fired] { fired = true; }); // complete 済みへの設定は即時発火
		EXPECT_TRUE(fired);
		EXPECT_EQ(_manager.LoadByGuid<AsyncResA>(guidA).Get(), loaded.Get());
	}

	TEST_F(ResourceAsyncLoadTest, UnregisteredGuidFailsAtIssue)
	{
		const zen::Guid unknown{ 0x73u, 0x1u };
		const zen::ResourceLoadRequestPtr request{ _manager.RequestLoad(zen::Span<const zen::Guid>{ &unknown, 1 }) };
		EXPECT_TRUE(request->IsComplete()); // 発行時点で終端(ローダには行かない)
		EXPECT_TRUE(request->HasFailures());
	}

	TEST_F(ResourceAsyncLoadTest, DecodeFailureCompletesWithFailure)
	{
		// payload を切り詰めた壊れファイル: decode 失敗として終端し、negative cache に載る。
		const zen::Guid guidA{ 0x74u, 0x1u };
		const std::u8string path{ WriteAsset("a.znasset", guidA, AsyncResA::kTypeId) };
		const std::optional<zen::AssetFileHeader> header{ zen::ReadAssetFileHeader(path.c_str()) };
		ASSERT_TRUE(header.has_value());
		std::filesystem::resize_file(std::filesystem::path{ path }, header->payloadOffset);
		_manager.RegisterGuidPath(guidA, path);

		const zen::ResourceLoadRequestPtr request{ _manager.RequestLoad(zen::Span<const zen::Guid>{ &guidA, 1 }) };
		request->Wait();
		EXPECT_TRUE(request->IsComplete());
		EXPECT_TRUE(request->HasFailures());
		EXPECT_FALSE(_manager.LoadByGuid<AsyncResA>(guidA).IsValid()); // negative cache 命中
	}

	TEST_F(ResourceAsyncLoadTest, ImportsAreQueuedAfterApplyAndInFlightIsShared)
	{
		// B(imports={A})の非同期ロード完了時、A が内部キューへ積まれる(ヒッチしない後続ロード)。
		// A への 2 本目のリクエストは in-flight を共有して完了する(二重 decode しない経路の検証)。
		const zen::Guid guidA{ 0x75u, 0x1u };
		const zen::Guid guidB{ 0x75u, 0x2u };
		_manager.RegisterGuidPath(guidA, WriteAsset("a.znasset", guidA, AsyncResA::kTypeId));
		_manager.RegisterGuidPath(guidB, WriteAsset("b.znasset", guidB, AsyncResB::kTypeId, { guidA }));

		const zen::ResourceLoadRequestPtr requestB{ _manager.RequestLoad(zen::Span<const zen::Guid>{ &guidB, 1 }) };
		requestB->Wait();
		EXPECT_FALSE(requestB->HasFailures());

		// B 適用時に A が内部発行されている(まだ適用前でもよい)。A のリクエストは in-flight を共有 or
		// 既に正本なら即終端し、どちらでも Wait で完了する。
		const zen::ResourceLoadRequestPtr requestA{ _manager.RequestLoad(zen::Span<const zen::Guid>{ &guidA, 1 }) };
		requestA->Wait();
		EXPECT_FALSE(requestA->HasFailures());
		EXPECT_TRUE(_manager.LoadByGuid<AsyncResA>(guidA).IsValid());
	}

	TEST_F(ResourceAsyncLoadTest, HandleReleaseDoesNotCancelLoad)
	{
		// ハンドル破棄はロードを止めない(プリロードの形): アイテムは生き、結果は正本として残る。
		const zen::Guid guidA{ 0x76u, 0x1u };
		_manager.RegisterGuidPath(guidA, WriteAsset("a.znasset", guidA, AsyncResA::kTypeId));
		(void)_manager.RequestLoad(zen::Span<const zen::Guid>{ &guidA, 1 }); // 呼び側の参照を即破棄

		// 2 本目は in-flight 共有(未適用なら)or 発行時終端(適用済みなら)。どちらでも完了する。
		const zen::ResourceLoadRequestPtr again{ _manager.RequestLoad(zen::Span<const zen::Guid>{ &guidA, 1 }) };
		again->Wait();
		EXPECT_FALSE(again->HasFailures());
		EXPECT_TRUE(_manager.LoadByGuid<AsyncResA>(guidA).IsValid()); // 正本ヒット
	}
}
