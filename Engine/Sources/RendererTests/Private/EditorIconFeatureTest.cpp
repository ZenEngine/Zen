#include <ZnRenderCore/ShaderConstantSlot.h>
#include <ZnRenderer/EditorIconFeature.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/RenderSystem.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderViewSettings.h>
#include <ZnRhi/Rhi.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <memory>
#include <utility>

// エディタ開発アイコン feature の「登録 → 提出」検証: 保持インスタンス(位置/アイコン名/ピッキング ID/選択)
// から、view の DrawListMask と per-view 設定(showEditorIcons)に従って正しいリストへ DrawPacket が
// 提出されること。GPU 実行は FullPipelineStabilityTest(パス同居)が担う。
namespace zen::test
{
	TEST(EditorIconFeature, SubmitsToIconPickingAndSelectionLists)
	{
		std::unique_ptr<rhi::Device> device{ rhi::CreateDevice(
			rhi::DeviceDesc{ .validationLevel = rhi::ValidationLevel::Disabled, .rootSignature = zen::MakeGlobalRootSignatureDesc() }) };
		if (!device)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		{
			RenderSystem system{ std::move(device) };
			RenderScene scene{ system };
			EditorIconFeature& icons{ scene.GetEditorIconFeature() };

			// アイコンアトラスの staging 転送(scene 生成時に積まれる)を実行する
			// (GpuUploadManager は Flush 漏れを dtor で検出する契約)。
			system.GetDevice().BeginFrame();
			system.GetUploads().Flush();
			system.GetDevice().EndFrame();

			// 提出順の契約: アイコン packet(専用 PSO 持ち)は Picking/SelectionMask リストで
			// メッシュ packet(パス側 set-once PSO)の後に並ぶ = feature 登録順が mesh より後。
			const auto& features{ scene.Features() };
			const auto meshIt{ std::find(features.begin(), features.end(),
				static_cast<IRenderFeature*>(&scene.GetMeshFeature())) };
			const auto iconIt{ std::find(features.begin(), features.end(),
				static_cast<IRenderFeature*>(&icons)) };
			ASSERT_NE(meshIt, features.end());
			ASSERT_NE(iconIt, features.end());
			EXPECT_LT(meshIt - features.begin(), iconIt - features.begin());

			// 2 個登録: 1 個はピック対象(ID 採番済み)、もう 1 個は選択中(未知名はプレースホルダに
			// 落ちるだけで提出契約は同じ = アトラス PNG の有無にテストが依存しない)。
			const EditorIconHandle pickable{ icons.AcquireIcon(EditorIconDesc{
				Vector3f{ 0.0f, 1.0f, 0.0f }, StringId{ u8"PointLight" },
				LinearColor{ 1.0f, 0.9f, 0.35f, 1.0f } }) };
			const EditorIconHandle selected{ icons.AcquireIcon(EditorIconDesc{
				Vector3f{ 2.0f, 1.0f, -3.0f }, StringId{ u8"Camera" },
				LinearColor{ 0.9f, 0.9f, 0.95f, 1.0f } }) };
			icons.SetPickingId(pickable, 7);
			icons.SetSelected(selected, true);
			EXPECT_TRUE(icons.HasSelection());

			const auto makeView = [](const bool showIcons)
			{
				RenderView view{};
				view.SetDimensions(640, 360);
				RenderViewSettings settings{};
				settings.showEditorIcons = showIcons;
				view.SetSettings(settings);
				DrawListMask mask{};
				mask.Set(DrawListTags::EditorIcon);
				mask.Set(DrawListTags::Picking);
				mask.Set(DrawListTags::SelectionMask);
				view.SetDrawListMask(mask);
				return view;
			};

			// 表示 ON: カラー = 全アイコン / Picking = ID 採番済みのみ / SelectionMask = 選択中のみ。
			{
				RenderView view{ makeView(true) };
				icons.CollectDrawPackets(view);
				EXPECT_EQ(view.GetDrawPacketCount(DrawListTags::EditorIcon), 2u);
				EXPECT_EQ(view.GetDrawPacketCount(DrawListTags::Picking), 1u);
				EXPECT_EQ(view.GetDrawPacketCount(DrawListTags::SelectionMask), 1u);

				// Picking/SelectionMask の packet は専用 PSO を運ぶ(パス側 set-once の上書き規約)。
				EXPECT_TRUE(view.GetDrawList(DrawListTags::Picking)[0].state.pipeline.IsValid());
				EXPECT_TRUE(view.GetDrawList(DrawListTags::SelectionMask)[0].state.pipeline.IsValid());
			}

			// 表示 OFF(per-view): 3 リストとも提出しない = 非表示アイコンはクリックも奪わない。
			{
				RenderView view{ makeView(false) };
				icons.CollectDrawPackets(view);
				EXPECT_EQ(view.GetDrawPacketCount(DrawListTags::EditorIcon), 0u);
				EXPECT_EQ(view.GetDrawPacketCount(DrawListTags::Picking), 0u);
				EXPECT_EQ(view.GetDrawPacketCount(DrawListTags::SelectionMask), 0u);
			}

			// 解放は冪等(選択カウントも戻る)。
			icons.ReleaseIcon(selected);
			EXPECT_FALSE(icons.HasSelection());
			icons.ReleaseIcon(selected); // 二重解放は no-op
			icons.ReleaseIcon(pickable);
			EXPECT_EQ(icons.IconCount(), 0u);

			system.GetDevice().WaitIdle();
		}
	}
}
