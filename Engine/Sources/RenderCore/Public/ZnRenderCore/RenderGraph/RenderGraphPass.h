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
		/**
		* テクスチャアクセス 1 件(ビュー単位)。range はビューの解決済みサブリソース範囲のコピー
		* (compile がビュー表を引かずに済む)。versionWatermark は宣言時点のバージョン数で、
		* 「このアクセスが束縛したバージョン集合」(= watermark 以前で range を最新被覆する版)を
		* カリング時に決定論的に再計算するために使う。write の場合、生成した新バージョンの index は
		* versionWatermark 自身になる。
		*/
		struct TextureAccess final
		{
			uint16_t textureIndex{ 0xFFFF };
			uint16_t viewIndex{ 0xFFFF };
			rhi::PipelineAccess access{ rhi::PipelineAccess::Undefined };
			bool write{ false };
			uint16_t baseMip{ 0 };
			uint16_t mipCount{ 0 };
			uint16_t baseSlice{ 0 };
			uint16_t sliceCount{ 0 };
			uint16_t versionWatermark{ 0 };
			// write のみ有効。true=旧内容を読まない全上書き(Write)、false=RMW(ReadWrite)。カリング精度用。
			bool overwrite{ false };
		};

		struct BufferAccess final
		{
			uint16_t bufferIndex{ 0xFFFF };
			rhi::PipelineAccess access{ rhi::PipelineAccess::Undefined };
			bool write{ false };
			/** read: 束縛したバージョン。write: 生成した新バージョン(RMW 保護は version-1)。 */
			uint16_t version{ 0 };
			bool overwrite{ false }; // write のみ有効(true=全上書き Write / false=RMW ReadWrite)
		};

		struct ColorAttachment final
		{
			uint16_t viewIndex{ 0xFFFF }; // RTV ビュー(mip/slice はビューが持つ)
			rhi::RenderTargetAction action{ rhi::RenderTargetAction::DontLoad_DontStore };
			LinearColor clearColor{};
		};

		struct DepthAttachment final
		{
			uint16_t viewIndex{ 0xFFFF }; // DSV ビュー
			rhi::DepthStencilTargetAction action{ rhi::DepthStencilTargetAction::DontLoad_DontStore };
			float clearDepth{ 0.0f };
			uint8_t clearStencil{ 0 };
			bool readOnly{ false }; // 読み取り専用 DSV でバインド(バリアの DsvRead と整合させる)

			[[nodiscard]] bool IsValid() const noexcept { return viewIndex != 0xFFFF; }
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
		friend class RasterPassBuilder; // UseColorTarget/UseDepthTarget が _colorAttachments 等を書く

		const char8_t* _name;
		RGPassType _type;
		/** trueなら専用のコンピュートキューで実行される(非同期コンピュート)。 */
		bool _asyncCompute{ false };
		bool _hasSideEffect{ false };
		bool _culled{ false };
		uint16_t _batchIndex{ 0xFFFF };
		/** バッチ内の位置(Batch::passIndices の index)。待ち点(WaitPoint::passOffset)の単位。 */
		uint16_t _batchOffset{ 0xFFFF };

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
