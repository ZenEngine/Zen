#pragma once
#include <ZnRenderCore/DrawPacket.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnCore/Containers/Span.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>

namespace zen
{
	class RenderGraph;
	class RenderView;
	class ShaderLibrary;

	/**
	* TAA 用の velocity パス。transform が前フレームから変わった動的メッシュだけを
	* シーン深度に対して **depth EQUAL(読み取り専用アタッチ=version を進めない)** で描き、
	* UV 空間モーションを RG16F へ書く(MeshVelocity.slang)。静的ピクセル(クリア値 0)は
	* resolve 側のカメラ再投影がカバーする。PSO/b1 はパス先頭で set-once(packet 側は無効/0)。
	*/
	class VelocityPass final
	{
	public:
		VelocityPass(rhi::Device& device, ShaderLibrary& shaders);
		~VelocityPass();

		VelocityPass(const VelocityPass&) = delete;
		VelocityPass& operator=(const VelocityPass&) = delete;

		/**
		* velocity テクスチャ(RG16F、クリア 0)を返す。動的メッシュ 0 でもクリア済みを返す。
		* `packets` は Velocity リスト(MeshFeature が動いたインスタンスだけ提出済み。graph フレームメモリ上)。
		*/
		[[nodiscard]] RGTextureHandle AddPass(RenderGraph& graph, RGTextureHandle sceneDepth,
			Span<const DrawPacket> packets, RenderView& view);

	private:
		rhi::Device& _device;
		rhi::PipelineHandle _pipeline{};
	};
}
