#pragma once
#include "GBufferPass.h" // GBufferOutput
#include <ZnRenderer/DecalFeature.h>
#include <ZnRenderer/GpuUploadArray.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>

#include <vector>

namespace zen
{
	class PsoCache;
	class RenderGraph;
	class RenderView;
	class ShaderLibrary;

	/**
	* deferred G-Buffer デカール。G-Buffer 生成直後(SSAO/ライティングより前)に、DecalFeature の
	* ボックス群を投影して albedo / 法線 / R・M を書き換える(Decal.slang)。
	*
	* - 法線(RG16F oct)は HW ブレンド不可 → 事前に法線+深度を transient へコピーし、PS が
	*   decode → lerp → re-encode で全書きする。深度コピーは元深度を read-only DSV(early-Z 棄却)として
	*   使うため(同一サブリソースの DSV+SRV 同時バインド回避)。
	* - per-view: CPU フラスタムカリング + カメラ内外で 2 グループに分割(外=frontface+深度テスト
	*   GreaterEqual=完全遮蔽ピクセルを early-Z 棄却 / 内=backface+テスト無し)。グループ間の
	*   sortOrder 順は保てない(カメラが片方の箱内にある重なりのみ=許容)。
	*/
	class DecalPass final
	{
	public:
		DecalPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
		~DecalPass();

		DecalPass(const DecalPass&) = delete;
		DecalPass& operator=(const DecalPass&) = delete;

		/** デカール群を G-Buffer へ合成するパス群を積む(可視デカール 0 個なら no-op)。 */
		void AddPass(RenderGraph& graph, const GBufferOutput& gbuffer, RenderView& view, DecalFeature& decals,
			uint64_t frameIndex);

	private:
		rhi::Device& _device;
		rhi::PipelineHandle _preparePipeline{}; // 法線+深度コピー(フルスクリーン MRT2)
		rhi::PipelineHandle _outsidePipeline{}; // frontface + 深度テスト GreaterEqual(early-Z 遮蔽棄却)
		rhi::PipelineHandle _insidePipeline{};  // backface + テスト無し(カメラが箱内)
		TGpuUploadArray<GpuDecal> _viewDecals;  // per-view の可視デカール(外グループ → 内グループの順)
		std::vector<GpuDecal> _scratch{};       // 分割/連結の作業領域(フレーム毎のヒープ確保なし)
		std::vector<GpuDecal> _insideScratch{};
	};
}
