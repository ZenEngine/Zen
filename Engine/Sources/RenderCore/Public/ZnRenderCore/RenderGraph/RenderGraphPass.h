#pragma once
#include "RenderGraphRegistry.h"
#include <ZnRhi/Rhi.h>
#include <utility>

namespace zen
{
	class RenderGraphPass
	{
	public:
		virtual ~RenderGraphPass() = default;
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

	private:
		void Execute(const RenderGraphRegistry& registry, rhi::CommandContext& commandContext)
		{
			_execute(registry, _passData, commandContext);
		}

		PassData _passData;
		ExecuteLambda _execute;
	};
}