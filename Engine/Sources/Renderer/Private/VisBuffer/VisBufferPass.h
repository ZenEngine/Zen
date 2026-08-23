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

	/** VisBuffer の可視 ID フォーマット(R32_UINT): `(visibleSlot << 7 | triangleIndex) + 1`。無効 = 0(クリア値)。 */
	inline constexpr rhi::TextureFormat kVisBufferFormat{ rhi::TextureFormat::R32_Uint };

	/** VisBuffer ラスタの出力(深度は G-Buffer と同じ D32 reverse-Z を共有する)。 */
	struct VisBufferOutput final
	{
		RGTextureHandle visBuffer{};
		RGTextureHandle depth{};
	};

	/**
	* VisBuffer ラスタパス(HW 経路): カリングの可視リストを非インデックス DrawIndirect(count buffer 付き)
	* 1 発で描き、payload を R32_UINT へ、深度を D32(reverse-Z)へ書く。マテリアル評価はしない。
	*/
	class ZNRENDERER_API VisBufferPass final
	{
	public:
		VisBufferPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
		~VisBufferPass();

		VisBufferPass(const VisBufferPass&) = delete;
		VisBufferPass& operator=(const VisBufferPass&) = delete;

		/**
		* useHybridClass=true(ハイブリッド)のとき、カリングが分類した SW スロット(cull.slotClass=1)を
		* HW で描かず SW に譲る(判定はカリングの1箇所 = HW/SW で食い違わない)。false = HW が全描画。
		* Masked バケットがあれば同一パス内で opaque の後に**バケット毎の masked dispatch**
		* (cook 産マスク評価 PS のメッシュ PSO・同一 args)を続けて記録する。
		* materialBufferSrv = 共有マテリアルパラメータバッファ(masked PS の params 引き先。masked 無しなら未使用)。
		* timeSeconds = 経過時間 秒(masked PS の SurfaceContext.time。primitive 経由で転写)。
		*/
		[[nodiscard]] VisBufferOutput AddPass(
			RenderGraph& graph, uint32_t width, uint32_t height,
			const MeshletScene& scene, const MeshletCullOutputs& cull, const Matrix44f& viewProj,
			bool useHybridClass = false, uint32_t materialBufferSrv = rhi::InvalidBindlessIndex,
			float timeSeconds = 0.0f);

		/**
		* 二相 render-once の相2: 既存の VisBuffer/深度(相1 の描画結果)へ **追記描画**する(Load_Store)。
		* 密リスト(相1の visibleList = 復活分が [n1, n1+n2) に追記詰め済み)を、相2 専用 dispatch args
		* (グループ数 = 復活数)+ slotBase = counters[byte8](= n1)で描く。
		* 深度テスト(Greater)で相1 の手前/奥が正しく合成される(= 各クラスタ 1 回描き)。
		* Masked バケットも同構造で追記される。
		*/
		void AddAppendPass(
			RenderGraph& graph, const MeshletScene& scene,
			RGBufferHandle compactedList, RGBufferHandle meshDispatchArgs, RGBufferHandle counters,
			uint32_t capacity, const VisBufferOutput& target, const Matrix44f& viewProj,
			uint32_t materialBufferSrv = rhi::InvalidBindlessIndex, float timeSeconds = 0.0f);

		/**
		* Masked バケットだけを既存ターゲットへ追記描画する(Load_Store)。全 SW ラスタモード
		* (r.VisBuffer.SwRaster 1)用: SW は masked スロットを描かない契約なので、materialize 後に
		* この HW dispatch がマスク付きで描く。masked バケットが無ければ何も積まない。
		*/
		void AddMaskedPass(
			RenderGraph& graph, const MeshletScene& scene, const MeshletCullOutputs& cull,
			const VisBufferOutput& target, const Matrix44f& viewProj, uint32_t materialBufferSrv,
			float timeSeconds = 0.0f);

	private:
		rhi::Device& _device;
		rhi::PipelineHandle _pipeline{};
	};
}
