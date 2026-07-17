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
		*/
		[[nodiscard]] VisBufferOutput AddPass(
			RenderGraph& graph, uint32_t width, uint32_t height,
			const MeshletScene& scene, const MeshletCullOutputs& cull, const Matrix44f& viewProj,
			bool useHybridClass = false);

		/**
		* 二相 render-once の相2: 既存の VisBuffer/深度(相1 の描画結果)へ **追記描画**する(Load_Store)。
		* 密リスト(相1の visibleList = 復活分が [n1, n1+n2) に追記詰め済み)を、相2 専用 dispatch args
		* (グループ数 = 復活数)+ slotBase = counters[byte8](= n1)で描く。
		* 深度テスト(Greater)で相1 の手前/奥が正しく合成される(= 各クラスタ 1 回描き)。
		*/
		void AddAppendPass(
			RenderGraph& graph, const MeshletScene& scene,
			RGBufferHandle compactedList, RGBufferHandle meshDispatchArgs, RGBufferHandle counters,
			uint32_t capacity, const VisBufferOutput& target, const Matrix44f& viewProj);

	private:
		rhi::Device& _device;
		rhi::PipelineHandle _pipeline{};
	};
}
