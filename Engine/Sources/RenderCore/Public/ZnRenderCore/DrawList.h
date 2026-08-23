#pragma once
#include <ZnRenderCore/RenderCoreApi.h>
#include <ZnCore/AssertionMacros.h>
#include <cstddef>
#include <cstdint>

namespace zen
{
	/**
	* view 単位の draw list の種別ハンドル。実体は DrawListTagRegistry(名前 → リスト index)が
	* 払い出す index。feature は「参加できるリスト」へ描画候補を提出し、パスは自分のタグのリストを消費する。
	* エンジン標準タグは <see cref="DrawListTags"/> の extern const(コンパイル時チェックされる合流点)。
	* feature 固有のタグは各モジュールが GetDrawListTagRegistry().AcquireTag で増やす(RenderCore の編集不要)。
	*/
	class DrawListTag final
	{
	public:
		static constexpr uint8_t kInvalidIndex{ 0xFFu };

		constexpr DrawListTag() noexcept = default;
		constexpr explicit DrawListTag(uint8_t index) noexcept : _index{ index } {}

		[[nodiscard]] constexpr bool IsValid() const noexcept { return _index != kInvalidIndex; }
		[[nodiscard]] constexpr uint8_t Index() const noexcept { return _index; }
		[[nodiscard]] friend constexpr bool operator==(DrawListTag, DrawListTag) noexcept = default;

	private:
		uint8_t _index{ kInvalidIndex };
	};

	/** registry のタグ容量(= DrawListMask のビット幅。O3DE Atom と同じ 64)。 */
	inline constexpr size_t kDrawListTagCapacity{ 64 };

	/** 収集対象リストのビットマスク。パイプラインが毎フレーム組み、feature が NeedsDrawList で参照する。 */
	struct DrawListMask final
	{
		uint64_t bits{ 0 };

		[[nodiscard]] static uint64_t Bit(DrawListTag tag) noexcept
		{
			ZEN_EXPECTS(tag.IsValid());
			return 1ull << tag.Index();
		}
		void Set(DrawListTag tag) noexcept { bits |= Bit(tag); }
		[[nodiscard]] bool Has(DrawListTag tag) const noexcept { return (bits & Bit(tag)) != 0; }
	};

	/**
	* エンジン標準の draw list タグ(定義は DrawListTagRegistry.cpp。static init で registry から取得)。
	* ここに足すのは「RenderCore の標準語彙」と言えるものだけ。feature 固有タグは各モジュール側で払い出す。
	*/
	namespace DrawListTags
	{
		// 不透明 G-Buffer(マテリアル PSO + b1 設定済み。sortKey=materialSlot)
		extern ZNRENDERCORE_API const DrawListTag GBuffer;
		// シャドウ深度(PSO/b1 はパス側 set-once。packet は無効 PSO/b1=0 で提出)
		extern ZNRENDERCORE_API const DrawListTag ShadowDepth;
		// TAA velocity(動いたインスタンスのみ)
		extern ZNRENDERCORE_API const DrawListTag Velocity;
		// GPU ピッキング(pickingId != 0 のみ)
		extern ZNRENDERCORE_API const DrawListTag Picking;
		// 選択アウトラインのマスク(selected のみ)
		extern ZNRENDERCORE_API const DrawListTag SelectionMask;
		// ポイントライト距離マップの Masked 専用リスト。Masked マテリアルのサブメッシュだけを提出し、
		// packet は距離書き込み+マスク discard の per-material PSO(無効=共通 PSO で不透明縮退)を運ぶ。
		// 不透明はこのリストに載らない(距離パスは ShadowDepth リストの洗い済み packet で描く)。
		extern ZNRENDERCORE_API const DrawListTag ShadowDistance;
		// エディタ開発アイコン(ビルボードスプライト)の LDR 合成リスト。EditorIconFeature が提出し、
		// EditorIconPass(editorOverlays パイプラインのみ)が消費する。sortKey = 奥→手前(アルファ合成順)。
		extern ZNRENDERCORE_API const DrawListTag EditorIcon;
		// ワイヤフレーム表示(ViewMode::Wireframe)。全ジオメトリを一律提出(PSO/b1 はパス側 set-once。
		// メッシュレット経路の別なく提出=線表示は簡約ジオメトリではなくフル解像度で描く)。
		extern ZNRENDERCORE_API const DrawListTag Wireframe;
	}
}
