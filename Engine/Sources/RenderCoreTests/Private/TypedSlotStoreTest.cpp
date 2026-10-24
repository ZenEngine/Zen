#include <ZnRenderCore/TypedSlotStore.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <gtest/gtest.h>

// 型付き slot ストア(RenderCore の「器」。検査付きの RenderPipelineBlackboard は Renderer 側でこれを内包する)。
namespace zen::test
{
	namespace
	{
		struct ColorTag final { static constexpr const char8_t* kName{ u8"Test.Color" }; using Type = RGTextureHandle; };
		struct PairTag final { static constexpr const char8_t* kName{ u8"Test.Pair" }; struct Type final { RGTextureHandle a{}; RGTextureHandle b{}; }; };
		struct ColorImpostor final { static constexpr const char8_t* kName{ u8"Test.Color" }; struct Type final { int a, b, c, d, e; }; };
		struct Unknown final { static constexpr const char8_t* kName{ u8"Test.Unknown" }; using Type = int; };
	}

	TEST(TypedSlotStore, LayoutRejectsSameNameWithDifferentFingerprint)
	{
		TypedSlotLayout layout{};
		EXPECT_TRUE(layout.Add(TypedSlotStore::TypeInfo<ColorTag>()));
		EXPECT_TRUE(layout.Add(TypedSlotStore::TypeInfo<ColorTag>())) << "同じ指紋の再登録は no-op";
		EXPECT_FALSE(layout.Add(TypedSlotStore::TypeInfo<ColorImpostor>())) << "同名の別型は拒否";
		EXPECT_TRUE(layout.Add(TypedSlotStore::TypeInfo<PairTag>()));
		EXPECT_EQ(layout.Slots().size(), 2u);
		for (const TypedSlotLayout::Slot& slot : layout.Slots())
		{
			EXPECT_EQ(slot.offset % slot.align, 0u);
		}
		EXPECT_TRUE(layout.SetTag(StringId{ PairTag::kName }, 7));
		EXPECT_EQ(layout.Find(StringId{ PairTag::kName })->tag, 7);
		EXPECT_FALSE(layout.SetTag(StringId{ Unknown::kName }, 1));
	}

	TEST(TypedSlotStore, WriteReadPresenceAndClear)
	{
		TypedSlotLayout layout{};
		(void)layout.Add(TypedSlotStore::TypeInfo<ColorTag>());
		(void)layout.Add(TypedSlotStore::TypeInfo<PairTag>());
		TypedSlotStore store{};
		store.Bind(layout);

		EXPECT_FALSE(store.Has<ColorTag>());
		EXPECT_EQ(store.TryRead<ColorTag>(), nullptr);
		EXPECT_EQ(store.TryMutable<ColorTag>(), nullptr) << "部分更新は不在なら null";

		store.Write<ColorTag>(RGTextureHandle{ .index = 5 });
		EXPECT_TRUE(store.Has<ColorTag>());
		EXPECT_EQ(store.Read<ColorTag>().index, 5);
		store.Write<ColorTag>(RGTextureHandle{ .index = 9 }); // 差し替え = 最新値だけ
		EXPECT_EQ(store.Read<ColorTag>().index, 9);
		ASSERT_NE(store.TryMutable<ColorTag>(), nullptr);
		store.TryMutable<ColorTag>()->index = 11;
		EXPECT_EQ(store.TryRead<ColorTag>()->index, 11);

		// 配置に無い名前への Write は捨てられる(存在にならない。違反として数えるのは検査付きラッパー)。
		store.Write<Unknown>(1);
		EXPECT_FALSE(store.Has<Unknown>());

		store.Clear();
		EXPECT_FALSE(store.Has<ColorTag>());
		EXPECT_EQ(store.Layout(), &layout);
	}
}
