#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/Vector3.h>
#include <cstdint>

namespace zen
{
	class RenderGraph;
	class PsoCache;
	class ShaderLibrary;
	class MeshletScene;
	struct MeshletCullOutputs;
	struct VisBufferOutput;

	/**
	* VisBuffer ソフトウェアラスタ(Nanite 型・要 64bit アトミック)。小メッシュレットをコンピュートで
	* ラスタし、スクリーンサイズの 64bit バッファ(`depth<<32 | payload`)へ `InterlockedMax64` で書く。
	* materialize パスが payload を R32_UINT VisBuffer へ、depth を D32(reverse-Z)へ展開する
	* (= 既存リゾルブ・下流は無改修。HW と同一の VisBuffer/深度契約)。
	*
	* Stage 1(全 SW モード): カリングの可視リスト + dispatch args(HW と共有)をそのまま消費して全
	* メッシュレットを SW ラスタし、HW をバイパスした最終 VisBuffer/深度を返す。
	*/
	class ZNRENDERER_API VisBufferSwRasterPass final
	{
	public:
		VisBufferSwRasterPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
		~VisBufferSwRasterPass();

		VisBufferSwRasterPass(const VisBufferSwRasterPass&) = delete;
		VisBufferSwRasterPass& operator=(const VisBufferSwRasterPass&) = delete;

		/**
		* SW ラスタ + materialize を積み、R32_UINT VisBuffer + D32 深度(= VisBufferOutput)を返す。
		* `cull.visibleList`(SW 対象メッシュレット)と `cull.meshDispatchArgs`(グループ数 = スロット数)を消費。
		*/
		[[nodiscard]] VisBufferOutput AddPass(
			RenderGraph& graph, uint32_t width, uint32_t height,
			const MeshletScene& scene, const MeshletCullOutputs& cull, const Matrix44f& viewProj);

		/**
		* Stage 2 ハイブリッド: カリングが分類した SW スロット(cull.slotClass=1)だけを SW ラスタし、
		* HW ラスタ済みターゲット(hwTarget)へ **深度テスト(Greater)でマージ追記**する(近い方が勝つ)。
		* HW 側は同じ slotClass で SW スロットをスキップ済み = 判定1箇所なので二重描画も穴もない。
		* SW 未書き画素は discard で HW を保持。
		*/
		void AddMergePass(
			RenderGraph& graph, uint32_t width, uint32_t height,
			const MeshletScene& scene, const MeshletCullOutputs& cull, const Matrix44f& viewProj,
			const VisBufferOutput& hwTarget);

		/**
		* 検証用: true = 全三角形を near クリップの経路で処理する(投影済みの頂点を使う早道を通さない)。
		* 早道と結果がビット一致することをテストで比べるためのスイッチ。本番は既定(false)のまま。
		*/
		void SetForceClipPathForTests(const bool force) noexcept { _forceClipPath = force; }

	private:
		/**
		* 共通部: 64bit SW バッファ確保 → 0 クリア → SW ラスタ(DispatchIndirect)。AddPass(全 SW)と
		* AddMergePass(ハイブリッド = useSlotClass で SW 担当スロットのみ)が共有する。
		*/
		[[nodiscard]] RGBufferHandle AddClearAndRasterPasses(
			RenderGraph& graph, uint32_t width, uint32_t height,
			const MeshletScene& scene, const MeshletCullOutputs& cull, const Matrix44f& viewProj,
			bool useSlotClass, const char8_t* bufferName);

		rhi::Device& _device;
		bool _forceClipPath{ false };
		rhi::PipelineHandle _clearPipeline{};      // 64bit バッファ 0 クリア(compute)
		rhi::PipelineHandle _rasterPipeline{};     // SW ラスタ(compute・InterlockedMax64)
		rhi::PipelineHandle _materializePipeline{}; // 64bit → R32_UINT + SV_Depth(graphics fullscreen・Always/Clear)
		rhi::PipelineHandle _mergePipeline{};       // 同上だが深度テスト Greater(HW ターゲットへマージ追記)
	};
}
