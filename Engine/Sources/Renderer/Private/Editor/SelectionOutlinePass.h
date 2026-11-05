#pragma once
#include <ZnRenderer/Pipeline/LdrOutput.h>
#include <ZnRenderCore/DrawPacket.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnCore/Containers/Span.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>

namespace zen
{
	class RenderGraph;
	class RenderView;
	class PsoCache;
	class ShaderLibrary;

	/**
	* 選択アウトライン(選択中オブジェクトの縁取り)。選択中インスタンスを R8_Unorm マスクへ描き(深度なし=
	* 遮蔽越しでも全シルエット)、スクリーンスペースのエッジ検出で LDR へ縁取りを合成する。
	* 複数選択はマスクの合併になり、選択集合の境界だけが縁取られる。
	* エッジ検出はジオメトリ非依存なので、将来メッシュレット化してもマスク描画の差し替えだけで互換。
	*/
	/**
	* VisBuffer 由来の選択マスク入力(GPU 生成の植生 = CPU 側に描画 packet が無いインスタンス。Foliage.md M7)。
	* selectedPickingIds が空なら使わない。visBuffer/visibleList は GBuffer/MeshletCull product から。
	*/
	struct VisBufferSelectionMask final
	{
		RGTextureHandle visBuffer{};
		RGBufferHandle visibleList{};
		uint32_t instancesSrv{ 0 };
		uint32_t meshesSrv{ 0 }; // メッシュレコードの表(MeshletScene::MeshesSrv)
		uint32_t visWidth{ 0 };
		uint32_t visHeight{ 0 };
		Span<const uint32_t> selectedPickingIds{};
		[[nodiscard]] bool IsUsable() const noexcept
		{
			return visBuffer.IsValid() && visibleList.IsValid() && !selectedPickingIds.empty() && visWidth > 0 && visHeight > 0;
		}
	};

	class SelectionOutlinePass final
	{
	public:
		SelectionOutlinePass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
		~SelectionOutlinePass();

		SelectionOutlinePass(const SelectionOutlinePass&) = delete;
		SelectionOutlinePass& operator=(const SelectionOutlinePass&) = delete;

		/**
		* マスク描画+縁取り合成を graph へ積み、合成後の LDR ハンドルを返す。
		* `packets` は SelectionMask リスト(MeshFeature が selected インスタンスだけ提出済み。
		* graph フレームメモリ上)。空なら何もしない(ldrColor をそのまま返す)。
		*/
		[[nodiscard]] RGTextureHandle AddPass(RenderGraph& graph, RGTextureHandle ldrColor,
			Span<const DrawPacket> packets, RenderView& view, const VisBufferSelectionMask* visMask = nullptr);

	private:
		rhi::Device& _device;
		rhi::PipelineHandle _maskPipeline{};      // 選択インスタンス → R8_Unorm マスク
		LdrPipelines _compositePipeline{}; // マスクのエッジ検出 → LDR へブレンド合成(描く先の形式で選ぶ)
		rhi::PipelineHandle _visMaskPipeline{};   // CsSelectionMaskFromVisBuffer(GPU 生成の植生の選択)
	};
}
