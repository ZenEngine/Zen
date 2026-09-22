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
	* これにより「Picking を外す」「TAA をアップスケーラに差し替える」が、利用側ノードは差し替え先を知らずに動く
	* (具象ノード型への FindNode 依存を持たない)。
	*
	* 能力にするのは**振る舞い**だけ。値の共有(露出の解決結果 等)は成果(Product)で表す — 旧 IOutputServices
	* (露出解決/置き換え表示へのオーバーレイ合成/オーバーレイの有無)は、露出 = ExposureProduct、オーバーレイ = 全分岐で走る
	* AfterOutput ノード(SceneOverlay / EditorHud)、有無 = RenderPipelineDesc.editorOverlays に分解して廃止した。
	*
	* 契約: 能力の実装は **成果ストアを読まない**(必要な値は引数で受ける)。成果アクセスの監査は呼び出し元ノードの
	* 宣言で行われるため、実装側が ctx.Read すると呼び出し元の宣言と食い違って違反になる。
	*/

	/**
	* テンポラル AA / アップスケーラが提供する能力: **サブピクセルジッタ系列と内部解像度の希望**。
	* 結線層(ViewportRenderer)は view を組む前に `RenderPipeline::ResolveTemporalViewSetup` 経由でこれを引き、
	* 返ったジッタ(内部解像度のピクセル単位)を viewToClip へ注入する。TAA ノード(Halton 8 位相)と
	* アップスケーラノード(FSR/XeSS: 出力/内部比に応じた長い系列 + 品質段階からの内部解像度)が provider になる。
	* provider はパイプラインに 1 つ(重複は compile エラー)= Recipe で Taa を差し替える単位がここ。
	*
	* ジッタ規約: `pixelX/pixelY` は**内部解像度のピクセル単位**([-0.5, 0.5])で、NDC への写像は
	* `ndc += 2 * pixel / renderSize`(x/y とも同符号。PerView.jitter と同じ向き)。SDK 固有の符号(XeSS は y 反転)は
	* provider 側で吸収する。
	*/
	class ITemporalJitterProvider
	{
	public:
		static constexpr const char8_t* kCapabilityName{ u8"TemporalJitterProvider" };

		virtual ~ITemporalJitterProvider() = default;

		struct Request final
		{
			uint64_t frameIndex{ 0 };      // viewport ローカルのフレーム番号(系列の位相)
			uint32_t outputWidth{ 0 };     // 出力(viewport)解像度
			uint32_t outputHeight{ 0 };
			float requestedRenderScale{ 1.0f }; // r.RenderScale(provider が希望を持たないときの内部解像度比)
		};
		struct Result final
		{
			bool active{ false };          // true = このフレームはジッタを注入し velocity を集める(テンポラル蓄積が動く)
			float renderScale{ 1.0f };     // 内部解像度比(0.25..1)。provider が希望を持たなければ request の値をそのまま返す
			float pixelX{ 0.0f };          // 内部解像度ピクセル単位のジッタ(active=false なら 0)
			float pixelY{ 0.0f };
		};
		/** このフレームのジッタと内部解像度比を解決する(呼び出しごとの値。成果ストアは読まない)。 */
		[[nodiscard]] virtual Result ResolveTemporalSetup(const Request& request) const noexcept = 0;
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
