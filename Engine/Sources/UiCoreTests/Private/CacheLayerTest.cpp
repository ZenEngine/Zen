#include "FakeFontProvider.h"

#include <ZnUiCore/Dsl/UiBuilders.h>
#include <ZnUiCore/Paint/UiDrawList.h>
#include <ZnUiCore/UiRoot.h>
#include <ZnUiCore/Widgets/UiCacheLayer.h>
#include <ZnUiCore/Widgets/UiImage.h>
#include <ZnUiCore/Widgets/UiTextBlock.h>
#include <ZnUiCore/Widgets/UiViewportSlot.h>
#include <gtest/gtest.h>

#include <utility>

namespace
{
	using namespace zen;
	using namespace zen::ui;

	/** 指定個数の Image を縦に並べた CacheLayer を作り、境界と先頭 Image を返す。 */
	struct LayerFixture final
	{
		UiCacheLayer* layer{ nullptr };
		UiImage* firstImage{ nullptr };
		UiTextBlock* text{ nullptr };
	};

	[[nodiscard]] std::unique_ptr<UiWidget> BuildLayer(const std::size_t imageCount, LayerFixture& out)
	{
		auto text{ Text().Content(u8"label").Build() };
		out.text = text.get();
		auto firstImage{ Image().PreferredSize(Vector2f{ 10.0f, 10.0f }).Build() };
		out.firstImage = firstImage.get();
		auto layer{ CacheLayer().Children(std::move(text), std::move(firstImage)).Build() };
		out.layer = layer.get();
		// 残りは境界の内側へ直接足す(Children はビルダー段階のみなので AddChild で)。
		for (std::size_t i{ 1 }; i < imageCount; ++i)
		{
			out.layer->AddChild(Image().PreferredSize(Vector2f{ 10.0f, 10.0f }).Build());
		}
		return layer;
	}

	TEST(UiCacheLayerTest, OnlyDirtyLayerIsRecorded)
	{
		UiRoot root{};
		FakeFontProvider fonts{};
		root.SetFontProvider(&fonts);
		root.SetViewportSize(Vector2f{ 400.0f, 400.0f });

		LayerFixture left{};
		LayerFixture right{};
		constexpr std::size_t kWidgetsPerLayer{ 500 };
		auto leftLayer{ BuildLayer(kWidgetsPerLayer, left) };
		auto rightLayer{ BuildLayer(kWidgetsPerLayer, right) };
		root.SetContent(Overlay().Children(std::move(leftLayer), std::move(rightLayer)).Build());
		root.UpdateLayout();

		UiDrawList drawList{};
		ASSERT_TRUE(root.PaintIfNeeded(drawList));
		EXPECT_EQ(root.GetLastPaintStats().recordedCacheLayers, 2u);
		EXPECT_EQ(root.GetLastPaintStats().replayedCacheLayers, 0u);
		EXPECT_EQ(left.layer->GetRecordCount(), 1u);
		EXPECT_EQ(right.layer->GetRecordCount(), 1u);
		const std::size_t vertexCount{ drawList.Vertices().size() };
		EXPECT_GT(vertexCount, 0u);

		// 左の 1 ラベルだけ変える → 記録し直すのは左だけ。右は再生。頂点総数は変わらない。
		left.text->SetColor(LinearColor::FromSrgb(1.0f, 0.0f, 0.0f, 1.0f));
		root.UpdateLayout();
		ASSERT_TRUE(root.PaintIfNeeded(drawList));
		EXPECT_EQ(root.GetLastPaintStats().recordedCacheLayers, 1u);
		EXPECT_EQ(root.GetLastPaintStats().replayedCacheLayers, 1u);
		EXPECT_EQ(left.layer->GetRecordCount(), 2u);
		EXPECT_EQ(right.layer->GetRecordCount(), 1u);
		EXPECT_EQ(drawList.Vertices().size(), vertexCount);

		// 何も変えなければ paint 自体が起きない。
		EXPECT_FALSE(root.PaintIfNeeded(drawList));
	}

	TEST(UiCacheLayerTest, ReplayIsByteIdenticalToFreshRecording)
	{
		UiRoot root{};
		FakeFontProvider fonts{};
		root.SetFontProvider(&fonts);
		root.SetViewportSize(Vector2f{ 300.0f, 300.0f });

		LayerFixture fixture{};
		auto layer{ BuildLayer(20, fixture) };
		auto marker{ Image().PreferredSize(Vector2f{ 5.0f, 5.0f }).Anchors(UiAnchorPreset::BottomRight).Build() };
		UiImage* const markerPtr{ marker.get() };
		root.SetContent(Overlay().Children(std::move(layer), std::move(marker)).Build());
		root.UpdateLayout();

		UiDrawList fresh{};
		ASSERT_TRUE(root.PaintIfNeeded(fresh));

		// 境界の外側だけ変える(marker の色)→ 境界は再生される。結果は全再記録と同一でなければならない。
		markerPtr->SetTint(LinearColor::FromSrgb(0.0f, 1.0f, 0.0f, 1.0f));
		UiDrawList replayed{};
		ASSERT_TRUE(root.PaintIfNeeded(replayed));
		EXPECT_EQ(root.GetLastPaintStats().replayedCacheLayers, 1u);

		ASSERT_EQ(replayed.Vertices().size(), fresh.Vertices().size());
		ASSERT_EQ(replayed.Indices().size(), fresh.Indices().size());
		ASSERT_EQ(replayed.Commands().size(), fresh.Commands().size());
		for (std::size_t i{ 0 }; i < replayed.Indices().size(); ++i)
		{
			EXPECT_EQ(replayed.Indices()[i], fresh.Indices()[i]);
		}
		// marker(最後の 4 頂点)以外は位置・UV が一致。
		for (std::size_t i{ 0 }; i + 4 < replayed.Vertices().size(); ++i)
		{
			EXPECT_EQ(replayed.Vertices()[i].position, fresh.Vertices()[i].position);
			EXPECT_EQ(replayed.Vertices()[i].color, fresh.Vertices()[i].color);
		}
	}

	TEST(UiCacheLayerTest, AncestorTransformChangeForcesRerecord)
	{
		UiRoot root{};
		root.SetViewportSize(Vector2f{ 200.0f, 200.0f });

		LayerFixture fixture{};
		auto layer{ BuildLayer(3, fixture) };
		auto wrapper{ Overlay().Children(std::move(layer)).Build() };
		UiWidget* const wrapperPtr{ wrapper.get() };
		root.SetContent(std::move(wrapper));
		root.UpdateLayout();

		UiDrawList drawList{};
		ASSERT_TRUE(root.PaintIfNeeded(drawList));
		EXPECT_EQ(fixture.layer->GetRecordCount(), 1u);

		// 境界より外側の祖先にレンダートランスフォーム → 記録時の変換と違うので再記録される(絵は壊れない)。
		wrapperPtr->SetRenderScale(Vector2f{ 0.5f, 0.5f });
		ASSERT_TRUE(root.PaintIfNeeded(drawList));
		EXPECT_EQ(root.GetLastPaintStats().recordedCacheLayers, 1u);
		EXPECT_EQ(fixture.layer->GetRecordCount(), 2u);
		// 頂点は 0.5 倍スケール後の座標(中心 pivot (100,100): 先頭 Image の (0,0) → (50,50))。
		ASSERT_FALSE(drawList.Vertices().empty());
		EXPECT_NEAR(drawList.Vertices()[0].position.GetX(), 50.0f, 0.001f);
		EXPECT_NEAR(drawList.Vertices()[0].position.GetY(), 50.0f, 0.001f);
	}

	TEST(UiCacheLayerTest, NestedLayersInvalidateOutward)
	{
		UiRoot root{};
		root.SetViewportSize(Vector2f{ 200.0f, 200.0f });

		auto inner{ CacheLayer().Children(Image().PreferredSize(Vector2f{ 10.0f, 10.0f })).Build() };
		UiCacheLayer* const innerPtr{ inner.get() };
		UiImage* const innerImage{ static_cast<UiImage*>(innerPtr->GetChildren()[0]) };
		auto outer{ CacheLayer().Children(std::move(inner)).Build() };
		UiCacheLayer* const outerPtr{ outer.get() };
		root.SetContent(std::move(outer));
		root.UpdateLayout();

		UiDrawList drawList{};
		ASSERT_TRUE(root.PaintIfNeeded(drawList));
		EXPECT_EQ(innerPtr->GetRecordCount(), 1u);
		EXPECT_EQ(outerPtr->GetRecordCount(), 1u);

		// 内側の変更は外側の記録(内側の再生結果を含む)も無効にする。
		innerImage->SetTint(LinearColor::FromSrgb(1.0f, 0.0f, 0.0f, 1.0f));
		ASSERT_TRUE(root.PaintIfNeeded(drawList));
		EXPECT_EQ(innerPtr->GetRecordCount(), 2u);
		EXPECT_EQ(outerPtr->GetRecordCount(), 2u);
		EXPECT_EQ(drawList.Vertices().size(), 4u);
		const uint32_t red{ ToVertexColor(LinearColor::FromSrgb(1.0f, 0.0f, 0.0f, 1.0f)) };
		EXPECT_EQ(drawList.Vertices()[0].color, red);
	}

	TEST(UiCacheLayerTest, ViewportSlotsAreReplayed)
	{
		UiRoot root{};
		root.SetViewportSize(Vector2f{ 200.0f, 200.0f });

		auto slot{ std::make_unique<UiViewportSlot>() };
		slot->SetViewportId(7);
		slot->SetPreferredSize(Vector2f{ 50.0f, 40.0f });
		auto layer{ CacheLayer().Children(std::move(slot)).Build() };
		auto marker{ Image().PreferredSize(Vector2f{ 5.0f, 5.0f }).Build() };
		UiImage* const markerPtr{ marker.get() };
		root.SetContent(Overlay().Children(std::move(layer), std::move(marker)).Build());
		root.UpdateLayout();

		UiDrawList drawList{};
		ASSERT_TRUE(root.PaintIfNeeded(drawList));
		ASSERT_EQ(root.GetViewportSlots().size(), 1u);
		EXPECT_EQ(root.GetViewportSlots()[0].viewportId, 7u);

		// 境界外の変更で再生経路を通っても、合成項目は再発行される。
		markerPtr->SetTint(LinearColor::FromSrgb(0.0f, 0.0f, 1.0f, 1.0f));
		ASSERT_TRUE(root.PaintIfNeeded(drawList));
		EXPECT_EQ(root.GetLastPaintStats().replayedCacheLayers, 1u);
		ASSERT_EQ(root.GetViewportSlots().size(), 1u);
		EXPECT_EQ(root.GetViewportSlots()[0].viewportId, 7u);
		EXPECT_EQ(root.GetViewportSlots()[0].rect.Width(), 50.0f);
	}

	TEST(UiCacheLayerTest, FontVersionChangeForcesRerecord)
	{
		UiRoot root{};
		FakeFontProvider fonts{};
		root.SetFontProvider(&fonts);
		root.SetViewportSize(Vector2f{ 200.0f, 200.0f });

		LayerFixture fixture{};
		root.SetContent(BuildLayer(2, fixture));
		root.UpdateLayout();

		UiDrawList drawList{};
		ASSERT_TRUE(root.PaintIfNeeded(drawList));
		EXPECT_EQ(fixture.layer->GetRecordCount(), 1u);

		// グリフキャッシュ世代が進む=記録済みのグリフ UV は古い。境界外の要因でも再記録される。
		++fonts.version;
		root.RequestRepaint();
		ASSERT_TRUE(root.PaintIfNeeded(drawList));
		EXPECT_EQ(fixture.layer->GetRecordCount(), 2u);
	}
}
