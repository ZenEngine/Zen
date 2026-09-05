#pragma once

#include <ZnRenderer/Pipeline/IRenderPipelineNode.h>
#include <ZnRenderer/Pipeline/RenderPhase.h>
#include <ZnRhi/RhiFwd.h>
#include <memory>

namespace zen
{
	class VelocityPass;

	/**
	* TAA velocity(BeforeTransparents): 動的メッシュ + メッシュレット経路。水パスの前に作る = 水面が RT1 として
	* velocity を書き足せる(TAA 無効でも水があれば作る)。
	*/
	class VelocityNode final : public IRenderPipelineNode
	{
	public:
		ZEN_RENDER_PIPELINE_NODE(u8"Velocity")
		static void Describe(RenderPipelineNodeDeclarationBuilder& builder);
		explicit VelocityNode(const RenderPipelineBuildContext& context);
		~VelocityNode() override;

		void BuildGraph(RenderPipelineContext& ctx) override;
		[[nodiscard]] VelocityPass& Pass() noexcept { return *_velocityPass; }

	private:
		rhi::Device& _device;
		std::unique_ptr<VelocityPass> _velocityPass; // TAA velocity(動的メッシュのみ・depth EQUAL)
	};
}
