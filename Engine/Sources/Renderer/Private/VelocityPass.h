#pragma once
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>

namespace zen
{
	class MeshFeature;
	class RenderGraph;
	class RenderView;
	class ShaderLibrary;

	/** VelocityPass の出力。depth は UseDepthTarget で version が進んだ**新しいハンドル**
	* (以後の深度 Read はこれを使うこと。古いハンドルは RenderGraph の version 検査で落ちる)。 */
	struct VelocityOutput final
	{
		RGTextureHandle velocity{};
		RGTextureHandle depth{};
	};

	/**
	* TAA 用の velocity パス。transform が前フレームから変わった動的メッシュだけを
	* シーン深度に対して **depth EQUAL(書き込み無し)** で描き、UV 空間モーションを RG16F へ書く
	* (MeshVelocity.slang)。静的ピクセル(クリア値 0)は resolve 側のカメラ再投影がカバーする。
	* PSO/b1 はパス先頭で set-once(packet 側は無効/0。ShadowRenderer と同じ規約)。
	*/
	class VelocityPass final
	{
	public:
		VelocityPass(rhi::Device& device, ShaderLibrary& shaders);
		~VelocityPass();

		VelocityPass(const VelocityPass&) = delete;
		VelocityPass& operator=(const VelocityPass&) = delete;

		/** velocity(RG16F、クリア 0)と更新後 depth ハンドルを返す。動的メッシュ 0 でもクリア済みを返す。 */
		[[nodiscard]] VelocityOutput AddPass(RenderGraph& graph, RGTextureHandle sceneDepth,
			const MeshFeature* meshes, RenderView& view);

	private:
		rhi::Device& _device;
		rhi::PipelineHandle _pipeline{};
	};
}
