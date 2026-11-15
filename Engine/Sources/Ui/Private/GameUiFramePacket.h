#pragma once
#include <ZnRenderIntegration/FramePacket.h>
#include <ZnUiCore/Paint/UiDrawList.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Math/Vector2.h>
#include <cstdint>

namespace zen
{
	/**
	* ウィンドウ 1 つぶんのゲーム UI の描画データ(ウィンドウごと。Docs/Design/RenderThread_WorldPartition_FastGeo_Review.md §7-5 の段 5)。
	* ゲーム側の UiDrawList(UI の paint の結果)を、フレームパケットを組み立てる時に値で写したもの。配列はフレームパケットの
	* メモリにあり、退役まで生きる。描画(GameUi パスの記録)はこれだけを読み、ゲーム側の UiDrawList を読まない
	* = 描画中にゲーム側が次のフレームの UI を作り直しても、描いている内容は変わらない。
	* 描く物が無い窓には置かない(無い = その窓にゲーム UI は無い)。
	*/
	struct GameUiFramePacket final
	{
		static constexpr const char8_t* kFramePacketName{ u8"GameUiFramePacket" };
		static constexpr FramePacketScope kScope{ FramePacketScope::Window };
		static constexpr FramePacketKind kKind{ FramePacketKind::Input };

		Span<const ui::UiVertex> vertices{};
		Span<const uint32_t> indices{};
		Span<const ui::UiDrawCommand> commands{};
		Span<const ui::UiShapeParams> shapes{}; // SDF 形状のパラメータ列(頂点の shapeIndex が指す)
		float contentScale{ 1.0f };             // 論理 px → 物理 px の倍率
		Vector2f origin{};                      // 論理座標 (0,0) を置く物理 px 位置
	};

	/** フォントアトラスのページ 1 枚の更新(ページ全体の画素。RGBA8)。 */
	struct UiFontAtlasPageUpdate final
	{
		uint32_t pageIndex{ 0 };          // ページ番号(テクスチャ id = UiFontAtlasUploader::kFirstTextureId + pageIndex)
		uint32_t width{ 0 };
		uint32_t height{ 0 };
		Span<const uint8_t> pixels{};     // width × height × 4(フレームパケットのメモリ)
	};

	/**
	* ゲーム UI のフォントアトラス(FreeType)の変更(フレームに 1 つ)。**変更**: 変わったフレームだけ置き、描画側がちょうど 1 回
	* GPU テクスチャへ反映する(UiRenderer::BeginFrame → FramePacketSet::MarkApplied)。
	* ゲーム側のアトラス(CPU 側の真実。グリフが足されると書き換わる)のうち、まだ描画側へ渡していないページと書き換わったページの
	* 画素を値で写したもの。描画側(UiFontAtlasUploader)はこれだけを読んで GPU テクスチャを作る / 更新する
	* = 描画中にゲーム側が次のフレームのグリフを足しても、読んでいる画素は変わらない。
	*/
	struct UiFontAtlasFramePacket final
	{
		static constexpr const char8_t* kFramePacketName{ u8"UiFontAtlasFramePacket" };
		static constexpr FramePacketScope kScope{ FramePacketScope::Frame };
		static constexpr FramePacketKind kKind{ FramePacketKind::Change }; // GPU のテクスチャ(描画側が保持)を更新する

		Span<const UiFontAtlasPageUpdate> pages{};
	};
}
