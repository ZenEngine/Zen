#pragma once
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderCore/DrawPacket.h>
#include <ZnCore/Containers/Span.h>
#include <cstdint>

namespace zen
{
	struct RenderPipelineContext;

	/**
	* **能力(capability)**: あるノードが他ノードへ提供する**振る舞い**の契約(成果 = データ、能力 = サービス)。
	* ノードは Describe で `ProvidesCapability<C>()` / `RequiresCapability<C>()` を宣言し、提供側は
	* `QueryCapability(C::kCapabilityName)` で自分を返す。利用側は `ctx.pipeline.Capability<C>()` で引く
	* (compile が provider の存在を検証するので、Requires したノードでは non-null が保証される)。
	* これにより「Output を差し替える」= 同じ能力を提供する別ノードを Recipe で採用するだけで、
	* Wireframe / DebugView / Collect は差し替え先を知らずに動く(具象ノード型への FindNode 依存を持たない)。
	*
	* 契約: 能力の実装は **成果ストアを読まない**(必要な値は引数で受ける)。成果アクセスの監査は呼び出し元ノードの
	* 宣言で行われるため、実装側が ctx.Read すると呼び出し元の宣言と食い違って違反になる。
	*/

	/** 出力段が提供する能力: 露出解決・置き換え表示へのオーバーレイ合成・エディタ overlay の有無。 */
	class IOutputServices
	{
	public:
		static constexpr const char8_t* kCapabilityName{ u8"OutputServices" };

		virtual ~IOutputServices() = default;

		/** 露出の解決結果(呼び出しごとの値。ノードの可変状態には書かない)。 */
		struct ExposureResolution final
		{
			float manualExposure{ 1.0f };   // 自動露出が無効/Manual のときにトーンマップ前へ掛ける線形露出
			RGBufferHandle autoState{};     // 自動露出の状態バッファ(有効なら GPU 常駐値が manualExposure より優先)
		};
		/**
		* 露出の解決: Manual は固定露出(EV100 → 線形)を返し、Auto は自動露出パスを積んで状態バッファを返す。
		* 通常出力(トーンマップ)とバッファ可視化(SceneColorHdr 等)で共有。sceneColor = 呼び出し元が読んだ HDR。
		*/
		[[nodiscard]] virtual ExposureResolution ResolveExposure(RenderPipelineContext& ctx, RGTextureHandle sceneColor) = 0;
		/**
		* 置き換え表示(バッファ可視化/ワイヤフレーム)へ選択/操作オーバーレイ(アウトライン/ギズモ/軸ナビ)を合成。
		* selection = 呼び出し元が読んだ DrawLists の選択マスク列。
		*/
		[[nodiscard]] virtual RGTextureHandle AddReplacementOverlayPasses(RenderPipelineContext& ctx, RGTextureHandle ldrColor,
			Span<const DrawPacket> selection) = 0;
		/** 選択アウトラインを持つか(Collect が SelectionMask リストを集めるかの判定)。 */
		[[nodiscard]] virtual bool HasSelectionOutline() const noexcept = 0;
		/** エディタ開発アイコンを持つか(Collect が EditorIcon リストを集めるかの判定)。 */
		[[nodiscard]] virtual bool HasEditorIcons() const noexcept = 0;
	};

	/** GPU オブジェクトピッキングを提供する能力(エディタ viewport のみ)。 */
	class IPickingServices
	{
	public:
		static constexpr const char8_t* kCapabilityName{ u8"PickingServices" };

		virtual ~IPickingServices() = default;

		/** ピクセル座標でピックを要求する(最後の要求が勝つ)。 */
		virtual void RequestPick(uint32_t x, uint32_t y) = 0;
		/** 未処理のピック要求があるか(Collect が Picking リストを集めるかの判定)。 */
		[[nodiscard]] virtual bool HasPendingPick() const noexcept = 0;
		/** 完了したピック結果を取り出す(true = outPickingId 有効。0 = 何もない)。 */
		[[nodiscard]] virtual bool TryConsumePick(uint64_t currentFrameIndex, uint32_t& outPickingId) = 0;
		/**
		* 置き換え表示(ワイヤフレーム)向けのピックパスを積む: ID ラインラスタ + 自前深度 + 近傍探索(線そのものに当てる)。
		* picking = 呼び出し元が読んだ DrawLists の Picking 列。
		*/
		virtual void AddWireframePickPasses(RenderPipelineContext& ctx, Span<const DrawPacket> picking) = 0;
	};
}
