#include <cstdint>
#include <ZnCore/Misc/Guid.h>
#include <gtest/gtest.h>

#include <ZnEngine/Assets/Resource.h>
#include <utility>

// TResourcePtr(所有・参照カウント)の寿命セマンティクス検証。
// owner(ResourceManager)なしの経路: 最後の Release が CPU 実体を自己 delete する
// (マネージャ破棄後の zombie と同じ経路。マネージャ有りの dead row/Invalidate はエディタ実機で検証)。
namespace
{
	struct TestRes final : zen::Resource
	{
		static constexpr uint32_t kTypeId{ 0x54535452u }; // 'TSTR'

		static inline int liveCount{ 0 };

		TestRes() { ++liveCount; }
		~TestRes() override { --liveCount; }

		[[nodiscard]] uint32_t TypeId() const noexcept override { return kTypeId; }
	};

	TEST(ResourceLifetimeTest, RefCountPinsAndLastReleaseDeletes)
	{
		auto* raw{ new TestRes{} };
		raw->SetSourceGuid(zen::Guid{ 1u, 2u });
		EXPECT_EQ(TestRes::liveCount, 1);
		EXPECT_EQ(raw->RefCount(), 0u);

		{
			zen::TResourcePtr<TestRes> a{ raw };
			EXPECT_EQ(raw->RefCount(), 1u);

			zen::TResourcePtr<TestRes> b{ a }; // copy = AddRef
			EXPECT_EQ(raw->RefCount(), 2u);
			EXPECT_EQ(b.AssetId(), (zen::Guid{ 1u, 2u }));

			zen::TResourcePtr<TestRes> c{ std::move(b) }; // move = 引き継ぎ(カウント不変)
			EXPECT_EQ(raw->RefCount(), 2u);
			EXPECT_FALSE(b.IsValid());
			EXPECT_TRUE(c.IsValid());

			c = a; // 自己同一対象への copy 代入(カウント維持で安全)
			EXPECT_EQ(raw->RefCount(), 2u);
		}
		// 全ハンドル破棄 → 最後の Release が delete(owner なしの zombie 経路)。
		EXPECT_EQ(TestRes::liveCount, 0);
	}

	TEST(ResourceLifetimeTest, SetAssetIdReleasesOnlyOnIdentityChange)
	{
		auto* raw{ new TestRes{} };
		raw->SetSourceGuid(zen::Guid{ 7u, 7u });

		zen::TResourcePtr<TestRes> ptr{ raw };
		EXPECT_EQ(raw->RefCount(), 1u);

		// 同一 id は no-op(解決済みキャッシュを壊さない)。
		ptr.SetAssetId(zen::Guid{ 7u, 7u });
		EXPECT_TRUE(ptr.IsValid());
		EXPECT_EQ(raw->RefCount(), 1u);

		// id 変更 = 旧参照を解放して未解決化(この時点で raw は削除済み=liveCount 0)。
		ptr.SetAssetId(zen::Guid{ 9u, 9u });
		EXPECT_FALSE(ptr.IsValid());
		EXPECT_EQ(ptr.AssetId(), (zen::Guid{ 9u, 9u }));
		EXPECT_EQ(TestRes::liveCount, 0);
	}

	TEST(ResourceLifetimeTest, MoveAssignReleasesPrevious)
	{
		auto* first{ new TestRes{} };
		auto* second{ new TestRes{} };
		first->SetSourceGuid(zen::Guid{ 1u, 0u });
		second->SetSourceGuid(zen::Guid{ 2u, 0u });
		EXPECT_EQ(TestRes::liveCount, 2);

		zen::TResourcePtr<TestRes> a{ first };
		zen::TResourcePtr<TestRes> b{ second };
		a = std::move(b); // a の旧参照(first)が解放され delete される
		EXPECT_EQ(TestRes::liveCount, 1);
		EXPECT_EQ(a.AssetId(), (zen::Guid{ 2u, 0u }));
		EXPECT_FALSE(b.IsValid());

		a = zen::TResourcePtr<TestRes>{}; // 最後の参照解放
		EXPECT_EQ(TestRes::liveCount, 0);
	}
}
