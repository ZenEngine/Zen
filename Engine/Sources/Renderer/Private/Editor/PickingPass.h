#pragma once
#include <ZnRenderCore/DrawPacket.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnCore/Containers/Span.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnRenderer/ViewState.h>
#include <cstdint>

namespace zen
{
	class RenderGraph;
	class RenderView;
	class PsoCache;
	class ShaderLibrary;

	/**
	* GPU オブジェクトピッキング(エンティティ ID バッファ方式)。
	*
	* ピック要求のあるフレームだけ、全メッシュを R32_Uint ターゲットへ pickingId で描く
	* (シーン深度に depth EQUAL = 可視フラグメントのみ ID が残る。遮蔽物が非ピック対象でも
	* 正しく「何もない」になる)。CsPickingExtract がカーソル位置の 1 texel を 4B バッファへ抽出し、
	* readback リング(SDSM と同じ MaxFramesInFlight スロット)経由で N フレーム後に CPU が読む。
	* **状態は持たない**: 要求と readback リングは view の状態(ViewState::PickingState)で、引数で受ける。
	*
	* CPU レイキャストではなく ID バッファ方式なのは、将来メッシュレット/GPU-driven 化しても
	* 「per-instance の pickingId をラスタで書く」だけで互換が保てるため。フル解像度 ID ターゲットは
	* 将来の矩形(マーキー)選択にもそのまま流用できる。pickingId → エンティティの解決は
	* RenderSceneBinder(採番元)が持つ。
	*/
	class PickingPass final
	{
	public:
		PickingPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
		~PickingPass();

		PickingPass(const PickingPass&) = delete;
		PickingPass& operator=(const PickingPass&) = delete;

		/**
		* 要求(state.hasRequest)があれば消費して、ID パス+抽出+readback コピーを graph へ積む(無ければ何もしない)。
		* 要求の座標は出力解像度(outputWidth × outputHeight)で、ここで内部解像度(view.Width × Height)へ写す。
		* `packets` は Picking リスト(MeshFeature が pickingId 付き push で提出済み。graph フレームメモリ上)。
		* `sceneDepth` は G-Buffer の深度(EQUAL テスト用)。view の FrameIndex でリングスロットを回す。
		*
		* VisBuffer 経路(r.VisBuffer 1)では、メッシュレット経路のインスタンスは ID ラスタに提出されない
		* (深度 EQUAL が DAG 簡約/MS 変換式差で成立しない)ため、`visBuffer`+`meshletVisibleList`+
		* `meshletInstancesSrv` を渡すと抽出 CS が payload → instance → pickingId を直引きする
		* (ID ラスタ非ゼロ=レガシー最前面が優先。無効ハンドルでフォールバック無効)。
		*
		* `wireframeLines` = true(ViewMode::Wireframe): ID をラインラスタ(fillmode=wireframe)+
		* 自前深度(Greater/書き込み=最前面の線が勝つ)で描き、抽出は近傍探索(ピック許容 px)。
		* 面は当たらず**線そのもの**に当たる(DCC のワイヤ表示のクリック選択)。sceneDepth は使わない
		* (無効ハンドル可)。
		*/
		void AddPasses(RenderGraph& graph, ViewState::PickingState& state, uint32_t outputWidth, uint32_t outputHeight,
			Span<const DrawPacket> packets, RGTextureHandle sceneDepth, RenderView& view,
			RGTextureHandle visBuffer = {}, RGBufferHandle meshletVisibleList = {}, uint32_t meshletInstancesSrv = 0,
			bool wireframeLines = false, uint32_t meshletMeshesSrv = 0) const;

		/**
		* 完了したピック結果を取り出す(GPU 完了済み=提出から MaxFramesInFlight 後)。
		* 取り出せたら true(outPickingId は 0 = 何もない、それ以外 = binder の採番 ID)。
		*/
		[[nodiscard]] static bool TryConsumeResult(rhi::Device& device, ViewState::PickingState& state,
			uint64_t currentFrameIndex, uint32_t& outPickingId);

	private:
		rhi::Device& _device;
		rhi::PipelineHandle _idPipeline{};      // VsMeshPicking/PsMeshPicking(R32_Uint + depth EQUAL)
		rhi::PipelineHandle _idWirePipeline{};  // 同シェーダのラインラスタ版(自前深度 Greater。ワイヤ表示用)
		rhi::PipelineHandle _extractPipeline{}; // CsPickingExtract(1 texel → 4B バッファ)
	};
}
