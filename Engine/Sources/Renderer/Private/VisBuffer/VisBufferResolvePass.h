#pragma once
#include <ZnRenderer/RendererApi.h>
#include "../GBuffer/GBufferPass.h" // GBufferOutput / kGBuffer*Format(出力契約を共有)
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderer/MaterialSystem.h> // MaterialBufferRef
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
	* VisBuffer のマテリアルリゾルブ: VisBuffer をデコードし、三角形再フェッチ+透視補正バリセントリックで
	* インターポラントを復元、マテリアルを評価して G-Buffer MRT へ書く。
	*
	* **マテリアル実行の範囲限定**: 分類 CS が 8x8px タイルごとの「存在バケット」ビットマスクを書き、
	* バケットごとの draw はタイルクアッドの DrawInstanced(VS がマスクを読み、不要タイルを NaN で棄却)。
	* PS 側もバケット早期棄却(最小ロード)を持つ = タイル内のバケット混在は画素単位で解決する。
	* 出典: REAC 2025 Capcom p33-35(シェーダ分類マスク+NaN quad kill)/ Nanite の material tiles と同思想。
	*
	* 出力は AddGBufferPass と同じ GBufferOutput 契約(深度は VisBuffer ラスタのものを通す)なので、
	* SSAO/ライティング以降は無変更で動く。
	*/
	class ZNRENDERER_API VisBufferResolvePass final
	{
	public:
		VisBufferResolvePass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
		~VisBufferResolvePass();

		VisBufferResolvePass(const VisBufferResolvePass&) = delete;
		VisBufferResolvePass& operator=(const VisBufferResolvePass&) = delete;

		[[nodiscard]] GBufferOutput AddPass(
			RenderGraph& graph, uint32_t width, uint32_t height,
			const MeshletScene& scene, const MeshletCullOutputs& cull, const VisBufferOutput& visBuffer,
			const Matrix44f& viewProj, const Vector3f& cameraPos, const MaterialBufferRef& materials,
			float timeSeconds = 0.0f);

		/**
		* インターリーブ順(相1リゾルブ→レガシー→相2)の相2リゾルブ: 既存 G-Buffer(target)へ
		* **Load_Store で追記**する。visBuffer は相2 直前に payload クリア済み(AddAppendPass の
		* clearPayload)前提 = payload が残る画素は相2 で深度勝ちした画素だけなので、上書きが正しい。
		*/
		void AddAppendPass(
			RenderGraph& graph, uint32_t width, uint32_t height,
			const MeshletScene& scene, const MeshletCullOutputs& cull, const VisBufferOutput& visBuffer,
			const Matrix44f& viewProj, const Vector3f& cameraPos, const MaterialBufferRef& materials,
			float timeSeconds, const GBufferOutput& target);

	private:
		GBufferOutput AddPassInternal(
			RenderGraph& graph, uint32_t width, uint32_t height,
			const MeshletScene& scene, const MeshletCullOutputs& cull, const VisBufferOutput& visBuffer,
			const Matrix44f& viewProj, const Vector3f& cameraPos, const MaterialBufferRef& materials,
			float timeSeconds, const GBufferOutput* appendTarget);

		rhi::Device& _device;
		rhi::PipelineHandle _classifyPipeline{}; // CsVisBufferClassify(タイル×バケットのビットマスク生成)
	};
}
