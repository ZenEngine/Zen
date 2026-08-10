#pragma once
#include <cstddef>
#include <cstdint>

namespace zen
{
	/**
	* view 単位の draw list の種別。feature は「参加できるリスト」へ描画候補を提出し、
	* パスは自分のタグのリストを消費する。現状は固定 enum(feature/pass が動的に増える段階で
	* registry 化する)。
	*/
	enum class DrawListTag : uint8_t
	{
		GBuffer = 0,   // 不透明 G-Buffer(マテリアル PSO + b1 設定済み。sortKey=materialSlot)
		ShadowDepth,   // シャドウ深度(PSO/b1 はパス側 set-once。packet は無効 PSO/b1=0 で提出)
		Velocity,      // TAA velocity(動いたインスタンスのみ)
		Picking,       // GPU ピッキング(pickingId != 0 のみ)
		SelectionMask, // 選択アウトラインのマスク(selected のみ)
		// ポイントライト距離マップの Masked 専用リスト。Masked マテリアルのサブメッシュだけを提出し、
		// packet は距離書き込み+マスク discard の per-material PSO(無効=共通 PSO で不透明縮退)を運ぶ。
		// 不透明はこのリストに載らない(距離パスは ShadowDepth リストの洗い済み packet で描く)。
		ShadowDistance,
		// エディタ開発アイコン(ビルボードスプライト)の LDR 合成リスト。EditorIconFeature が提出し、
		// EditorIconPass(editorOverlays パイプラインのみ)が消費する。sortKey = 奥→手前(アルファ合成順)。
		EditorIcon,
		// ワイヤフレーム表示(ViewMode::Wireframe)。全ジオメトリを一律提出(PSO/b1 はパス側 set-once。
		// メッシュレット経路の別なく提出=線表示は簡約ジオメトリではなくフル解像度で描く)。
		Wireframe,
		Count
	};
	inline constexpr size_t kDrawListCount{ static_cast<size_t>(DrawListTag::Count) };

	/** 収集対象リストのビットマスク。パイプラインが毎フレーム組み、feature が NeedsDrawList で参照する。 */
	struct DrawListMask final
	{
		uint8_t bits{ 0 };

		[[nodiscard]] static constexpr uint8_t Bit(DrawListTag tag) noexcept
		{
			return static_cast<uint8_t>(1u << static_cast<uint8_t>(tag));
		}
		constexpr void Set(DrawListTag tag) noexcept { bits |= Bit(tag); }
		[[nodiscard]] constexpr bool Has(DrawListTag tag) const noexcept { return (bits & Bit(tag)) != 0; }
	};
}
