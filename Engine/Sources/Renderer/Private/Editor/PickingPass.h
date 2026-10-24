#pragma once
#include <ZnRenderCore/DrawPacket.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnCore/Containers/Span.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <cstdint>
#include <optional>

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

		/** ピクセル座標でピックを要求する(最後の要求が勝つ。結果は TryConsumeResult で受け取る)。 */
		void RequestPick(uint32_t x, uint32_t y);

		/** 未処理のピック要求があるか(パイプラインが Picking リストの収集要否=DrawListMask を決める判定)。 */
		[[nodiscard]] bool HasPendingPick() const noexcept { return _pending.has_value(); }

		/**
		* 要求があれば ID パス+抽出+readback コピーを graph へ積む(無ければ何もしない)。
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
		void AddPasses(RenderGraph& graph, Span<const DrawPacket> packets, RGTextureHandle sceneDepth, RenderView& view,
			RGTextureHandle visBuffer = {}, RGBufferHandle meshletVisibleList = {}, uint32_t meshletInstancesSrv = 0,
			bool wireframeLines = false, uint32_t meshletMeshesSrv = 0);

		/**
		* 完了したピック結果を取り出す(GPU 完了済み=提出から MaxFramesInFlight 後)。
		* 取り出せたら true(outPickingId は 0 = 何もない、それ以外 = binder の採番 ID)。
		*/
		[[nodiscard]] bool TryConsumeResult(uint64_t currentFrameIndex, uint32_t& outPickingId);

	private:
		struct PendingPick final
		{
			uint32_t x{ 0 };
			uint32_t y{ 0 };
		};

		/** readback リング 1 スロットの管理(提出フレームを記録し、N フレーム後に読む)。 */
		struct InFlightSlot final
		{
			uint64_t frameIndex{ 0 };
			bool armed{ false };
		};

		rhi::Device& _device;
		rhi::PipelineHandle _idPipeline{};      // VsMeshPicking/PsMeshPicking(R32_Uint + depth EQUAL)
		rhi::PipelineHandle _idWirePipeline{};  // 同シェーダのラインラスタ版(自前深度 Greater。ワイヤ表示用)
		rhi::PipelineHandle _extractPipeline{}; // CsPickingExtract(1 texel → 4B バッファ)
		rhi::BufferHandle _readback{};          // 4B × MaxFramesInFlight のリング(Readback ヒープ)
		std::optional<PendingPick> _pending{};
		InFlightSlot _inFlight[rhi::MaxFramesInFlight]{};
	};
}
