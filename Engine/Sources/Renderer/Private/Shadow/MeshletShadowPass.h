#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/Vector3.h>
#include <cstdint>

namespace zen::generated::targets::windows_dx12
{
	struct gMeshletShadowRasterCB; // パス定数の生成ミラー(実体は .cpp が include)
}

namespace zen
{
	class MeshletCullPass;
	class MeshletScene;
	class MeshletShadowPass;
	class RasterPassBuilder;
	class RenderGraph;
	class RenderGraphRegistry;
	class PsoCache;
	class ShaderLibrary;
	struct MeshletCullOutputs;
	struct MeshletDeferredCullOutputs;

	/**
	* シャドウレンダラ(CSM/ローカル)へ渡すメッシュレット GPU 駆動の結線一式。nullptr = レガシー packet
	* のみ(従来挙動)。有効時はシャドウビューごとに cull(ライト空間・ortho/透視 LOD・コーン無効)→
	* 同じシャドウパス内で DispatchMeshIndirect 追記描画する。レガシー側の提出は RenderView の
	* MeshletShadowSkip が MeshletPathSupported と同一判定で抜く(経路の二重描画/欠けを防ぐ共有判定)。
	*/
	struct MeshletShadowContext final
	{
		MeshletCullPass* cullPass{};
		MeshletShadowPass* shadowPass{};
		const MeshletScene* scene{};
		float lodPixelThreshold{ 1.0f }; // r.VisBuffer.LodPixelError(シャドウはシャドウテクセル基準で適用)
		bool clusterLodEnabled{ true };  // r.VisBuffer.ClusterLod
		// シャドウの二相オクルージョン(r.Shadow.Meshlet.Occlusion。CSM カスケードのみ):
		// 前フレームのシャドウマップ HZB(Max 縮小・標準 Z)で相1をカリングし、occluded は退避 →
		// 相1深度から今フレーム HZB を作って相2で復活 → 追記描画(render-once。メインビューと同型)。
		// 出典: REAC 2025 Capcom p51-66(シャドウの二相オクルーダ=前フレームシャドウ持ち越し)。
		bool occlusionEnabled{ false };
		uint32_t occlusionMinHzbTexels{ 32 }; // r.VisBuffer.Occlusion.MinHzbTexels と同値(粗 mip 保守化)
	};

	/** builder 時に Read 宣言した cull 出力(execute でそのまま registry 解決へ渡す)。 */
	struct MeshletShadowDraw final
	{
		RGBufferReadAccess visibleList{};
		RGBufferReadAccess meshDispatchArgs{};
		uint32_t instancesSrv{ 0 };
		uint32_t capacity{ 0 };
		// 真 SDSM(GPU フィット): 有効時、MS は viewProj を CPU 定数でなくこのバッファ
		// (cascadeFitOffsetBytes ブロックの列 4 本)から読む。無効 = 従来の viewProj 定数。
		RGBufferReadAccess cascadeFit{};
		uint32_t cascadeFitOffsetBytes{ 0 };
	};

	/**
	* メッシュレットシャドウラスタ(HW メッシュシェーダ・depth-only / ポイント距離マップ)。
	* レガシー深度 PSO と同じラスタ契約(標準 Z・Less・CullMode::None・パンケーキング・バイアス)で、
	* シャドウパスの packet 実行の**後に同一パス内で**追記描画する(Load/Store の往復なし)。
	* 出典: REAC 2025 Capcom スライド 51-66(シャドウのメッシュレット化)。
	*/
	class ZNRENDERER_API MeshletShadowPass final
	{
	public:
		MeshletShadowPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
		~MeshletShadowPass();

		MeshletShadowPass(const MeshletShadowPass&) = delete;
		MeshletShadowPass& operator=(const MeshletShadowPass&) = delete;

		/**
		* シャドウ raster パスの builder で cull 出力を Read 宣言する。capacity 0 は無効(execute は no-op)。
		* cascadeFit 有効時(真 SDSM)は viewProj をフィットバッファ(cascadeFitOffsetBytes ブロック)から
		* 読む宣言も併せて行う(ExecuteDepth の viewProj 引数は未使用になる)。
		*/
		[[nodiscard]] MeshletShadowDraw Declare(RasterPassBuilder& builder,
			const MeshletScene& scene, const MeshletCullOutputs& cull,
			RGBufferHandle cascadeFit = {}, uint32_t cascadeFitOffsetBytes = 0) const;

		/** depth-only 追記(CSM カスケード/スポット)。パスの深度ターゲットへ DispatchMeshIndirect 1 発。 */
		void ExecuteDepth(const RenderGraphRegistry& registry, const MeshletShadowDraw& draw,
			rhi::CommandContext& ctx, const Matrix44f& viewProj) const;

		/** 距離マップ追記(ポイント面。R16F 正規化距離 + D32)。レガシー PsShadowDistance と同一の量。 */
		void ExecuteDistance(const RenderGraphRegistry& registry, const MeshletShadowDraw& draw,
			rhi::CommandContext& ctx, const Matrix44f& viewProj,
			const Vector3f& lightPosition, float invRange) const;

		/**
		* 二相 render-once の相2: 復活クラスタ(相1の密リスト末尾 [n1, n1+n2) に追記詰め済み)を
		* 既存のシャドウマップへ **Load_Store で追記描画**する独立パスを積む。slotBase = counters[byte8]。
		*/
		void AddDepthAppendPass(RenderGraph& graph, const MeshletScene& scene,
			const MeshletCullOutputs& phase1, const MeshletDeferredCullOutputs& deferred,
			RGTextureHandle shadowMap, const Matrix44f& viewProj) const;

	private:
		/** 共通経路: draw の SRV/容量を定数へ充填し DispatchMeshIndirect 1 コマンド(無効 draw は no-op)。 */
		void Dispatch(const RenderGraphRegistry& registry, const MeshletShadowDraw& draw,
			rhi::CommandContext& ctx, rhi::PipelineHandle pipeline,
			generated::targets::windows_dx12::gMeshletShadowRasterCB& constants) const;

		rhi::Device& _device;
		rhi::PipelineHandle _depthPipeline{};    // depth-only(PS 無し。CSM/スポット)
		rhi::PipelineHandle _distancePipeline{}; // R16F 正規化距離 + D32(ポイント 6 面)
	};
}
