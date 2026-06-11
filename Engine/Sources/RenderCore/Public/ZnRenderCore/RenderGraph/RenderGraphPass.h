#pragma once
#include "RenderGraphRegistry.h"
#include <ZnRhi/RhiTypes.h>
#include <ZnRhi/RhiFwd.h>
#include <utility>
#include <vector>

namespace zen
{
	struct TextureAccess final
	{
		RenderGraphTextureHandle handle{};
	};

	struct RenderTargetBindingSlots
	{
	};

	class RenderGraphPass
	{
		// texture accessをRenderGraphBuilderから追加するためだけのものなので、
		// RenderGraphBuilderにだけアクセスを許可する。これは削除して、公開メソッドを追加してもいいかもしれない。
		friend class RenderGraphBuilder; 

	public:
		virtual ~RenderGraphPass() = default;

		/** カリングされている場合、Trueを返します。 */
		bool IsCulled() const { return _culled; }

		virtual void Execute(const RenderGraphRegistry& /*registry*/, rhi::CommandContext& /*commandContext*/) {}

		void SubmitBarriers(rhi::CommandContext& commandContext)
		{
			//commandContext.PipelineBarrier();
		}

		const RenderTargetBindingSlots& GetRenderTargetBindingSlots() const { return _renderTargetBindingSlots; }

	protected:
		std::vector<TextureAccess> _textureAccesses{};
		//std::pmr::vector<BarrierInfo> _prologueBarriers;
		RenderTargetBindingSlots _renderTargetBindingSlots{}; // RTV

		/** カリングされた場合、Trueとなります。 */
		bool _culled = false;
	};

	template<typename PassData, typename ExecuteLambda>
	class LambdaRenderGraphPass : public RenderGraphPass
	{
	public:
		LambdaRenderGraphPass(ExecuteLambda&& execute)
			: _execute(std::move(execute))
		{
		}

		PassData& GetPassData()
		{
			return _passData;
		}

		void Execute(const RenderGraphRegistry& registry, rhi::CommandContext& commandContext) override
		{
			_execute(registry, _passData, commandContext);
		}

	private:
		PassData _passData;
		ExecuteLambda _execute;
	};
}