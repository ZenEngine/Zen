#pragma once
#include <ZnRenderCore/RenderCoreApi.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnRenderCore/TemporalHistoryKey.h>
#include <cstdint>
#include <string>

namespace zen
{
	class RenderGraph;

	/** HistoryTexture::Import が返す 1 フレーム分のハンドル。 */
	struct HistoryTextureHandles final
	{
		RGTextureHandle prev{};   // 前フレーム内容(SRV 読み)。valid==false のとき読まないこと。
		RGTextureHandle cur{};    // 今フレームの書き込み先。import は discard のため**全域を上書きすること**。
		bool valid{ false };      // false = 初回 / リサイズ / Invalidate 直後(prev の内容は未定義)。
	};

	/**
	* フレームを跨いで生存するピンポン式の履歴テクスチャ(テンポラルリプロジェクション/TAA 系の基盤)。
	* 物理テクスチャを 2 枚所有し、毎フレーム `Import` で「前フレームの読み(prev)」と「今フレームの
	* 書き(cur)」として RenderGraph へ import する(役割は Import ごとに自動で入れ替わる)。
	*
	* アクセス不変条件:
	* - 両テクスチャとも finalAccess=steadyAccess 固定で import するため、毎グラフ終端で必ず
	*   steadyAccess に戻る(グラフの epilogue はパスが触らなかった import も finalAccess へ遷移させる)。
	*   よって次フレームの prev の currentAccess は常に steadyAccess でよい。
	* - cur は currentAccess=Undefined(discard)で import する。**消費側は毎フレーム全ピクセルを
	*   上書きする契約**(compute なら範囲外スレッドを早期 return し、範囲内は全分岐で必ず書き込む)。
	*
	* steadyAccess の選択指針:
	* - ピクセルシェーダで消費するなら SrvPixel(既定)。
	* - compute のみで読み書きする履歴(雲の再投影等)は SrvCompute を渡すと不要なレイアウト往復を避けられる。
	*
	* 所有について: 履歴は視点依存リソース。viewport 専属の RenderPipeline(とそのパス)がメンバとして
	* 保持する(パイプライン = 1 viewport 専属。RenderSystem::GetOrCreateViewportPipeline 参照)
	* (ViewportContext は視点記述子であり GPU リソースを持たない)。
	*
	* リサイズ/無効化: Import 時に desc の不一致を検出すると 2 枚とも作り直し、valid=false を返す
	* (DestroyTexture は遅延解放のためインフライトでも安全)。カメラカット等は Invalidate() を呼ぶ。
	* GPU クリアは不要で、valid=false が「履歴を読まず cur だけ書く」ことを消費側へ伝える。
	*/
	class ZNRENDERCORE_API HistoryTexture final
	{
	public:
		HistoryTexture(rhi::Device& device, const char8_t* debugName,
			rhi::PipelineAccess steadyAccess = rhi::PipelineAccess::SrvPixel);
		~HistoryTexture();

		HistoryTexture(const HistoryTexture&) = delete;
		HistoryTexture& operator=(const HistoryTexture&) = delete;
		HistoryTexture(HistoryTexture&& other) noexcept;
		HistoryTexture& operator=(HistoryTexture&& other) noexcept;

		/**
		* 今フレームの prev/cur をグラフへ import して返す。フレームにつき 1 回だけ呼ぶこと
		* (key は RenderView::GetHistoryKey() = Engine フレーム番号 + view の履歴世代)。
		* desc の usage には ShaderResource と書き込み側(UnorderedAccess or RenderTarget)を含めること。
		*
		* 有効性の判定(いずれかで valid=false):
		*  - 初回 / リサイズ・フォーマット変更(物理を作り直す)
		*  - key.epoch が前回と違う(ViewportContext::InvalidateTemporalHistory = カメラカット・シーン差し替え等)
		*  - key.frameIndex が「最後に確定したフレーム + 1」でない(TAA の OFF→ON、描画スキップ、長い非表示)
		*  - Invalidate() 直後
		*
		* **確定は実行後**: Import 時点では状態を進めない。graph.Execute() の末尾で、cur に cull されなかった
		* 書き手があったときだけパリティを反転し「確定フレーム = key.frameIndex」を記録する。Compile だけで
		* 破棄されたグラフや、書き手が cull されたフレームでは状態が進まず、次フレームは前回確定した prev を
		* (連続性を満たせば)そのまま使う。呼び出し側は graph の実行完了までこのオブジェクトを移動/破棄しないこと。
		*/
		[[nodiscard]] HistoryTextureHandles Import(
			RenderGraph& graph, const rhi::TextureDesc& desc, TemporalHistoryKey key);

		/** 履歴を無効化する(カメラカット等)。次の Import が valid=false を返す。 */
		void Invalidate() noexcept { _hasHistory = false; }

	private:
		[[nodiscard]] bool DescChanged(const rhi::TextureDesc& desc) const noexcept;
		void ReleaseTextures() noexcept;

		rhi::Device* _device{ nullptr };
		std::u8string _namePrev{};
		std::u8string _nameCur{};
		rhi::PipelineAccess _steadyAccess{ rhi::PipelineAccess::SrvPixel };
		rhi::TextureHandle _textures[2]{};
		rhi::TextureDesc _desc{};
		uint32_t _parity{ 0 };
		bool _hasHistory{ false };
		uint64_t _lastImportFrame{ ~0ull };
		uint64_t _lastProducedFrame{ ~0ull }; // 最後に実行後 commit されたフレーム(連続性判定の基準)
		uint32_t _epoch{ 0 };                 // 最後に Import した履歴世代
	};
}
