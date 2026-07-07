#pragma once
#include <ZnRenderCore/RenderCoreApi.h>
#include "RenderGraphHandle.h"
#include <ZnRhi/RhiTypes.h>
#include <ZnRhi/RhiFwd.h>
#include <memory_resource>
#include <type_traits>
#include <utility>

namespace zen
{
	class RenderGraphRegistry;

	enum class RGPassType : uint8_t
	{
		Raster = 0, /// Execute前後でBeginRendering/EndRenderingがグラフによって発行される。
		Compute,
		Copy
	};

	/** パス実行体。ラムダ型を消去するための基底。 */
	class ZNRENDERCORE_API RenderGraphPassExecutor
	{
	public:
		virtual ~RenderGraphPassExecutor() = default;
		virtual void Execute(const RenderGraphRegistry& registry, rhi::CommandContext& commandContext) = 0;
	};

	template<typename PassData, typename ExecuteLambda>
	class TRenderGraphLambdaExecutor final : public RenderGraphPassExecutor
	{
	public:
		explicit TRenderGraphLambdaExecutor(ExecuteLambda&& execute)
			: _execute{ std::move(execute) }
		{
		}

		PassData& GetPassData() { return _passData; }

		void Execute(const RenderGraphRegistry& registry, rhi::CommandContext& commandContext) override
		{
			_execute(registry, std::as_const(_passData), commandContext);
		}

	private:
		PassData _passData{};
		ExecuteLambda _execute;
	};

	/**
	* パスの記録。Setupで宣言されたアクセスと、Compileで導出されたバリアを保持する。
	* インスタンスはRenderGraphのモノトニックアロケータ上に確保される(デストラクタは呼ばれない)。
	*/
	class ZNRENDERCORE_API RenderGraphPass final
	{
	public:
		struct TextureAccess final
		{
			RGTextureHandle handle{};
			rhi::PipelineAccess access{ rhi::PipelineAccess::Undefined };
			bool write{ false };
		};

		struct BufferAccess final
		{
			RGBufferHandle handle{};
			rhi::PipelineAccess access{ rhi::PipelineAccess::Undefined };
			bool write{ false };
		};

		struct ColorAttachment final
		{
			RGTextureHandle texture{};
			uint8_t mipLevel{ 0 };
			rhi::RenderTargetAction action{ rhi::RenderTargetAction::DontLoad_DontStore };
			LinearColor clearColor{};
		};

		struct DepthAttachment final
		{
			RGTextureHandle texture{};
			rhi::DepthStencilTargetAction action{ rhi::DepthStencilTargetAction::DontLoad_DontStore };
			float clearDepth{ 0.0f };
			uint8_t clearStencil{ 0 };
			bool readOnly{ false }; // 読み取り専用 DSV でバインド(バリアの DsvRead と整合させる)
		};

		RenderGraphPass(const char8_t* name, RGPassType type, bool asyncCompute, std::pmr::polymorphic_allocator<> allocator)
			: _name{ name }
			, _type{ type }
			, _asyncCompute{ asyncCompute }
			, _textureAccesses{ allocator }
			, _bufferAccesses{ allocator }
			, _compiledTextureBarriers{ allocator }
			, _splitBeginTextureBarriers{ allocator }
			, _splitEndTextureBarriers{ allocator }
		{
		}

		[[nodiscard]] const char8_t* GetName() const { return _name; }
		[[nodiscard]] RGPassType GetType() const { return _type; }
		[[nodiscard]] bool IsCulled() const { return _culled; }

	private:
		friend class RenderGraph;
		friend class RenderGraphBuilder;

		const char8_t* _name;
		RGPassType _type;
		/** trueなら専用のコンピュートキューで実行される(非同期コンピュート)。 */
		bool _asyncCompute{ false };
		bool _hasSideEffect{ false };
		bool _culled{ false };
		uint16_t _batchIndex{ 0xFFFF };

		// Setupで宣言されたアクセス。
		std::pmr::vector<TextureAccess> _textureAccesses;
		std::pmr::vector<BufferAccess> _bufferAccesses;

		// Rasterパスのアタッチメント。
		ColorAttachment _colorAttachments[rhi::MaxColorAttachments]{};
		uint32_t _numColorAttachments{ 0 };
		DepthAttachment _depthAttachment{};

		// Compileで導出されたバリア(物理ハンドル解決済み)。
		std::pmr::vector<rhi::TextureBarrier> _compiledTextureBarriers;
		rhi::GlobalBarrier _compiledGlobalBarrier{};
		bool _hasGlobalBarrier{ false };

		// Split Barrier。Beginはこのパスの実行後に、Endはこのパスのバリアの前に発行される。
		std::pmr::vector<rhi::TextureBarrier> _splitBeginTextureBarriers;
		std::pmr::vector<rhi::TextureBarrier> _splitEndTextureBarriers;

		RenderGraphPassExecutor* _executor{ nullptr };
	};
}
