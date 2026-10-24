#include <ZnRenderCore/DrawList.h>
#include <ZnRenderCore/DrawListTagRegistry.h>
#include <ZnCore/Strings/Format.h>

#include <cstdint>
#include <gtest/gtest.h>

namespace zen::test
{
	namespace
	{
		TEST(DrawListTagRegistryTest, AcquireReturnsSameTagForSameName)
		{
			DrawListTagRegistry registry{};
			const DrawListTag a{ registry.AcquireTag(StringId{ u8"listA" }) };
			const DrawListTag b{ registry.AcquireTag(StringId{ u8"listB" }) };
			EXPECT_TRUE(a.IsValid());
			EXPECT_TRUE(b.IsValid());
			EXPECT_NE(a, b);
			// 同名再取得は payout 済みの同じタグ(feature と消費パスの合流点)。
			EXPECT_EQ(registry.AcquireTag(StringId{ u8"listA" }), a);
			EXPECT_EQ(registry.Count(), 2u);
		}

		TEST(DrawListTagRegistryTest, FindDoesNotAcquire)
		{
			DrawListTagRegistry registry{};
			EXPECT_FALSE(registry.FindTag(StringId{ u8"missing" }).IsValid());
			EXPECT_EQ(registry.Count(), 0u);
			const DrawListTag tag{ registry.AcquireTag(StringId{ u8"present" }) };
			EXPECT_EQ(registry.FindTag(StringId{ u8"present" }), tag);
		}

		TEST(DrawListTagRegistryTest, TagNameRoundTrip)
		{
			DrawListTagRegistry registry{};
			const StringId name{ u8"myFeatureList" };
			const DrawListTag tag{ registry.AcquireTag(name) };
			EXPECT_EQ(registry.GetTagName(tag), name);
			EXPECT_EQ(registry.GetTagName(DrawListTag{}), StringId::None());
		}

		// 旧 uint8 マスク時代の回帰(9 個目のタグで 1u<<8 が 0 になる)を封じる:
		// 容量いっぱい(64 個)まで払い出し、**最終ビット(index 63)**の Set/Has が成立すること。
		TEST(DrawListTagRegistryTest, FullCapacityAndMaskBoundary)
		{
			DrawListTagRegistry registry{};
			DrawListTag last{};
			for (uint32_t i{ 0 }; i < kDrawListTagCapacity; ++i)
			{
				const Utf8String name{ Format(u8"list{}", i) };
				last = registry.AcquireTag(StringId{ name.ToView() });
				EXPECT_TRUE(last.IsValid());
			}
			EXPECT_EQ(registry.Count(), kDrawListTagCapacity);
			EXPECT_EQ(last.Index(), kDrawListTagCapacity - 1);

			DrawListMask mask{};
			EXPECT_FALSE(mask.Has(last));
			mask.Set(last);
			EXPECT_TRUE(mask.Has(last));
			EXPECT_EQ(mask.bits, 1ull << (kDrawListTagCapacity - 1));
		}

		// エンジン標準タグ: グローバル registry から払い出し済み・全て有効・重複なし。
		TEST(DrawListTagRegistryTest, BuiltinTagsAreValidAndDistinct)
		{
			const DrawListTag tags[]{
				DrawListTags::GBuffer, DrawListTags::ShadowDepth, DrawListTags::Velocity,
				DrawListTags::Picking, DrawListTags::SelectionMask, DrawListTags::ShadowDistance,
				DrawListTags::EditorIcon, DrawListTags::Wireframe,
			};
			DrawListMask mask{};
			for (const DrawListTag tag : tags)
			{
				EXPECT_TRUE(tag.IsValid());
				EXPECT_FALSE(mask.Has(tag)); // 重複 index なら既にビットが立っている
				mask.Set(tag);
				EXPECT_TRUE(GetDrawListTagRegistry().GetTagName(tag).IsValid());
			}
			// 別モジュールが名前で合流できる(標準タグも registry 経由で同一)。
			EXPECT_EQ(GetDrawListTagRegistry().AcquireTag(StringId{ u8"gbuffer" }), DrawListTags::GBuffer);
		}
	}
}
