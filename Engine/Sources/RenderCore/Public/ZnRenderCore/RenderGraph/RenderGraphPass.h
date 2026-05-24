#pragma once
#include "RenderGraphRegistry.h"
#include <ZnRhi/Rhi.h>
#include <utility>
#include <vector>

namespace zen
{
	struct TextureAccess final
	{
		RenderGraphTextureHandle handle{};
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

	protected:
		std::vector<TextureAccess> _textureAccesses{};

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

	private:
		void Execute(const RenderGraphRegistry& registry, rhi::CommandContext& commandContext)
		{
			_execute(registry, _passData, commandContext);
		}

		PassData _passData;
		ExecuteLambda _execute;
	};
}