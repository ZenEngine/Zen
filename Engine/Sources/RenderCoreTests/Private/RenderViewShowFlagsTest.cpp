#include <ZnRenderCore/RenderViewSettings.h>

#include <gtest/gtest.h>

// per-view ショーフラグ(RenderViewSettings.showFlags)の判定規則。
// 実装は constexpr な純関数群なので、描画を立てずに規則そのものを固定する:
//  - 親子: PostProcessing を落とすと Bloom / DepthOfField / MotionBlur は「表示しない」(ビットは残る)
//  - 独立: AntiAliasing / Ssao / Ssr / VolumetricFog / VolumetricClouds は親に従わない
//  - PIE: applyShowFlags=false で **中身を残したまま全部 ON 扱い**(エディタのフラグがゲームへ漏れない)
namespace zen::test
{
	namespace
	{
		TEST(RenderViewShowFlags, DefaultsShowEverythingButCollision)
		{
			const RenderViewSettings settings{};
			EXPECT_EQ(settings.showFlags, ShowFlags::Default);
			EXPECT_EQ(ShowFlags::Default, ShowFlags::All & ~ShowFlags::Collision);
			EXPECT_TRUE(settings.applyShowFlags);
			// コリジョンのワイヤは調べるときに出すもの = 既定 OFF。他の配置ギズモは ON。
			EXPECT_FALSE(settings.IsShown(ShowFlags::Collision));
			EXPECT_TRUE(settings.IsShown(ShowFlags::SplineGizmos));
			EXPECT_TRUE(settings.IsShown(ShowFlags::LightGizmos));
			EXPECT_TRUE(settings.IsShown(ShowFlags::TerrainVolumeGizmos));
			EXPECT_TRUE(settings.IsShown(ShowFlags::PostProcessing));
			EXPECT_TRUE(settings.IsShown(ShowFlags::Bloom));
			EXPECT_TRUE(settings.IsShown(ShowFlags::AntiAliasing));
			EXPECT_TRUE(settings.IsShown(ShowFlags::VolumetricClouds));
		}

		TEST(RenderViewShowFlags, PostProcessParentGatesItsChildren)
		{
			RenderViewSettings settings{};
			settings.showFlags = ShowFlags::All & ~ShowFlags::PostProcessing;

			// 子はビットが立っていても表示されない(呼び出し側が親を気にしなくて済むのが IsShown の役目)。
			EXPECT_FALSE(settings.IsShown(ShowFlags::Bloom));
			EXPECT_FALSE(settings.IsShown(ShowFlags::DepthOfField));
			EXPECT_FALSE(settings.IsShown(ShowFlags::MotionBlur));
			EXPECT_TRUE(HasFlag(settings.showFlags, ShowFlags::Bloom)) << "ビットは残る = 親を戻せば子も戻る";

			// ライティング機能と AA は親に従わない(UE も Post Processing とは別グループ)。
			EXPECT_TRUE(settings.IsShown(ShowFlags::AntiAliasing));
			EXPECT_TRUE(settings.IsShown(ShowFlags::Ssao));
			EXPECT_TRUE(settings.IsShown(ShowFlags::Ssr));
			EXPECT_TRUE(settings.IsShown(ShowFlags::VolumetricFog));
			EXPECT_TRUE(settings.IsShown(ShowFlags::VolumetricClouds));

			settings.showFlags = ShowFlags::All;
			EXPECT_TRUE(settings.IsShown(ShowFlags::Bloom));
		}

		TEST(RenderViewShowFlags, IndividualFlagsDoNotAffectEachOther)
		{
			RenderViewSettings settings{};
			settings.showFlags = ShowFlags::All & ~ShowFlags::Ssr;

			EXPECT_FALSE(settings.IsShown(ShowFlags::Ssr));
			EXPECT_TRUE(settings.IsShown(ShowFlags::Ssao));
			EXPECT_TRUE(settings.IsShown(ShowFlags::Bloom));
			EXPECT_TRUE(settings.IsShown(ShowFlags::PostProcessing));
		}

		TEST(RenderViewShowFlags, NoneHidesEveryFeature)
		{
			RenderViewSettings settings{};
			settings.showFlags = ShowFlags::None;

			EXPECT_FALSE(settings.IsShown(ShowFlags::PostProcessing));
			EXPECT_FALSE(settings.IsShown(ShowFlags::Bloom));
			EXPECT_FALSE(settings.IsShown(ShowFlags::DepthOfField));
			EXPECT_FALSE(settings.IsShown(ShowFlags::MotionBlur));
			EXPECT_FALSE(settings.IsShown(ShowFlags::AntiAliasing));
			EXPECT_FALSE(settings.IsShown(ShowFlags::Ssao));
			EXPECT_FALSE(settings.IsShown(ShowFlags::Ssr));
			EXPECT_FALSE(settings.IsShown(ShowFlags::VolumetricFog));
			EXPECT_FALSE(settings.IsShown(ShowFlags::VolumetricClouds));
		}

		// PIE(GameWorld を描く viewport)では、エディタが何を落としていても全機能 ON として扱う。
		// フラグの中身は消さないので、Stop で編集中のトグルへそのまま戻る。
		TEST(RenderViewShowFlags, PlayInEditorIgnoresEditorFlagsWithoutClearingThem)
		{
			RenderViewSettings settings{};
			settings.showFlags = ShowFlags::None; // エディタで全部落とした状態
			settings.applyShowFlags = false;      // EngineLoop が play 中の viewport へ書く値

			EXPECT_TRUE(settings.IsShown(ShowFlags::PostProcessing));
			EXPECT_TRUE(settings.IsShown(ShowFlags::Bloom));
			EXPECT_TRUE(settings.IsShown(ShowFlags::DepthOfField));
			EXPECT_TRUE(settings.IsShown(ShowFlags::MotionBlur));
			EXPECT_TRUE(settings.IsShown(ShowFlags::AntiAliasing));
			EXPECT_TRUE(settings.IsShown(ShowFlags::Ssao));
			EXPECT_TRUE(settings.IsShown(ShowFlags::Ssr));
			EXPECT_TRUE(settings.IsShown(ShowFlags::VolumetricFog));
			EXPECT_TRUE(settings.IsShown(ShowFlags::VolumetricClouds));

			// Stop 相当: 編集中のトグルが失われていないこと(= 消さずに無視している証明)。
			EXPECT_EQ(settings.showFlags, ShowFlags::None);
			settings.applyShowFlags = true;
			EXPECT_FALSE(settings.IsShown(ShowFlags::Bloom));
		}

		TEST(RenderViewShowFlags, BitwiseOperatorsStayWithinTheDefinedSet)
		{
			// ~ は All でマスクする(未定義ビットが立たない = 将来ビットを足しても取り違えない)。
			EXPECT_EQ(~ShowFlags::None, ShowFlags::All);
			EXPECT_EQ(~ShowFlags::All, ShowFlags::None);

			ShowFlags flags{ ShowFlags::None };
			flags |= ShowFlags::Bloom;
			EXPECT_TRUE(HasFlag(flags, ShowFlags::Bloom));
			flags &= ~ShowFlags::Bloom;
			EXPECT_FALSE(HasFlag(flags, ShowFlags::Bloom));

			EXPECT_TRUE(IsPostProcessChild(ShowFlags::Bloom));
			EXPECT_TRUE(IsPostProcessChild(ShowFlags::DepthOfField));
			EXPECT_TRUE(IsPostProcessChild(ShowFlags::MotionBlur));
			EXPECT_FALSE(IsPostProcessChild(ShowFlags::PostProcessing));
			EXPECT_FALSE(IsPostProcessChild(ShowFlags::AntiAliasing));
			EXPECT_FALSE(IsPostProcessChild(ShowFlags::Ssr));
			EXPECT_FALSE(IsPostProcessChild(ShowFlags::Collision));
		}

		// コンポーネント可視化(配置ギズモ)は DebugDrawCategory → ShowFlags の写像で per-view に切る。
		// Default(分類なし)は None を返す = ショーフラグで消えない、が DebugDrawPass の前提。
		TEST(RenderViewShowFlags, DebugCategoriesMapToTheirOwnFlag)
		{
			EXPECT_EQ(ShowFlagForDebugCategory(DebugDrawCategory::Default), ShowFlags::None);
			EXPECT_EQ(ShowFlagForDebugCategory(DebugDrawCategory::Collision), ShowFlags::Collision);
			EXPECT_EQ(ShowFlagForDebugCategory(DebugDrawCategory::LightGizmo), ShowFlags::LightGizmos);
			EXPECT_EQ(ShowFlagForDebugCategory(DebugDrawCategory::ReflectionProbeGizmo),
				ShowFlags::ReflectionProbeGizmos);
			EXPECT_EQ(ShowFlagForDebugCategory(DebugDrawCategory::DecalGizmo), ShowFlags::DecalGizmos);
			EXPECT_EQ(ShowFlagForDebugCategory(DebugDrawCategory::PlayerStartGizmo),
				ShowFlags::PlayerStartGizmos);
			EXPECT_EQ(ShowFlagForDebugCategory(DebugDrawCategory::SplineGizmo), ShowFlags::SplineGizmos);
			EXPECT_EQ(ShowFlagForDebugCategory(DebugDrawCategory::TerrainVolumeGizmo), ShowFlags::TerrainVolumeGizmos);
			// 分類はすべて別のビットへ写る(Default 以外)= スプラインと地形ボリュームが同じスイッチにならない。
			ShowFlags seen{ ShowFlags::None };
			for (uint32_t category{ 1 }; category < kDebugDrawCategoryCount; ++category)
			{
				const ShowFlags flag{ ShowFlagForDebugCategory(static_cast<DebugDrawCategory>(category)) };
				EXPECT_NE(flag, ShowFlags::None) << category;
				EXPECT_FALSE(HasFlag(seen, flag)) << category;
				seen |= flag;
			}
		}

		TEST(RenderViewShowFlags, ComponentGizmosAreIndependentAndIgnoredInPlay)
		{
			RenderViewSettings settings{};
			settings.showFlags = ShowFlags::All & ~ShowFlags::Collision;
			EXPECT_FALSE(settings.IsShown(ShowFlags::Collision));
			// 他のギズモもポストプロセス親も巻き込まない(独立ビット)。
			EXPECT_TRUE(settings.IsShown(ShowFlags::LightGizmos));
			EXPECT_TRUE(settings.IsShown(ShowFlags::DecalGizmos));
			EXPECT_TRUE(settings.IsShown(ShowFlags::Bloom));

			// PIE: エディタで切ったコリジョン表示はゲーム描画へ漏れない(中身は残る)。
			settings.applyShowFlags = false;
			EXPECT_TRUE(settings.IsShown(ShowFlags::Collision));
			settings.applyShowFlags = true;
			EXPECT_FALSE(settings.IsShown(ShowFlags::Collision));
		}
	}
}
