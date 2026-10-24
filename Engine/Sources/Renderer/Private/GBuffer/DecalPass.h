#pragma once
#include "GBufferPass.h" // GBufferOutput
#include <ZnRenderer/DecalFeature.h>
#include <ZnRenderer/MaterialSystem.h> // MaterialBufferRef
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
	* ボックス群を投影して albedo / 法線 / R・M を書き換える(Docs/Design/Decal.md。シェーダは
	* ZnShaders.Shading.DecalMaterial)。ピクセル段はデカールごとのマテリアル(Blend Mode = Decal)の PSO で、
	* sortOrder の順を保ったまま「同じ PSO が続く区間」ごとに描画を分ける。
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
			const MaterialBufferRef& materialBuffer, uint64_t frameIndex);

		/** 描画の 1 区間(同じ PSO が続くデカール)。 */
		struct DrawRun final
		{
			rhi::PipelineHandle pipeline{};
			uint32_t first{ 0 };
			uint32_t count{ 0 };
		};

	private:
		rhi::Device& _device;
		rhi::PipelineHandle _preparePipeline{}; // 法線+深度コピー(フルスクリーン MRT2)
		TGpuUploadArray<GpuDecal> _viewDecals;  // per-view の可視デカール(外グループ → 内グループの順)
		std::vector<GpuDecal> _scratch{};       // 分割/連結の作業領域(フレーム毎のヒープ確保なし)
		std::vector<GpuDecal> _insideScratch{};
		std::vector<rhi::PipelineHandle> _scratchPipelines{}; // _scratch と同じ並びの PSO(外 = outside、内 = inside)
		std::vector<rhi::PipelineHandle> _insideScratchPipelines{};
		std::vector<DrawRun> _runs{};           // 描画の区間(外 → 内)
	};
}
