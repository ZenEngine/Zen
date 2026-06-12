#pragma once
#include "RenderGraphHandle.h"
#include "RenderGraphPass.h"
#include "RenderGraphRegistry.h"
#include "RenderGraphPool.h"

#include <ZnRhi/RhiTypes.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnCore/AssertionMacros.h>
#include <memory_resource>
#include <type_traits>
#include <utility>

namespace zen
{
	/**
	* フレームごとに構築・破棄されるRenderGraph。
	*
	* 使い方:
	*   1. CreateTexture/ImportTextureで仮想リソースを宣言する。
	*   2. AddRasterPass/AddComputePassでパスとそのアクセスを宣言する。
	*   3. Compile()でカリング・物理リソース割り当て・バリア導出を行う。
	*   4. Execute(ctx)でコマンドを記録する(Submitは呼び出し側の責任)。
	*
	* 設計:
	* - ハンドルはバージョン付き(書き込みごとに新バージョン)。依存関係はバージョン単位で追跡される。
	* - 出力が消費されないパスは参照カウントでカリングされる(SideEffect宣言かインポートリソースへの
	*   書き込みがあるパスは残る)。
	* - バリアは宣言されたPipelineAccessから自動導出される。レイアウト遷移が必要なテクスチャだけ
	*   TextureBarrierになり、それ以外はパス単位でマージされたグローバルバリア1つに畳まれる。
	* - 同一バージョンへの複数の読み取りは全読み取りステージの和集合へ1回で遷移する。
	* - トランジェントリソースはRenderGraphResourcePoolから取得され、Execute後に返却される。
	*
	* @TODO: 非同期コンピュート(キュー割り当てとSyncPoint挿入)、Split Barrier、
	*        メモリエイリアシング(RHIのPlacedリソース対応後)。
	*/
	class RenderGraph final
	{
	public:
		RenderGraph(rhi::Device& device, RenderGraphResourcePool& pool);

		RenderGraph(const RenderGraph&) = delete;
		RenderGraph& operator=(const RenderGraph&) = delete;

		//------------------------------------------------------------------
		// リソース宣言
		//------------------------------------------------------------------

		/** グラフが寿命管理するトランジェントテクスチャを宣言する。 */
		[[nodiscard]] RGTextureHandle CreateTexture(const char* name, const rhi::TextureDesc& desc);

		/**
		* グラフ管理外のテクスチャ(バックバッファ等)をインポートする。
		* @param currentAccess 現在のアクセス状態。不明・内容破棄でよい場合はUndefined。
		* @param finalAccess   グラフ終了時に遷移させる状態(例: Present)。Undefinedなら遷移しない。
		*/
		[[nodiscard]] RGTextureHandle ImportTexture(const char* name, rhi::TextureHandle texture, const rhi::TextureDesc& desc,
			rhi::PipelineAccess currentAccess, rhi::PipelineAccess finalAccess);

		[[nodiscard]] RGBufferHandle CreateBuffer(const char* name, const rhi::BufferDesc& desc);
		[[nodiscard]] RGBufferHandle ImportBuffer(const char* name, rhi::BufferHandle buffer, const rhi::BufferDesc& desc,
			rhi::PipelineAccess currentAccess, rhi::PipelineAccess finalAccess);

		//------------------------------------------------------------------
		// パス追加
		//------------------------------------------------------------------

		template<typename PassData, typename SetupFn, typename ExecuteFn>
		const PassData& AddRasterPass(const char* name, SetupFn&& setup, ExecuteFn&& execute)
		{
			return AddPassInternal<PassData>(name, RGPassType::Raster, std::forward<SetupFn>(setup), std::forward<ExecuteFn>(execute));
		}

		template<typename PassData, typename SetupFn, typename ExecuteFn>
		const PassData& AddComputePass(const char* name, SetupFn&& setup, ExecuteFn&& execute)
		{
			return AddPassInternal<PassData>(name, RGPassType::Compute, std::forward<SetupFn>(setup), std::forward<ExecuteFn>(execute));
		}

		template<typename PassData, typename SetupFn, typename ExecuteFn>
		const PassData& AddCopyPass(const char* name, SetupFn&& setup, ExecuteFn&& execute)
		{
			return AddPassInternal<PassData>(name, RGPassType::Copy, std::forward<SetupFn>(setup), std::forward<ExecuteFn>(execute));
		}

		//------------------------------------------------------------------
		// コンパイル・実行
		//------------------------------------------------------------------

		/** カリング、物理リソース割り当て、バリア導出を行う。 */
		void Compile();

		/** コマンドを記録する。Submitとプールのエージング(EndFrame)は呼び出し側の責任。 */
		void Execute(rhi::CommandContext& commandContext);

	private:
		friend class RenderGraphBuilder;
		friend class RenderGraphRegistry;

		static constexpr uint16_t InvalidPassIndex{ 0xFFFF };

		/** リソースバージョン1つ分の依存情報。 */
		struct VersionInfo final
		{
			uint16_t producerPassIndex{ InvalidPassIndex };
			uint16_t readerCount{ 0 };
			/** このバージョンを読む全パスのアクセスの和集合。最初の読み取りで一括遷移する。 */
			rhi::PipelineAccess readUnion{ rhi::PipelineAccess::Undefined };
			bool readTransitionDone{ false };
		};

		struct TextureRecord final
		{
			const char* name{ nullptr };
			rhi::TextureDesc desc{};
			rhi::TextureHandle physical{};
			rhi::PipelineAccess currentAccess{ rhi::PipelineAccess::Undefined };
			rhi::PipelineAccess importedFinalAccess{ rhi::PipelineAccess::Undefined };
			bool imported{ false };
			bool acquiredFromPool{ false };
			uint16_t latestVersion{ 0 };
			std::pmr::vector<VersionInfo> versions;

			explicit TextureRecord(std::pmr::polymorphic_allocator<> allocator) : versions{ allocator } {}
		};

		struct BufferRecord final
		{
			const char* name{ nullptr };
			rhi::BufferDesc desc{};
			rhi::BufferHandle physical{};
			rhi::PipelineAccess currentAccess{ rhi::PipelineAccess::Undefined };
			rhi::PipelineAccess importedFinalAccess{ rhi::PipelineAccess::Undefined };
			bool imported{ false };
			bool acquiredFromPool{ false };
			uint16_t latestVersion{ 0 };
			std::pmr::vector<VersionInfo> versions;

			explicit BufferRecord(std::pmr::polymorphic_allocator<> allocator) : versions{ allocator } {}
		};

		template<typename PassData, typename SetupFn, typename ExecuteFn>
		const PassData& AddPassInternal(const char* name, RGPassType type, SetupFn&& setup, ExecuteFn&& execute);

		void CullPasses();
		void CompileBarriers();
		void ExecutePass(RenderGraphPass& pass, rhi::CommandContext& commandContext);
		void ReleaseTransients();

		/** 遷移をパスのバリアへ振り分ける。テクスチャでレイアウトが変わるならTextureBarrier、それ以外はグローバルへマージ。 */
		void AddTransition(RenderGraphPass& pass, rhi::TextureHandle physical, rhi::PipelineAccess before, rhi::PipelineAccess after);
		void AddGlobalTransition(RenderGraphPass& pass, rhi::PipelineAccess before, rhi::PipelineAccess after);

		rhi::Device& _device;
		RenderGraphResourcePool& _pool;

		std::pmr::monotonic_buffer_resource _memoryResource{ 1024 * 1024 }; // 1MB。足りなければ内部で拡張される。
		std::pmr::polymorphic_allocator<> _allocator{ &_memoryResource };

		std::pmr::vector<TextureRecord> _textures{ &_memoryResource };
		std::pmr::vector<BufferRecord> _buffers{ &_memoryResource };
		std::pmr::vector<RenderGraphPass*> _passes{ &_memoryResource };

		// インポートリソースをfinalAccessへ戻すための終端バリア。
		std::pmr::vector<rhi::TextureBarrier> _epilogueTextureBarriers{ &_memoryResource };
		rhi::GlobalBarrier _epilogueGlobalBarrier{};
		bool _hasEpilogueGlobalBarrier{ false };

		bool _compiled{ false };
	};

	/**
	* Setupラムダに渡されるビルダー。パスのリソースアクセスを宣言する。
	* Read/Writeは宣言したアクセスに対応するバリアの自動発行を保証する。
	*/
	class RenderGraphBuilder final
	{
	public:
		RenderGraphBuilder(RenderGraph& renderGraph, RenderGraphPass& pass, uint16_t passIndex)
			: _renderGraph{ renderGraph }
			, _pass{ pass }
			, _passIndex{ passIndex }
		{
		}

		RenderGraphBuilder(const RenderGraphBuilder&) = delete;
		RenderGraphBuilder& operator=(const RenderGraphBuilder&) = delete;

		/** 読み取りアクセスを宣言する。accessはSrvPixel/SrvCompute/CopySrc等のRead系であること。 */
		RGTextureHandle Read(RGTextureHandle handle, rhi::PipelineAccess access);
		RGBufferHandle Read(RGBufferHandle handle, rhi::PipelineAccess access);

		/** 書き込みアクセスを宣言する。新しいバージョンのハンドルを返す。 */
		[[nodiscard]] RGTextureHandle Write(RGTextureHandle handle, rhi::PipelineAccess access);
		[[nodiscard]] RGBufferHandle Write(RGBufferHandle handle, rhi::PipelineAccess access);

		/** カラーターゲットとして使用する(Rasterパス専用)。新しいバージョンのハンドルを返す。 */
		[[nodiscard]] RGTextureHandle UseColorTarget(RGTextureHandle handle, rhi::RenderTargetAction action,
			const LinearColor& clearColor = {}, uint8_t mipLevel = 0);

		/** デプスターゲットとして使用する(Rasterパス専用)。 */
		[[nodiscard]] RGTextureHandle UseDepthTarget(RGTextureHandle handle, rhi::DepthStencilTargetAction action,
			float clearDepth = 0.0f, bool readOnly = false);

		/** 出力が消費されなくてもパスをカリングさせない。 */
		void SideEffect() { _pass._hasSideEffect = true; }

	private:
		RenderGraph& _renderGraph;
		RenderGraphPass& _pass;
		uint16_t _passIndex;
	};

	template<typename PassData, typename SetupFn, typename ExecuteFn>
	inline const PassData& RenderGraph::AddPassInternal(const char* name, RGPassType type, SetupFn&& setup, ExecuteFn&& execute)
	{
		static_assert(std::is_invocable_v<SetupFn, RenderGraphBuilder&, PassData&>,
			"Setup must be callable as setup(RenderGraphBuilder&, PassData&)");
		static_assert(sizeof(ExecuteFn) < 2048, "Execute() lambda is capturing too much data.");
		// モノトニックアロケータ上に確保されデストラクタが呼ばれないため、自明に破棄可能であること。
		static_assert(std::is_trivially_destructible_v<PassData>, "PassData must be trivially destructible.");
		static_assert(std::is_trivially_destructible_v<ExecuteFn>, "Execute lambda captures must be trivially destructible.");

		ZEN_EXPECTS(!_compiled);

		auto* executor{ _allocator.new_object<TRenderGraphLambdaExecutor<PassData, ExecuteFn>>(std::forward<ExecuteFn>(execute)) };
		RenderGraphPass* pass{ _allocator.new_object<RenderGraphPass>(name, type, _allocator) };
		pass->_executor = executor;

		const uint16_t passIndex{ static_cast<uint16_t>(_passes.size()) };
		_passes.push_back(pass);

		RenderGraphBuilder builder{ *this, *pass, passIndex };
		setup(builder, executor->GetPassData());

		return executor->GetPassData();
	}
}
