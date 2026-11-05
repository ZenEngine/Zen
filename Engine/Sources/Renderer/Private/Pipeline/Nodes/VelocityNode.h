#pragma once

#include <ZnRenderer/Pipeline/IRenderPipelineNode.h>
#include <ZnRenderer/Pipeline/RenderPhase.h>
#include <ZnRenderer/Pipeline/RenderPipelineProducts.h>
#include <ZnRhi/RhiFwd.h>
#include <memory>

namespace zen
{
	class VelocityPass;
	struct RenderFrame;

	/**
	* Velocity(AfterGBuffer+20): 動的メッシュ + メッシュレット経路を G-Buffer の深度に depth EQUAL で描く。
	* G-Buffer の直後に作る = 履歴を再投影する全消費者(SSR / RT 反射のテンポラル・TAA・DOF/MB・外部アップスケーラ)が
	* 動体の速度を使える。水面(RT1 として書き足す)・髪・TAA・ポストは後段で modifiesIfPresent。
	* 生成条件 = TAA/外部 AA・水・モーションブラー・SSR/反射・Velocity 表示のいずれか(IsWanted)。
	*/
	class VelocityNode final : public IRenderPipelineNode
	{
	public:
		ZEN_RENDER_PIPELINE_NODE(u8"Velocity")
		static void Describe(RenderPipelineNodeDeclarationBuilder& builder);
		explicit VelocityNode(const RenderPipelineBuildContext& context);
		~VelocityNode() override;

		void BuildGraph(RenderFrame& ctx) override;
		[[nodiscard]] VelocityPass& Pass() noexcept { return *_velocityPass; }

	private:
		/** このフレームに velocity の消費者が居るか(無ければパスを積まない = 再ラスタのコストを払わない)。 */
		[[nodiscard]] static bool IsWanted(const RenderFrame& ctx, const DrawListsProduct::Type& drawLists);

		rhi::Device& _device;
		std::unique_ptr<VelocityPass> _velocityPass; // velocity(動的メッシュ + メッシュレット再ラスタ・depth EQUAL)
	};
}
