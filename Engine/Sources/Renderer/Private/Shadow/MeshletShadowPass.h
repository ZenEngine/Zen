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
		// シャドウの二相オクルージョン(r.Shadow.Meshlet.Occlusion 1。CSM カスケードのみ):
		// 前フレームのシャドウマップ HZB(Max 縮小・標準 Z)で相1をカリングし、occluded は退避 →
		// 相1深度から今フレーム HZB を作って相2で復活 → 追記描画(render-once。メインビューと同型)。
		// 出典: REAC 2025 Capcom p51-66(シャドウの二相オクルーダ=前フレームシャドウ持ち越し)。
		bool occlusionEnabled{ false };
		uint32_t occlusionMinHzbTexels{ 32 }; // r.Shadow.Meshlet.Occlusion.MinHzbTexels(粗 mip 保守化)
		// シーン深度再投影オクルージョン(r.Shadow.Meshlet.Occlusion 2。CSM カスケードのみ):
		// 今フレームのシーン深度をカスケード空間へ散布した「受光面 HZB」でカリングする。シャドウマップの
		// SPD(2048²×4)が不要 = 二相 HZB 生成の固定費なし・単相で完結(履歴/前フレーム行列も不要)。
		// 制限: 深度に無い受光面(フォワード半透明)への影は落とせない/GPU フィット(真 SDSM)時は無効。
		// 出典: GDC2026 Anvil MicroPoly p48(scene depth reprojection into shadow HZB)。
		bool occlusionReproject{ false };
		// async compute(r.Shadow.Meshlet.Async): カスケードのカリングチェーン(マルチビュー融合)と
		// 受光面 HZB を compute キューへ回し、グラフィックス(G-Buffer 残り/SSAO 等)と並走させる。
		// 履歴二相(mode 1)はシャドウ深度の SPD がグラフィックス記録に依存するため対象外。
		// 出典: GDC2026 Anvil p87(シャドウ SW ラスタを DeferredMaterial と並走させ -1ms)。
		bool asyncCompute{ false };
		RGTextureHandle sceneDepth{};   // 再投影ソース(今フレームの G-Buffer 深度。AddShadowPasses が充填)
		uint32_t sceneWidth{ 0 };
		uint32_t sceneHeight{ 0 };
		Matrix44f invMainViewProj{ Matrix44f::Identity }; // メイン NDC+depth → world(深度描画と同じジッタ入り行列の逆)
	};

	/** builder 時に Read 宣言した cull 出力(execute でそのまま registry 解決へ渡す)。 */
	struct MeshletShadowDraw final
	{
		RGBufferReadAccess visibleList{};
		RGBufferReadAccess meshDispatchArgs{};
		uint32_t instancesSrv{ 0 };
		uint32_t meshesSrv{ 0 };     // メッシュレコードの表(MeshletScene::MeshesSrv)
		uint32_t capacity{ 0 };
		uint32_t windSrv{ 0xFFFFFFFFu }; // 植生の風(MeshletScene::FoliageWindSrv。影も同じ変位で描く)
		// 真 SDSM(GPU フィット): 有効時、MS は viewProj を CPU 定数でなくこのバッファ
		// (cascadeFitOffsetBytes ブロックの列 4 本)から読む。無効 = 従来の viewProj 定数。
		RGBufferReadAccess cascadeFit{};
		uint32_t cascadeFitOffsetBytes{ 0 };
		// 片面/両面の振り分け(片面スロット = cull Back の PSO、両面スロット = cull None の PSO の 2 回 dispatch)。
		uint32_t slotsSrv{ 0xFFFFFFFFu };
		bool hasTwoSidedBuckets{ false };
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
			rhi::CommandContext& ctx, rhi::PipelineHandle pipeline, rhi::PipelineHandle twoSidedPipeline,
			generated::targets::windows_dx12::gMeshletShadowRasterCB& constants) const;

		rhi::Device& _device;
		rhi::PipelineHandle _depthPipeline{};          // 片面スロット(表面だけ。ShadowDrawSupport.h)
		rhi::PipelineHandle _depthTwoSidedPipeline{};  // 両面スロット(cull None)    // depth-only(PS 無し。CSM/スポット)
		rhi::PipelineHandle _distancePipeline{};
		rhi::PipelineHandle _distanceTwoSidedPipeline{}; // R16F 正規化距離 + D32(ポイント 6 面)
	};
}
