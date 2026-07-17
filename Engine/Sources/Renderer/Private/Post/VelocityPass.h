#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderCore/DrawPacket.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnCore/Containers/Span.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>

namespace zen
{
	class MeshletScene;
	class RenderGraph;
	class RenderView;
	class PsoCache;
	class ShaderLibrary;

	/**
	* メッシュレット経路の velocity 入力(VisBuffer カリングの出力)。レガシー velocity は depth EQUAL
	* 前提だが、メッシュレット経路の深度は DAG cut+MS 変換で書かれ EQUAL が成立しない(picking と同じ)。
	* 可視リストを同じ MS 変換式で再ラスタする = 深度ビット一致で EQUAL が通る。nullptr = レガシーのみ。
	*/
	struct MeshletVelocityDraw final
	{
		const MeshletScene* scene{};
		RGBufferHandle visibleList{};      // 詰め後の密リスト(二相なら復活分 [n1,n1+n2) を含む)
		RGBufferHandle meshDispatchArgs{}; // 相1(単相なら全量)のグループ数
		RGBufferHandle counters{};         // byte8 = n1(相2 追記の slotBase)
		RGBufferHandle deferredArgs{};     // 二相の相2(復活分)dispatch 引数。無効 = 単相
		uint32_t capacity{ 0 };
	};

	/**
	* TAA 用の velocity パス。transform が前フレームから変わった動的メッシュだけを
	* シーン深度に対して **depth EQUAL(読み取り専用アタッチ=version を進めない)** で描き、
	* UV 空間モーションを RG16F へ書く(MeshVelocity.slang)。静的ピクセル(クリア値 0)は
	* resolve 側のカメラ再投影がカバーする。PSO/b1 はパス先頭で set-once(packet 側は無効/0)。
	*/
	class ZNRENDERER_API VelocityPass final
	{
	public:
		VelocityPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
		~VelocityPass();

		VelocityPass(const VelocityPass&) = delete;
		VelocityPass& operator=(const VelocityPass&) = delete;

		/**
		* velocity テクスチャ(RG16F、クリア 0)を返す。動的メッシュ 0 でもクリア済みを返す。
		* `packets` は Velocity リスト(MeshFeature が動いたインスタンスだけ提出済み。graph フレームメモリ上)。
		* `meshlet` 非 null でメッシュレット経路のインスタンスも MS 再ラスタで velocity を書く
		* (moved フラグはシェーダ側判定 = 静的クラスタは 0 出力)。
		*/
		[[nodiscard]] RGTextureHandle AddPass(RenderGraph& graph, RGTextureHandle sceneDepth,
			Span<const DrawPacket> packets, RenderView& view,
			const MeshletVelocityDraw* meshlet = nullptr);

	private:
		rhi::Device& _device;
		rhi::PipelineHandle _pipeline{};
		rhi::PipelineHandle _meshletPipeline{}; // メッシュレット経路(MS 再ラスタ・同じ RT/深度契約)
	};
}
