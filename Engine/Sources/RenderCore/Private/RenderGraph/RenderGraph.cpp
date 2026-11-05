#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPass.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnCore/Console/Console.h>
#include <ZnCore/Tasks/TaskSystem.h>
#include <ZnRenderCore/RenderGraph/RenderGraphProfiler.h>
#include <ZnRenderCore/RenderPhaseStats.h>
#include <ZnRenderCore/PassConstantsCapture.h>
#include <ZnRhi/Rhi.h>
#include <ZnRhi/RhiGpuProfiling.h>
#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Profiling/Profiler.h>
#include <ZnCore/Strings/String.h>
#include <algorithm>
#include <cstring>
#include <atomic>
#include <ZnCore/Containers/Span.h>

namespace zen
{
	ZEN_DEFINE_LOG_CATEGORY_STATIC(LogRenderGraph, Info, All);

	namespace
	{
		/**
		* 「watermark 以前のバージョン列から、範囲内の各サブリソースを最新被覆するバージョン」を列挙する。
		* fn(versionIndex, mip, slice) をサブリソースごとに呼ぶ。バージョン0 は全サブリソースを被覆する
		* (レコード生成時に全範囲で登録される)ため、必ずヒットする。
		*
		* 読み取りのバージョン束縛・カリングの参照取り消し・読み取り遷移の目標算出がすべてこの単一実装を
		* 共有する(増分と取り消しの集合が必ず一致する=カリングの参照カウントが破綻しない)。
		*/
		template<typename VersionVector, typename Fn>
		void ForEachCoveringSubresource(const VersionVector& versions,
			uint16_t baseMip, uint16_t mipCount, uint16_t baseSlice, uint16_t sliceCount,
			uint16_t watermark, Fn&& fn)
		{
			for (uint16_t slice{ baseSlice }; slice < baseSlice + sliceCount; ++slice)
			{
				for (uint16_t mip{ baseMip }; mip < baseMip + mipCount; ++mip)
				{
					uint16_t covering{ 0 };
					for (uint16_t v{ watermark }; v-- > 0;)
					{
						const auto& info{ versions[v] };
						if (mip >= info.baseMip && mip < info.baseMip + info.mipCount
							&& slice >= info.baseSlice && slice < info.baseSlice + info.sliceCount)
						{
							covering = v;
							break;
						}
					}
					fn(covering, mip, slice);
				}
			}
		}

		/** 範囲内のサブリソースを最新被覆するバージョン集合(重複なし)を列挙する。 */
		template<typename VersionVector, typename Fn>
		void ForEachBoundVersion(const VersionVector& versions,
			uint16_t baseMip, uint16_t mipCount, uint16_t baseSlice, uint16_t sliceCount,
			uint16_t watermark, std::pmr::polymorphic_allocator<> allocator, Fn&& fn)
		{
			std::pmr::vector<uint16_t> bound{ allocator };
			ForEachCoveringSubresource(versions, baseMip, mipCount, baseSlice, sliceCount, watermark,
				[&](uint16_t version, uint16_t /*mip*/, uint16_t /*slice*/)
				{
					if (std::find(bound.begin(), bound.end(), version) == bound.end())
					{
						bound.push_back(version);
					}
				});
			for (const uint16_t version : bound)
			{
				fn(version);
			}
		}

		[[nodiscard]] constexpr bool RangesOverlap(
			uint16_t aBase, uint16_t aCount, uint16_t bBase, uint16_t bCount) noexcept
		{
			return aBase < bBase + bCount && bBase < aBase + aCount;
		}

		// size_t → uint16_t の縮小。ハンドル/バージョン/ビュー/バッチindex は設計上 uint16。
		// 0xFFFF は InvalidIndex(=IsValid() の番兵)なので有効 index の上限は 0xFFFE。値が 0xFFFF に達すると
		// 「valid だが IsValid()=false」の破綻や silent wrap を招くため、縮小前に必ず検査する
		// (構造上の上限なので validation ではなく assert)。
		[[nodiscard]] uint16_t ToIndex16(size_t value)
		{
			ZEN_ASSERT(value < 0xFFFFu);
			return static_cast<uint16_t>(value);
		}

		/** outer 範囲が inner 範囲を完全に含むか(write が旧バージョンを完全上書きするかの判定)。 */
		[[nodiscard]] constexpr bool RangeCovers(
			uint16_t outerBase, uint16_t outerCount, uint16_t innerBase, uint16_t innerCount) noexcept
		{
			return outerBase <= innerBase && innerBase + innerCount <= outerBase + outerCount;
		}
	}

	//----------------------------------------------------------------------
	// RenderGraphRegistry
	//----------------------------------------------------------------------

	rhi::TextureHandle RenderGraphRegistry::GetTexture(RGTextureHandle handle) const
	{
		ZEN_EXPECTS(handle.index < _renderGraph._textures.size());
		const rhi::TextureHandle physical{ _renderGraph._textures[handle.index].physical };
		ZEN_ASSERT(physical.IsValid()); // Devirtualize前(Execute外)のアクセス、またはカリングされたリソース。
		return physical;
	}

	rhi::BufferHandle RenderGraphRegistry::ResolveBuffer(uint16_t bufferIndex, [[maybe_unused]] uint32_t graphGeneration) const
	{
		ZEN_EXPECTS(bufferIndex < _renderGraph._buffers.size());
		// 別フレーム/別グラフのトークンを別グラフで解決していないか(宣言と実使用のグラフ一致)。
		ZEN_ASSERT(graphGeneration == _renderGraph._generation);
		const rhi::BufferHandle physical{ _renderGraph._buffers[bufferIndex].physical };
		ZEN_ASSERT(physical.IsValid());
		return physical;
	}

	rhi::BufferHandle RenderGraphRegistry::GetBuffer(RGBufferReadAccess token) const
	{
		return ResolveBuffer(token.bufferIndex, token.graphGeneration);
	}

	rhi::BufferHandle RenderGraphRegistry::GetBuffer(RGBufferWriteAccess token) const
	{
		return ResolveBuffer(token.bufferIndex, token.graphGeneration);
	}

	uint32_t RenderGraphRegistry::GetSrvIndex(RGBufferReadAccess token) const
	{
		// 宣言した access が SRV クラスであること(CopySrc/IndexRead 等を SRV 解決するズレ検出)。
		[[maybe_unused]] constexpr rhi::PipelineAccess srvMask{ rhi::PipelineAccess::SrvCompute
			| rhi::PipelineAccess::SrvPixel | rhi::PipelineAccess::SrvNonPixel }; // ZEN_ASSERT 専用(Retail では未参照)
		ZEN_ASSERT((token.access & srvMask) != rhi::PipelineAccess::Undefined);
		return _renderGraph._device.GetSrvIndex(ResolveBuffer(token.bufferIndex, token.graphGeneration));
	}

	uint32_t RenderGraphRegistry::GetUavIndex(RGBufferWriteAccess token) const
	{
		[[maybe_unused]] constexpr rhi::PipelineAccess uavMask{ rhi::PipelineAccess::UavCompute | rhi::PipelineAccess::UavGraphics }; // ZEN_ASSERT 専用(Retail では未参照)
		ZEN_ASSERT((token.access & uavMask) != rhi::PipelineAccess::Undefined);
		return _renderGraph._device.GetUavIndex(ResolveBuffer(token.bufferIndex, token.graphGeneration));
	}

	const rhi::TextureDesc& RenderGraphRegistry::GetTextureDesc(RGTextureHandle handle) const
	{
		ZEN_EXPECTS(handle.index < _renderGraph._textures.size());
		return _renderGraph._textures[handle.index].desc;
	}

	uint32_t RenderGraphRegistry::GetSrvIndex(RGTextureSRV view) const
	{
		ZEN_EXPECTS(view.index < _renderGraph._textureViews.size());
		const RenderGraph::TextureViewRecord& record{ _renderGraph._textureViews[view.index] };
		ZEN_EXPECTS(record.type == RenderGraph::RGViewType::Srv);
		const rhi::TextureHandle physical{ _renderGraph._textures[record.textureIndex].physical };
		ZEN_ASSERT(physical.IsValid());

		rhi::TextureViewDesc viewDesc{};
		viewDesc.colorSpace = record.colorSpace;
		viewDesc.dimension = record.dimension;
		viewDesc.baseMip = static_cast<uint8_t>(record.baseMip);
		viewDesc.mipCount = static_cast<uint8_t>(record.mipCount);
		viewDesc.firstSlice = record.baseSlice;
		viewDesc.sliceCount = record.sliceCount;
		// グラフの slice ドメイン全域は既定(0 = 残り全部)へ翻訳する(3D はドメイン 1 だが実体は W 全域)。
		if (record.baseSlice == 0 && record.sliceCount == _renderGraph._textures[record.textureIndex].SliceCount())
		{
			viewDesc.sliceCount = 0;
		}
		// 既定ビューとの一致はデバイス側が正規化して判定する(重複ディスクリプタは作られない)。
		return _renderGraph._device.GetSrvIndex(physical, viewDesc);
	}

	uint32_t RenderGraphRegistry::GetUavIndex(RGTextureUAV view) const
	{
		ZEN_EXPECTS(view.index < _renderGraph._textureViews.size());
		const RenderGraph::TextureViewRecord& record{ _renderGraph._textureViews[view.index] };
		ZEN_EXPECTS(record.type == RenderGraph::RGViewType::Uav);
		const rhi::TextureHandle physical{ _renderGraph._textures[record.textureIndex].physical };
		ZEN_ASSERT(physical.IsValid());

		rhi::TextureViewDesc viewDesc{};
		viewDesc.dimension = record.dimension;
		viewDesc.baseMip = static_cast<uint8_t>(record.baseMip);
		viewDesc.mipCount = static_cast<uint8_t>(record.mipCount);
		viewDesc.firstSlice = record.baseSlice;
		viewDesc.sliceCount = record.sliceCount;
		// グラフの slice ドメイン全域は既定(0 = 残り全部)へ翻訳する(3D はドメイン 1 だが実体は W 全域)。
		if (record.baseSlice == 0 && record.sliceCount == _renderGraph._textures[record.textureIndex].SliceCount())
		{
			viewDesc.sliceCount = 0;
		}
		return _renderGraph._device.GetUavIndex(physical, viewDesc);
	}

	//----------------------------------------------------------------------
	// RenderGraphBuilder
	//----------------------------------------------------------------------

	// version-less 意味論: ハンドルは**リソースの同一性のみ**を表す。アクセスはビュー(サブリソース範囲)
	// 単位で宣言され、宣言時点のバージョン列に対して「範囲を最新被覆するバージョン集合」へ束縛される
	// (watermark = 宣言時点のバージョン数。カリング時に同じ集合を決定論的に再計算できる)。

	rhi::PipelineAccess RenderGraphBuilder::DefaultSrvAccess() const noexcept
	{
		switch (_pass._type)
		{
		case RGPassType::Raster: return rhi::PipelineAccess::SrvPixel;
		case RGPassType::Copy: return rhi::PipelineAccess::CopySrc;
		case RGPassType::Compute:
		default: return rhi::PipelineAccess::SrvCompute;
		}
	}

	rhi::PipelineAccess RenderGraphBuilder::DefaultUavAccess() const noexcept
	{
		return _pass._type == RGPassType::Raster ? rhi::PipelineAccess::UavGraphics : rhi::PipelineAccess::UavCompute;
	}

	void RenderGraphBuilder::DeclareTextureAccess(uint16_t viewIndex, rhi::PipelineAccess access, bool write,
		bool overwrite)
	{
		ValidateAccess(access);
		ZEN_EXPECTS(viewIndex < _renderGraph._textureViews.size());
		const RenderGraph::TextureViewRecord& view{ _renderGraph._textureViews[viewIndex] };
		RenderGraph::TextureRecord& record{ _renderGraph._textures[view.textureIndex] };

		const uint16_t watermark{ ToIndex16(record.versions.size()) };

		// 束縛バージョン集合の参照カウント(read: 消費 / write: RMW 保護=部分上書きの下地を守る)。
		// Overwrite かつ書き込みが旧バージョンを完全被覆する場合は依存を張らない(旧生産者をカリング可能に)。
		ForEachBoundVersion(record.versions, view.baseMip, view.mipCount, view.baseSlice, view.sliceCount,
			watermark, _renderGraph._allocator,
			[&](uint16_t version)
			{
				const RenderGraph::VersionInfo& v{ record.versions[version] };
				const bool dropDependency{ write && overwrite
					&& RangeCovers(view.baseMip, view.mipCount, v.baseMip, v.mipCount)
					&& RangeCovers(view.baseSlice, view.sliceCount, v.baseSlice, v.sliceCount) };
				if (!dropDependency)
				{
					++record.versions[version].readerCount;
				}
				if (!write)
				{
					record.versions[version].readUnion |= access;
				}
			});

		if (write)
		{
			RenderGraph::VersionInfo newVersion{};
			newVersion.producerPassIndex = _passIndex;
			newVersion.baseMip = view.baseMip;
			newVersion.mipCount = view.mipCount;
			newVersion.baseSlice = view.baseSlice;
			newVersion.sliceCount = view.sliceCount;
			record.versions.push_back(newVersion);

			// インポートリソースへの書き込みは外部から観測されるため、サイドエフェクト扱い。
			if (record.imported)
			{
				_pass._hasSideEffect = true;
			}
		}

		_pass._textureAccesses.push_back(RenderGraphPass::TextureAccess
			{
				.textureIndex = view.textureIndex,
				.viewIndex = viewIndex,
				.access = access,
				.write = write,
				.baseMip = view.baseMip,
				.mipCount = view.mipCount,
				.baseSlice = view.baseSlice,
				.sliceCount = view.sliceCount,
				.versionWatermark = watermark,
				.overwrite = overwrite,
			});
	}

	RGTextureSRV RenderGraphBuilder::Read(RGTextureSRV srv)
	{
		return Read(srv, DefaultSrvAccess());
	}

	RGTextureSRV RenderGraphBuilder::Read(RGTextureSRV srv, rhi::PipelineAccess access)
	{
		DeclareTextureAccess(srv.index, access, false);
		return srv;
	}

	RGBufferReadAccess RenderGraphBuilder::Read(RGBufferHandle handle, rhi::PipelineAccess access)
	{
		ValidateAccess(access);
		// 無効/範囲外ハンドルはここで即死させる(黙って通すとゴミの BufferRecord を読む未定義動作になり、
		// 無関係なパス構成の変化で症状が出入りする迷宮バグ化する)。
		ZEN_EXPECTS(handle.index < _renderGraph._buffers.size());
		auto& record{ _renderGraph._buffers[handle.index] };
		const uint16_t version{ ToIndex16(record.versions.size() - 1) }; // 常に最新へ束縛

		RenderGraph::VersionInfo& info{ record.versions[version] };
		++info.readerCount;
		info.readUnion |= access;

		_pass._bufferAccesses.push_back({ .bufferIndex = handle.index, .access = access, .write = false, .version = version });
		return RGBufferReadAccess{ .bufferIndex = handle.index, .access = access, .graphGeneration = _renderGraph._generation };
	}

	RGTextureSRV RenderGraphBuilder::Write(RGTextureSRV srv, rhi::PipelineAccess access)
	{
		// 非シェーダ書き込み(CopyDst 等)。ビューは追跡範囲の指定にだけ使う(記述子は参照されない)。
		DeclareTextureAccess(srv.index, access, true, /*overwrite*/ true);
		return srv;
	}

	RGTextureSRV RenderGraphBuilder::ReadWrite(RGTextureSRV srv, rhi::PipelineAccess access)
	{
		// 非シェーダ RMW(CopySrc readback 等)。overwrite=false で生産者依存を保ち、新しい版を切る。
		DeclareTextureAccess(srv.index, access, true, /*overwrite*/ false);
		return srv;
	}

	RGTextureUAV RenderGraphBuilder::Write(RGTextureUAV uav)
	{
		return Write(uav, DefaultUavAccess());
	}

	RGTextureUAV RenderGraphBuilder::Write(RGTextureUAV uav, rhi::PipelineAccess access)
	{
		DeclareTextureAccess(uav.index, access, true, /*overwrite*/ true);
		return uav;
	}

	RGTextureUAV RenderGraphBuilder::ReadWrite(RGTextureUAV uav)
	{
		return ReadWrite(uav, DefaultUavAccess());
	}

	RGTextureUAV RenderGraphBuilder::ReadWrite(RGTextureUAV uav, rhi::PipelineAccess access)
	{
		DeclareTextureAccess(uav.index, access, true, /*overwrite*/ false);
		return uav;
	}

	RGBufferWriteAccess RenderGraphBuilder::Write(RGBufferHandle handle, rhi::PipelineAccess access)
	{
		return WriteBufferInternal(handle, access, /*overwrite*/ true);
	}

	RGBufferWriteAccess RenderGraphBuilder::ReadWrite(RGBufferHandle handle, rhi::PipelineAccess access)
	{
		return WriteBufferInternal(handle, access, /*overwrite*/ false);
	}

	RGBufferWriteAccess RenderGraphBuilder::WriteBufferInternal(RGBufferHandle handle, rhi::PipelineAccess access, bool overwrite)
	{
		ValidateAccess(access);
		ZEN_EXPECTS(handle.index < _renderGraph._buffers.size()); // Read と同じ無効ハンドル防波堤
		auto& record{ _renderGraph._buffers[handle.index] };

		// Read-Modify-Write: 直前バージョンの生産者をカリングから保護する。バッファはサブリソースを持たない
		// (=書き込みは常に全体被覆)ので、全上書き(overwrite)なら旧生産者への依存を張らない。
		if (!overwrite)
		{
			++record.versions.back().readerCount;
		}

		const uint16_t newVersion{ ToIndex16(record.versions.size()) };
		RenderGraph::VersionInfo info{};
		info.producerPassIndex = _passIndex;
		record.versions.push_back(info);

		if (record.imported)
		{
			_pass._hasSideEffect = true;
		}

		_pass._bufferAccesses.push_back({ .bufferIndex = handle.index, .access = access, .write = true,
			.version = newVersion, .overwrite = overwrite });
		return RGBufferWriteAccess{ .bufferIndex = handle.index, .access = access, .graphGeneration = _renderGraph._generation };
	}

	RGTextureHandle RasterPassBuilder::UseColorTarget(RGTextureRTV rtv, rhi::RenderTargetAction action, const LinearColor& clearColor)
	{
		ZEN_EXPECTS(_pass._type == RGPassType::Raster);
		ZEN_EXPECTS(_pass._numColorAttachments < rhi::MaxColorAttachments);
		ZEN_EXPECTS(rtv.index < _renderGraph._textureViews.size());
		ZEN_EXPECTS(_renderGraph._textureViews[rtv.index].type == RenderGraph::RGViewType::Rtv);

		// Load_* は旧内容に依存(RMW)。Clear_* / DontLoad は旧内容を読まない(全上書き)。
		const bool overwrite{ action != rhi::RenderTargetAction::Load_Store
			&& action != rhi::RenderTargetAction::Load_DontStore
			&& action != rhi::RenderTargetAction::Load_Resolve };
		DeclareTextureAccess(rtv.index, rhi::PipelineAccess::Rtv, true, overwrite);
		_pass._colorAttachments[_pass._numColorAttachments++] = RenderGraphPass::ColorAttachment
		{
			.viewIndex = rtv.index,
			.action = action,
			.clearColor = clearColor
		};
		return RGTextureHandle{ .index = _renderGraph._textureViews[rtv.index].textureIndex };
	}

	RGTextureHandle RasterPassBuilder::UseDepthTarget(RGTextureDSV dsv, rhi::DepthStencilTargetAction action, float clearDepth, bool readOnly)
	{
		ZEN_EXPECTS(_pass._type == RGPassType::Raster);
		ZEN_EXPECTS(!_pass._depthAttachment.IsValid());
		ZEN_EXPECTS(dsv.index < _renderGraph._textureViews.size());
		ZEN_EXPECTS(_renderGraph._textureViews[dsv.index].type == RenderGraph::RGViewType::Dsv);

		// 読み取り専用はクリア(=書き込み)と両立しない(実行側 CommandContext でも検査される)。
		ZEN_EXPECTS(!readOnly || (action != rhi::DepthStencilTargetAction::Clear_Store
			&& action != rhi::DepthStencilTargetAction::Clear_DontStore));

		// Load_* は旧深度に依存(RMW)。Clear_* / DontLoad は旧深度を読まない(全上書き)。readOnly は read。
		const bool overwrite{ action != rhi::DepthStencilTargetAction::Load_Store
			&& action != rhi::DepthStencilTargetAction::Load_DontStore };
		DeclareTextureAccess(dsv.index,
			readOnly ? rhi::PipelineAccess::DsvRead : rhi::PipelineAccess::DsvWrite, !readOnly, overwrite);

		_pass._depthAttachment = RenderGraphPass::DepthAttachment
		{
			.viewIndex = dsv.index,
			.action = action,
			.clearDepth = clearDepth,
			.readOnly = readOnly
		};
		return RGTextureHandle{ .index = _renderGraph._textureViews[dsv.index].textureIndex };
	}

	//----------------------------------------------------------------------
	// RenderGraph: リソース・ビュー宣言
	//----------------------------------------------------------------------

	namespace
	{
		// バッチ単位の並列コマンド記録(TaskSystem が配線されている場合のみ効く)。切り分け用に off 可。
		CVarBool GCVarParallelRecording{ u8"r.ParallelRecording", true,
			u8"RenderGraph のコマンド記録をバッチ単位で並列化: 0=Off(逐次) 1=On" };
		// キュー間の待ちの位置(Docs/Design/RenderGraphQueueWaitPoints.md)。同一ビルドで交互 A/B するための切り替え。
		CVarInt GCVarWaitAtDependency{ u8"r.RenderGraph.WaitAtDependency", 1,
			u8"RenderGraph のキュー間 GPU 待ちの位置: 0=バッチ先頭で全部待つ(従来) 1=依存する最初のパスの直前(提出を待ち点で分ける)" };
		// 切り分け用(既定 0)。一時テクスチャを最後の使用パスで解放せず、グラフの実行後(ReleaseTransients)まで持つ = グラフ内のエイリアスを切る。
		// 2 は加えて、最初の使用が読み取りの一時テクスチャ(未書き込みの内容を読む宣言)を**毎フレーム**ログに出す。撮影の決定性の切り分け
		// (MeshletCookQuality.md §78.5)。既定(0/1)でもテクスチャ名ごとに 1 回は警告する(エイリアス後の DISCARD でゴミを読む宣言バグ)。
		CVarInt GCVarRenderGraphNoAliasing{ u8"r.RenderGraph.Debug.NoAliasing", 0,
			u8"切り分け用: 0=最後の使用で一時テクスチャのメモリを解放(既定。後のパスがエイリアスする) 1=グラフの終わりまで解放しない(エイリアスなし) "
			u8"2=1 + 最初の使用が読み取りの一時テクスチャを毎フレームログに出す(0/1 でも名前ごとに 1 回は警告)" };
	}

	RenderGraph::RenderGraph(rhi::Device& device, RenderGraphResourcePool& pool, RenderGraphProfiler* profiler,
		TaskSystem* taskSystem)
		: _device{ device }
		, _pool{ pool }
		, _profiler{ profiler }
		, _taskSystem{ taskSystem }
	{
		// グラフ構築ごとに一意な世代を採番する(0 は無効トークン用に予約=1 から始める)。
		// RGBufferRead/WriteAccess トークンに焼き込み、別フレーム/別グラフのトークンを別グラフで解決したら assert で弾く。
		static std::atomic<uint32_t> s_generationCounter{ 1 };
		_generation = s_generationCounter.fetch_add(1, std::memory_order_relaxed);
	}

	RenderGraph::~RenderGraph()
	{
		// Compile のみ行う経路(テスト/可視化/フレーム中断)でもプールを占有し続けない。
		// ReleaseTransients は冪等なので、正常に Execute 済みのグラフでも安全に呼べる。
		ReleaseTransients();
	}

	namespace
	{
		/** バージョン0(初期状態)を全サブリソース範囲で登録する。 */
		template<typename Record>
		void PushInitialVersion(Record& record)
		{
			typename std::remove_reference_t<decltype(record.versions)>::value_type initial{};
			initial.baseMip = 0;
			initial.mipCount = record.desc.numMipLevels;
			initial.baseSlice = 0;
			initial.sliceCount = record.SliceCount();
			record.versions.push_back(initial);
		}
	}

	RGTextureHandle RenderGraph::CreateTexture(const char8_t* name, const rhi::TextureDesc& desc)
	{
		ZEN_EXPECTS(IsBuilding());
		const uint16_t index{ ToIndex16(_textures.size()) };
		TextureRecord& record{ _textures.emplace_back(_allocator) };
		record.name = name;
		record.desc = desc;
		PushInitialVersion(record);
		record.subAccess.resize(static_cast<size_t>(desc.numMipLevels) * record.SliceCount(), rhi::PipelineAccess::Undefined);
		return RGTextureHandle{ .index = index };
	}

	RGTextureHandle RenderGraph::ImportTexture(const char8_t* name, rhi::TextureHandle texture, const rhi::TextureDesc& desc,
		rhi::PipelineAccess currentAccess, rhi::PipelineAccess finalAccess)
	{
		ZEN_EXPECTS(IsBuilding());
		ZEN_EXPECTS(texture.IsValid());
		const uint16_t index{ ToIndex16(_textures.size()) };
		TextureRecord& record{ _textures.emplace_back(_allocator) };
		record.name = name;
		record.desc = desc;
		record.physical = texture;
		record.importedFinalAccess = finalAccess;
		record.imported = true;
		PushInitialVersion(record);
		record.subAccess.resize(static_cast<size_t>(desc.numMipLevels) * record.SliceCount(), currentAccess);
		return RGTextureHandle{ .index = index };
	}

	RGBufferHandle RenderGraph::CreateBuffer(const char8_t* name, const rhi::BufferDesc& desc)
	{
		ZEN_EXPECTS(IsBuilding());
		const uint16_t index{ ToIndex16(_buffers.size()) };
		BufferRecord& record{ _buffers.emplace_back(_allocator) };
		record.name = name;
		record.desc = desc;
		record.versions.emplace_back();
		return RGBufferHandle{ .index = index };
	}

	RGBufferHandle RenderGraph::ImportBuffer(const char8_t* name, rhi::BufferHandle buffer, const rhi::BufferDesc& desc,
		rhi::PipelineAccess currentAccess, rhi::PipelineAccess finalAccess)
	{
		ZEN_EXPECTS(IsBuilding());
		ZEN_EXPECTS(buffer.IsValid());
		const uint16_t index{ ToIndex16(_buffers.size()) };
		BufferRecord& record{ _buffers.emplace_back(_allocator) };
		record.name = name;
		record.desc = desc;
		record.physical = buffer;
		record.state.currentAccess = currentAccess;
		record.importedFinalAccess = finalAccess;
		record.imported = true;
		record.versions.emplace_back();
		return RGBufferHandle{ .index = index };
	}

	void RenderGraph::AddValidationError(const char8_t* message, const char8_t* resourceName)
	{
		++_validationErrors;
		ZEN_LOG(LogRenderGraph, Error, u8"RenderGraph validation: {Message} (resource: {Name})",
			message, resourceName ? resourceName : u8"<unknown>");
	}

	uint16_t RenderGraph::CreateTextureViewInternal(RGTextureHandle texture, RGViewType type,
		const RGTextureSubresourceRange& range, rhi::TextureViewColorSpace colorSpace,
		rhi::TextureViewDimension dimension)
	{
		ZEN_EXPECTS(IsBuilding());
		ZEN_EXPECTS(texture.index < _textures.size());
		const TextureRecord& record{ _textures[texture.index] };
		const uint16_t numMips{ record.desc.numMipLevels };
		const uint16_t numSlices{ record.SliceCount() };

		// 範囲の解決(count 0 = base から残り全部)+ 検証。エラーはログ+クランプで継続する
		// (テストが ValidationErrorCount で検査できるよう、ここではアサートしない)。
		uint16_t baseMip{ range.baseMip };
		uint16_t baseSlice{ range.baseSlice };
		if (baseMip >= numMips)
		{
			AddValidationError(u8"ビューの baseMip がテクスチャの mip 数を超えている", record.name);
			baseMip = static_cast<uint16_t>(numMips - 1);
		}
		if (baseSlice >= numSlices)
		{
			AddValidationError(u8"ビューの baseSlice がテクスチャの slice 数を超えている", record.name);
			baseSlice = static_cast<uint16_t>(numSlices - 1);
		}
		uint16_t mipCount{ range.mipCount != 0 ? range.mipCount : static_cast<uint16_t>(numMips - baseMip) };
		uint16_t sliceCount{ range.sliceCount != 0 ? range.sliceCount : static_cast<uint16_t>(numSlices - baseSlice) };
		if (baseMip + mipCount > numMips)
		{
			AddValidationError(u8"ビューの mip 範囲がテクスチャの mip 数を超えている", record.name);
			mipCount = static_cast<uint16_t>(numMips - baseMip);
		}
		if (baseSlice + sliceCount > numSlices)
		{
			AddValidationError(u8"ビューの slice 範囲がテクスチャの slice 数を超えている", record.name);
			sliceCount = static_cast<uint16_t>(numSlices - baseSlice);
		}

		// 種別ごとの制約。UAV/RTV/DSV は単一 mip(D3D12 の MipSlice)。
		if (type != RGViewType::Srv && mipCount != 1)
		{
			AddValidationError(u8"UAV/RTV/DSV は単一 mip のビューであること", record.name);
			mipCount = 1;
		}
		// 用途フラグの整合。
		const rhi::TextureUsage usage{ record.desc.usage };
		const auto hasUsage = [usage](rhi::TextureUsage flag)
		{
			return EnumContainsFlags(usage, flag);
		};
		if ((type == RGViewType::Srv && !hasUsage(rhi::TextureUsage::ShaderResource))
			|| (type == RGViewType::Uav && !hasUsage(rhi::TextureUsage::UnorderedAccess))
			|| (type == RGViewType::Rtv && !hasUsage(rhi::TextureUsage::RenderTarget))
			|| (type == RGViewType::Dsv && !hasUsage(rhi::TextureUsage::DepthStencil)))
		{
			AddValidationError(u8"ビュー種別がテクスチャの usage と一致しない", record.name);
		}
		// 色空間上書きは SRV のみ(RTV は desc.srgb、UAV/DSV は常に線形)。
		if (type != RGViewType::Srv && colorSpace != rhi::TextureViewColorSpace::Default)
		{
			AddValidationError(u8"色空間の上書きは SRV ビューのみ対応", record.name);
			colorSpace = rhi::TextureViewColorSpace::Default;
		}

		const uint16_t viewIndex{ ToIndex16(_textureViews.size()) };
		_textureViews.push_back(TextureViewRecord
			{
				.textureIndex = texture.index,
				.type = type,
				.colorSpace = colorSpace,
				.dimension = dimension,
				.baseMip = baseMip,
				.mipCount = mipCount,
				.baseSlice = baseSlice,
				.sliceCount = sliceCount,
			});
		return viewIndex;
	}

	RGTextureSRV RenderGraph::CreateSRV(RGTextureHandle texture, const RGTextureSubresourceRange& range,
		rhi::TextureViewColorSpace colorSpace, rhi::TextureViewDimension dimension)
	{
		return RGTextureSRV{ .index = CreateTextureViewInternal(texture, RGViewType::Srv, range, colorSpace, dimension) };
	}

	RGTextureUAV RenderGraph::CreateUAV(RGTextureHandle texture, const RGTextureSubresourceRange& range,
		rhi::TextureViewDimension dimension)
	{
		return RGTextureUAV{ .index = CreateTextureViewInternal(texture, RGViewType::Uav, range,
			rhi::TextureViewColorSpace::Default, dimension) };
	}

	RGTextureRTV RenderGraph::CreateRTV(RGTextureHandle texture, const RGTextureSubresourceRange& range)
	{
		return RGTextureRTV{ .index = CreateTextureViewInternal(texture, RGViewType::Rtv, range,
			rhi::TextureViewColorSpace::Default, rhi::TextureViewDimension::Default) };
	}

	RGTextureDSV RenderGraph::CreateDSV(RGTextureHandle texture, const RGTextureSubresourceRange& range)
	{
		return RGTextureDSV{ .index = CreateTextureViewInternal(texture, RGViewType::Dsv, range,
			rhi::TextureViewColorSpace::Default, rhi::TextureViewDimension::Default) };
	}

	void RenderGraph::ValidatePassAccesses(const RenderGraphPass& pass)
	{
		// 同一パス内のサブリソース衝突検証。
		//  - write × write の重なり: 多重書き込み(宣言バグ)
		//  - write × read の重なり: 同一サブリソースの同時 RW(SRV+UAV / RTV+SRV 等は D3D12 で不正)
		//  - read × read はアクセス種別が違っても合法(readUnion。readOnly DSV + SRV の GenericRead を含む)
		const auto& accesses{ pass._textureAccesses };
		for (size_t i{ 0 }; i < accesses.size(); ++i)
		{
			for (size_t j{ i + 1 }; j < accesses.size(); ++j)
			{
				const RenderGraphPass::TextureAccess& a{ accesses[i] };
				const RenderGraphPass::TextureAccess& b{ accesses[j] };
				if (a.textureIndex != b.textureIndex || (!a.write && !b.write))
				{
					continue;
				}
				if (!RangesOverlap(a.baseMip, a.mipCount, b.baseMip, b.mipCount)
					|| !RangesOverlap(a.baseSlice, a.sliceCount, b.baseSlice, b.sliceCount))
				{
					continue;
				}
				AddValidationError((a.write && b.write)
					? u8"同一パス内で同一サブリソースへ多重書き込みしている"
					: u8"同一パス内で同一サブリソースを read と write の両方で使用している",
					_textures[a.textureIndex].name);
			}
		}

		// バッファはサブリソースを持たないため、同一バッファへの (write×write / read×write) は無条件で衝突。
		// パス内は RG が順序付けできないので、SRV+UAV の同時束縛や多重 UAV write を宣言バグとして弾く。
		const auto& bufferAccesses{ pass._bufferAccesses };
		for (size_t i{ 0 }; i < bufferAccesses.size(); ++i)
		{
			for (size_t j{ i + 1 }; j < bufferAccesses.size(); ++j)
			{
				const RenderGraphPass::BufferAccess& a{ bufferAccesses[i] };
				const RenderGraphPass::BufferAccess& b{ bufferAccesses[j] };
				if (a.bufferIndex != b.bufferIndex || (!a.write && !b.write))
				{
					continue;
				}
				AddValidationError((a.write && b.write)
					? u8"同一パス内で同一バッファへ多重書き込みしている"
					: u8"同一パス内で同一バッファを read と write の両方で使用している",
					_buffers[a.bufferIndex].name);
			}
		}

		// 出力ゼロ検証: 書き込みもターゲットも SideEffect も無いパスは必ずカリングされ実行されない。
		// これはほぼ確実に宣言忘れ(readback コピーで Write(importedHandle) を宣言し損ねる等)であり、
		// **無言でパスが消えて出力が全ゼロになる**ため、デバッグが難しい部類のバグとしてここで捕まえる。
		// (インポートリソースへの write は宣言時に自動で SideEffect が立つので、ここに来る「出力なし」は
		// 本当に何も観測されないパスだけ)
		bool hasAnyOutput{ pass._hasSideEffect || pass._numColorAttachments > 0 || pass._depthAttachment.IsValid() };
		if (!hasAnyOutput)
		{
			for (const RenderGraphPass::TextureAccess& access : accesses)
			{
				if (access.write) { hasAnyOutput = true; break; }
			}
		}
		if (!hasAnyOutput)
		{
			for (const RenderGraphPass::BufferAccess& access : bufferAccesses)
			{
				if (access.write) { hasAnyOutput = true; break; }
			}
		}
		if (!hasAnyOutput)
		{
			AddValidationError(u8"パスが出力(Write/ターゲット/SideEffect)を一切宣言していない = 必ずカリングされ実行されない(宣言忘れ?)",
				pass._name);
		}
	}

	//----------------------------------------------------------------------
	// RenderGraph: コンパイル
	//----------------------------------------------------------------------

	void RenderGraph::Compile()
	{
		ZEN_PROFILE_ZONE_NAMED("RenderGraph::Compile");
		const RenderPhaseScope phaseScope{ RenderPhaseZone::GraphCompile }; // stats.RenderPhases
		ZEN_EXPECTS(IsBuilding());
		_waitAtDependency = GCVarWaitAtDependency.Get() != 0; // 1 回だけ読む(AddWaitEdge と Execute で同じ値)
		CullPasses();
		ComputeLastUses();
		BuildBatches();
		_pool.ResetReleaseBatches(); // 解放範囲の一覧はグラフローカルなバッチ index(前グラフの値を持ち越さない)
		CompileBarriers();
		AnchorComputeBatchesToGraphics(); // 待ち点が出揃ってから(足すのはコンピュートの先頭の待ちだけ = split の降格には関係しない)
		ResolveSplitBarrierConflicts();
		CompileEpilogue();
		_lifecycle = Lifecycle::Compiled;
	}

	void RenderGraph::ResolveSplitBarrierConflicts()
	{
		// D3D12 の split ペアは begin〜end 間に同一リソースへの他バリアを許さない。グローバルバリアは
		// 全リソース対象なので即時に非合法、さらに実機 GBV は間に**他リソースのバリア**(通常/split)が
		// 挟まるペアも "End-only barrier is not paired with a matching begin-only barrier" として拒否する
		// (実害 2026-09-01: Ocean の mip チェーン末端 → 後段 CS の長距離ペア)。よって「間のパスが
		// バリアを 1 つでも発行するなら降格」まで倒す(間にバリアがある時点で split の遅延隠蔽効果は
		// ほぼ無く、end パスの通常バリアと実効コストは同等 = 正しさへ倒す)。
		// 注意: 判定は降格による自リスト変異の影響を受けないよう、先にスナップショットを取る。
		std::pmr::vector<uint8_t> hasAnyBarrier{ &_memoryResource };
		hasAnyBarrier.resize(_passes.size(), 0);
		for (size_t i{ 0 }; i < _passes.size(); ++i)
		{
			const RenderGraphPass& pass{ *_passes[i] };
			hasAnyBarrier[i] = !pass._culled
				&& (pass._hasGlobalBarrier || !pass._compiledTextureBarriers.empty()
					|| !pass._splitBeginTextureBarriers.empty() || !pass._splitEndTextureBarriers.empty())
				? 1u : 0u;
		}
		for (const PendingSplitBarrier& pending : _pendingSplitBarriers)
		{
			bool conflict{ false };
			for (uint16_t passIndex{ static_cast<uint16_t>(pending.beginPassIndex + 1) };
				passIndex < pending.endPassIndex && !conflict; ++passIndex)
			{
				conflict = hasAnyBarrier[passIndex] != 0;
			}
			// 待ち点を跨ぐペア(begin < 待ち点のパス ≤ end)も降格する。待ち点では提出(ExecuteCommandLists)が分かれるため、
			// begin と end が別の提出に入る。Enhanced Barriers の仕様上は提出を跨ぐ split も許されるが、GBV の実挙動
			// (上のコメント)に合わせて正しさへ倒す(待ち点の手前は別キューの完了を待つ区間 = 隠す遅延も無い)。
			// 待ち点 == begin のパスは、begin がそのパスの実行後に出るので同じ提出に収まる(降格しない)。
			if (!conflict)
			{
				const Batch& batch{ _batches[_passes[pending.beginPassIndex]->_batchIndex] };
				for (const Batch::WaitPoint& waitPoint : batch.waitPoints)
				{
					const uint16_t waitPassIndex{ batch.passIndices[waitPoint.passOffset] };
					if (pending.beginPassIndex < waitPassIndex && waitPassIndex <= pending.endPassIndex)
					{
						conflict = true;
						break;
					}
				}
			}
			if (!conflict)
			{
				continue;
			}

			const auto removeOne = [](std::pmr::vector<rhi::TextureBarrier>& list, const rhi::TextureBarrier& barrier)
			{
				for (auto it{ list.begin() }; it != list.end(); ++it)
				{
					// 同一ソースからのコピー同士なのでバイト比較で一意に特定できる。
					if (std::memcmp(&*it, &barrier, sizeof(barrier)) == 0)
					{
						list.erase(it);
						return true;
					}
				}
				return false;
			};
			RenderGraphPass& beginPass{ *_passes[pending.beginPassIndex] };
			RenderGraphPass& endPass{ *_passes[pending.endPassIndex] };
			// 片側だけ残ると GBV の unpaired エラーになるため、両側を独立に除去する(短絡評価は不可)。
			const bool removedBegin{ removeOne(beginPass._splitBeginTextureBarriers, pending.barrier) };
			const bool removedEnd{ removeOne(endPass._splitEndTextureBarriers, pending.barrier) };
			if (removedBegin && removedEnd)
			{
				endPass._compiledTextureBarriers.push_back(pending.barrier);
			}
			ZEN_ASSERT(removedBegin == removedEnd);
		}
		_pendingSplitBarriers.clear();
	}

	void RenderGraph::CullPasses()
	{
		// 生産者は常に消費者より前にあるため、逆順の1スイープで推移的なカリングが完了する。
		for (size_t i{ _passes.size() }; i-- > 0;)
		{
			RenderGraphPass& pass{ *_passes[i] };

			bool alive{ pass._hasSideEffect };
			if (!alive)
			{
				for (const RenderGraphPass::TextureAccess& access : pass._textureAccesses)
				{
					// write が生成したバージョンの index = 宣言時 watermark。
					if (access.write && _textures[access.textureIndex].versions[access.versionWatermark].readerCount > 0)
					{
						alive = true;
						break;
					}
				}
			}
			if (!alive)
			{
				for (const RenderGraphPass::BufferAccess& access : pass._bufferAccesses)
				{
					if (access.write && _buffers[access.bufferIndex].versions[access.version].readerCount > 0)
					{
						alive = true;
						break;
					}
				}
			}

			if (alive)
			{
				continue;
			}

			pass._culled = true;

			// このパスが束縛したバージョン参照(read の消費 / write の暗黙 RMW 保護)を取り消す。
			// 宣言時と同じ watermark で同じ集合を再計算するため、増分と必ず対称になる。
			for (const RenderGraphPass::TextureAccess& access : pass._textureAccesses)
			{
				TextureRecord& record{ _textures[access.textureIndex] };
				ForEachBoundVersion(record.versions, access.baseMip, access.mipCount, access.baseSlice, access.sliceCount,
					access.versionWatermark, _allocator,
					[&](uint16_t version)
					{
						// 宣言時と同条件で対称化する(Overwrite×完全被覆は増分していない)。
						const VersionInfo& v{ record.versions[version] };
						const bool dropped{ access.write && access.overwrite
							&& RangeCovers(access.baseMip, access.mipCount, v.baseMip, v.mipCount)
							&& RangeCovers(access.baseSlice, access.sliceCount, v.baseSlice, v.sliceCount) };
						if (!dropped)
						{
							--record.versions[version].readerCount;
						}
					});
			}
			for (const RenderGraphPass::BufferAccess& access : pass._bufferAccesses)
			{
				// 全上書き(overwrite)の write は増分していないので取り消しも不要。
				if (access.write && access.overwrite)
				{
					continue;
				}
				const uint16_t readVersion{ static_cast<uint16_t>(access.write ? access.version - 1 : access.version) };
				--_buffers[access.bufferIndex].versions[readVersion].readerCount;
			}
		}
	}

	void RenderGraph::ComputeLastUses()
	{
		for (uint16_t passIndex{ 0 }; passIndex < _passes.size(); ++passIndex)
		{
			const RenderGraphPass& pass{ *_passes[passIndex] };
			if (pass._culled)
			{
				continue;
			}
			for (const RenderGraphPass::TextureAccess& access : pass._textureAccesses)
			{
				ResourceTrackingState& state{ _textures[access.textureIndex].state };
				if (state.firstUsePassIndex == InvalidIndex16)
				{
					state.firstUsePassIndex = passIndex;
				}
				state.lastUsePassIndex = passIndex;
			}
			for (const RenderGraphPass::BufferAccess& access : pass._bufferAccesses)
			{
				ResourceTrackingState& state{ _buffers[access.bufferIndex].state };
				if (state.firstUsePassIndex == InvalidIndex16)
				{
					state.firstUsePassIndex = passIndex;
				}
				state.lastUsePassIndex = passIndex;
			}
		}
	}

	void RenderGraph::BuildBatches()
	{
		for (uint16_t passIndex{ 0 }; passIndex < _passes.size(); ++passIndex)
		{
			RenderGraphPass& pass{ *_passes[passIndex] };
			if (pass._culled)
			{
				continue;
			}

			const rhi::CommandQueueType queue{ pass._asyncCompute ? rhi::CommandQueueType::Compute : rhi::CommandQueueType::Graphics };
			if (_batches.empty() || _batches.back().queue != queue)
			{
				Batch& batch{ _batches.emplace_back(_allocator) };
				batch.queue = queue;
			}
			pass._batchOffset = ToIndex16(_batches.back().passIndices.size());
			_batches.back().passIndices.push_back(passIndex);
			pass._batchIndex = ToIndex16(_batches.size() - 1);
		}
	}

	void RenderGraph::AddWaitEdge(uint16_t batchIndex, uint16_t waitOnBatchIndex, const RenderGraphPass& pass,
		const WaitReasonKind reasonKind, const uint16_t reasonResource)
	{
		if (batchIndex == waitOnBatchIndex)
		{
			return;
		}
		ZEN_ASSERT(waitOnBatchIndex < batchIndex);
		ZEN_ASSERT(pass._batchIndex == batchIndex && pass._batchOffset < _batches[batchIndex].passIndices.size());
		Batch& batch{ _batches[batchIndex] };
		std::pmr::vector<uint16_t>& waits{ batch.waitBatches };
		if (std::find(waits.begin(), waits.end(), waitOnBatchIndex) != waits.end())
		{
			// 同じバッチへの 2 回目以降 = 既にそれより前(以下)のパスに待ち点がある(CompileBarriers はパス昇順)。
			return;
		}
		waits.push_back(waitOnBatchIndex);
		// 待ち点を依存するパスの直前へ下げるのは**グラフィックスのバッチだけ**。コンピュートのバッチは従来どおり先頭で待つ:
		// 待ち点より前のコンピュートパスは、このグラフのどのグラフィックスバッチとも同期しない = 前のフレームのグラフィックスの
		// 末尾と並走しうる(フレームの合流はグラフィックスがコンピュートを待つ向きだけ。コンピュートが前のフレームのグラフィックスより
		// 後になるのは、このグラフのグラフィックスバッチへの待ちを介した間接的なものしか無い)。プールの使い回し(同じ desc の
		// バッファ・同じ範囲のトランジェント)は毎フレーム同じ割り当てになるので、前のフレームのグラフィックスがまだ読んでいる資源
		// (例: 影のカリングの counters を読む影ビン / stats)を先頭のクリアが上書きする。グラフィックスのバッチは、同じキューの
		// 前のバッチが前のフレームの合流より後なので、待ち点を下げても前のフレームとは競合しない(同じグラフ内の並走は宣言が守る)。
		// 従来(CVar 0)は全部バッチ先頭 = 全部の待ちを最初の Submit より前に積む。
		const bool atDependency{ _waitAtDependency && batch.queue == rhi::CommandQueueType::Graphics };
		batch.waitPoints.push_back(Batch::WaitPoint
			{
				.passOffset = atDependency ? pass._batchOffset : uint16_t{ 0 },
				.waitBatch = waitOnBatchIndex,
				.reasonKind = reasonKind,
				.reasonResource = reasonResource,
			});
	}

	void RenderGraph::AddGlobalTransition(RenderGraphPass& pass, rhi::PipelineAccess before, rhi::PipelineAccess after)
	{
		if (before == rhi::PipelineAccess::Undefined)
		{
			// 同期すべき先行アクセスが存在しない(新規リソースの最初の使用)。
			return;
		}
		pass._compiledGlobalBarrier.before |= before;
		pass._compiledGlobalBarrier.after |= after;
		pass._hasGlobalBarrier = true;
	}

	void RenderGraph::CompileBarriers()
	{
		// 非同期パスのハンドオフ先となる、直近のグラフィックスバッチ。
		uint16_t lastGraphicsBatch{ InvalidIndex16 };

		for (uint16_t passIndex{ 0 }; passIndex < _passes.size(); ++passIndex)
		{
			RenderGraphPass& pass{ *_passes[passIndex] };
			if (pass._culled)
			{
				continue;
			}

			const uint16_t batchIndex{ pass._batchIndex };
			const bool isComputeQueue{ _batches[batchIndex].queue == rhi::CommandQueueType::Compute };
			// 読みの遷移先 = 同じ版の読み手の和集合(1 遷移にまとめる)。ただし compute キューの読み手は和集合のうち
			// compute キューで扱える部分だけ(readOnly DSV / SrvPixel 等を含む和集合のレイアウトは direct キュー専用に
			// なり得る = compute キューから読むと不正)。後続のグラフィックスの読み手は和集合全体へ遷移し直す
			// (compute バッチ後なのでクロスキュー待機が張られる)。
			const auto readTargetForQueue = [isComputeQueue](const rhi::PipelineAccess readUnion, const rhi::PipelineAccess declared)
			{
				return isComputeQueue ? (rhi::ComputeQueueCompatibleSubset(readUnion) | declared) : readUnion;
			};
			if (!isComputeQueue)
			{
				lastGraphicsBatch = batchIndex;
			}

			//------------------------------------------------------------------
			// テクスチャ(per-subresource 状態から run 単位で遷移を導出する)
			//------------------------------------------------------------------

			// 遷移 1 件の発行先を決める(グローバル/テクスチャ(範囲付き)/ハンドオフ/Split)。
			const auto emitTextureTransition = [&](TextureRecord& record, rhi::PipelineAccess before, rhi::PipelineAccess target,
				uint16_t baseMip, uint16_t mipCount, uint16_t baseSlice, uint16_t sliceCount, bool crossQueue, bool discard)
			{
				const bool layoutChanged{ discard || rhi::GetTextureLayoutClass(before) != rhi::GetTextureLayoutClass(target) };

				if (!layoutChanged)
				{
					// クロスキューの依存はフェンスが同期と可視性を保証するため、バリアは不要。
					if (!crossQueue)
					{
						AddGlobalTransition(pass, before, target);
					}
					return;
				}

				// 範囲が全サブリソースなら既定(all)にする(単一 mip/slice テクスチャの出力を従来と一致させる)。
				rhi::TextureSubresourceRange range{};
				if (!(baseMip == 0 && mipCount == record.desc.numMipLevels
					&& baseSlice == 0 && sliceCount == record.SliceCount()))
				{
					range.baseMip = static_cast<uint8_t>(baseMip);
					range.mipCount = static_cast<uint8_t>(mipCount);
					range.firstSlice = baseSlice;
					range.sliceCount = sliceCount;
				}
				const rhi::TextureBarrier barrier{ .texture = record.physical, .before = before, .after = target,
					.subresources = range, .discard = discard };

				if (isComputeQueue && (!rhi::IsComputeQueueCompatible(before) || !rhi::IsComputeQueueCompatible(target)))
				{
					// コンピュートキューで扱えない遷移は、直前のグラフィックスバッチ末尾で行っておく。
					// (エイリアスの遷移元が未追跡のケースを含むため、ハンドオフ先への待機も張る)
					const uint16_t handoffBatch{ (record.state.lastBatchIndex != InvalidIndex16 && _batches[record.state.lastBatchIndex].queue == rhi::CommandQueueType::Graphics)
						? record.state.lastBatchIndex
						: lastGraphicsBatch };
					ZEN_ASSERT(handoffBatch != InvalidIndex16);
					_batches[handoffBatch].handoffTextureBarriers.push_back(barrier);
					// record は _textures の要素(連続格納)= 差分が index。
					AddWaitEdge(batchIndex, handoffBatch, pass, WaitReasonKind::TextureHandoff,
						ToIndex16(static_cast<size_t>(&record - _textures.data())));
				}
				else if (!crossQueue && !discard
					&& record.state.lastTouchPassIndex != InvalidIndex16
					&& record.state.lastBatchIndex == batchIndex
					&& static_cast<uint16_t>(passIndex - record.state.lastTouchPassIndex) > 1)
				{
					// 同一バッチ内で1パス以上離れた遷移はSplit Barrierにして、間のパスとバリアを重ねる。
					// (間にグローバルバリアが挟まると D3D12 はペアを分断する = 後段の
					// ResolveSplitBarrierConflicts が通常バリアへ降格する。ペアをここで記録)
					_passes[record.state.lastTouchPassIndex]->_splitBeginTextureBarriers.push_back(barrier);
					pass._splitEndTextureBarriers.push_back(barrier);
					_pendingSplitBarriers.push_back(PendingSplitBarrier{
						.beginPassIndex = record.state.lastTouchPassIndex,
						.endPassIndex = passIndex,
						.barrier = barrier });
				}
				else
				{
					pass._compiledTextureBarriers.push_back(barrier);
				}
			};

			for (const RenderGraphPass::TextureAccess& access : pass._textureAccesses)
			{
				TextureRecord& record{ _textures[access.textureIndex] };

				// 最初の使用ならヒープから物理リソースを取得する(Devirtualize)。
				if (!record.physical.IsValid() && !record.imported)
				{
					const RenderGraphResourcePool::TransientTexture acquired{ _pool.AcquireTexture(record.desc, record.name) };
					record.physical = acquired.handle;
					record.acquiredFromPool = true;
					record.poolAllocationId = acquired.allocationId;
					record.placement = PlacementInfo
					{
						.heapIndex = acquired.heapIndex,
						.offsetInBytes = acquired.offsetInBytes,
						.sizeInBytes = acquired.sizeInBytes,
						.valid = true
					};
					// エイリアス元のアクセスを遷移元として、最初の使用時にdiscardで有効化する。
					std::fill(record.subAccess.begin(), record.subAccess.end(), acquired.aliasingBefore);
					record.state.pendingDiscard = true;
					// **エイリアスのクロスキュー同期**: この割り当てと**範囲が重なる**メモリを今グラフで最後に解放したバッチが
					// 別キューなら GPU 待機を張る(待ち点 = このパスの直前)。バリアはキュー内順序しか保証しないので、待機なしだと
					// 並走する他キューが前リソースを使用中のメモリへ書き込む。同一キューはサブミット順で安全(edge 不要)。
					// 範囲単位なのは、同じヒープの別範囲を解放しただけのバッチを待つと待ち点が不要に早まるため(プールが範囲で照合する)。
					for (const uint16_t releaseBatch : acquired.releaseBatch)
					{
						if (releaseBatch != 0xFFFF && releaseBatch < batchIndex
							&& _batches[releaseBatch].queue != _batches[batchIndex].queue)
						{
							AddWaitEdge(batchIndex, releaseBatch, pass, WaitReasonKind::Alias, access.textureIndex);
						}
					}
				}

				// クロスキュー依存ならGPU待機を挿入する。
				bool crossQueue{ false };
				if (record.state.lastBatchIndex != InvalidIndex16 && record.state.lastBatchIndex != batchIndex
					&& _batches[record.state.lastBatchIndex].queue != _batches[batchIndex].queue)
				{
					AddWaitEdge(batchIndex, record.state.lastBatchIndex, pass, WaitReasonKind::TextureDependency, access.textureIndex);
					crossQueue = true;
				}

				// ---- discard(エイリアス有効化): 最初の使用で**全サブリソース**を一括で有効化する。 ----
				// エイリアスは物理メモリ単位のため、部分範囲アクセスでもリソース全体を discard 遷移する
				// (残りのサブリソースも定義済みレイアウトになる)。
				if (record.state.pendingDiscard)
				{
					rhi::PipelineAccess target{ access.access };
					if (!access.write)
					{
						// 既定でも名前ごとに 1 回は警告する(エイリアスしたページは DISCARD で再利用される = 未書き込みの読みはゴミ)。
						// NoAliasing>=2 は毎フレーム(切り分け用)。
						const bool firstTime{ _pool.NoteReadBeforeWriteTransient(record.name) };
						if (firstTime || GCVarRenderGraphNoAliasing.Get() >= 2)
						{
							ZEN_LOG(LogRenderGraph, Warning, u8"RenderGraph: 一時テクスチャの最初の使用が読み取り(未書き込みの内容を読む): {Name} (pass: {Pass})",
								record.name != nullptr ? record.name : u8"<unknown>", pass._name != nullptr ? pass._name : u8"<unknown>");
						}
						// 最初の使用が読み取り(未書き込みの内容を読む=通常は宣言バグだが従来挙動を維持)。
						// 目標は束縛バージョンの readUnion(先頭サブリソースの被覆から代表を取る)。
						ForEachCoveringSubresource(record.versions, access.baseMip, 1, access.baseSlice, 1,
							access.versionWatermark,
							[&](uint16_t version, uint16_t, uint16_t)
							{
								target = readTargetForQueue(record.versions[version].readUnion, access.access);
							});
					}
					emitTextureTransition(record, record.subAccess[0], target,
						0, record.desc.numMipLevels, 0, record.SliceCount(), crossQueue, true);
					std::fill(record.subAccess.begin(), record.subAccess.end(), target);
					record.state.accessUnion |= target;
					record.state.pendingDiscard = false;
					record.state.lastTouchPassIndex = passIndex;
					record.state.lastBatchIndex = batchIndex;
					continue;
				}

				// ---- 通常経路: per-subresource の (before, target) で run を切って遷移する。 ----
				// target: write は宣言アクセス、read は被覆バージョンの readUnion(全読者の和集合へ一括遷移)。
				// skip:   write は ROP 順序保証(連続 RTV/DsvWrite)のみ、read は既に目標状態のとき。
				const auto subresourceTarget = [&](uint16_t mip, uint16_t slice) -> rhi::PipelineAccess
				{
					if (access.write)
					{
						return access.access;
					}
					rhi::PipelineAccess target{ access.access };
					ForEachCoveringSubresource(record.versions, mip, 1, slice, 1, access.versionWatermark,
						[&](uint16_t version, uint16_t, uint16_t)
						{
							target = readTargetForQueue(record.versions[version].readUnion, access.access);
						});
					return target;
				};
				const auto shouldSkip = [&](rhi::PipelineAccess before, rhi::PipelineAccess target)
				{
					if (access.write)
					{
						// ラスタ出力同士(RTV/DSV)はハードウェアが順序を保証する。UAV 連続書き込み等は
						// 同一アクセスでも同期が必要(グローバルバリアへ落ちる)。
						return !crossQueue && before == target
							&& (target == rhi::PipelineAccess::Rtv || target == rhi::PipelineAccess::DsvWrite);
					}
					return before == target; // 既に読者和集合の状態(先行する読者が遷移済み)
				};

				// run 走査: slice ごとに mip 方向へ連続する同一 (before, target) をまとめて emit する。
				// 全範囲が一様なら 1 バリアに融合される(cube 全面の一括遷移等が従来と同じ 1 件になる)。
				{
					// 一様判定(fast path)。
					const uint16_t firstSub{ record.SubresourceIndex(access.baseMip, access.baseSlice) };
					const rhi::PipelineAccess uniformBefore{ record.subAccess[firstSub] };
					const rhi::PipelineAccess uniformTarget{ subresourceTarget(access.baseMip, access.baseSlice) };
					bool uniform{ true };
					for (uint16_t slice{ access.baseSlice }; uniform && slice < access.baseSlice + access.sliceCount; ++slice)
					{
						for (uint16_t mip{ access.baseMip }; mip < access.baseMip + access.mipCount; ++mip)
						{
							if (record.subAccess[record.SubresourceIndex(mip, slice)] != uniformBefore
								|| subresourceTarget(mip, slice) != uniformTarget)
							{
								uniform = false;
								break;
							}
						}
					}

					if (uniform)
					{
						if (!shouldSkip(uniformBefore, uniformTarget))
						{
							emitTextureTransition(record, uniformBefore, uniformTarget,
								access.baseMip, access.mipCount, access.baseSlice, access.sliceCount, crossQueue, false);
						}
						for (uint16_t slice{ access.baseSlice }; slice < access.baseSlice + access.sliceCount; ++slice)
						{
							for (uint16_t mip{ access.baseMip }; mip < access.baseMip + access.mipCount; ++mip)
							{
								record.subAccess[record.SubresourceIndex(mip, slice)] = uniformTarget;
							}
						}
						record.state.accessUnion |= uniformTarget;
					}
					else
					{
						for (uint16_t slice{ access.baseSlice }; slice < access.baseSlice + access.sliceCount; ++slice)
						{
							uint16_t runStart{ access.baseMip };
							rhi::PipelineAccess runBefore{ record.subAccess[record.SubresourceIndex(access.baseMip, slice)] };
							rhi::PipelineAccess runTarget{ subresourceTarget(access.baseMip, slice) };

							const auto flushRun = [&](uint16_t endMip)
							{
								if (!shouldSkip(runBefore, runTarget))
								{
									emitTextureTransition(record, runBefore, runTarget,
										runStart, static_cast<uint16_t>(endMip - runStart), slice, 1, crossQueue, false);
								}
								for (uint16_t mip{ runStart }; mip < endMip; ++mip)
								{
									record.subAccess[record.SubresourceIndex(mip, slice)] = runTarget;
								}
								record.state.accessUnion |= runTarget;
							};

							for (uint16_t mip{ static_cast<uint16_t>(access.baseMip + 1) }; mip < access.baseMip + access.mipCount; ++mip)
							{
								const rhi::PipelineAccess before{ record.subAccess[record.SubresourceIndex(mip, slice)] };
								const rhi::PipelineAccess target{ subresourceTarget(mip, slice) };
								if (before != runBefore || target != runTarget)
								{
									flushRun(mip);
									runStart = mip;
									runBefore = before;
									runTarget = target;
								}
							}
							flushRun(static_cast<uint16_t>(access.baseMip + access.mipCount));
						}
					}
				}

				record.state.lastTouchPassIndex = passIndex;
				record.state.lastBatchIndex = batchIndex;
			}

			//------------------------------------------------------------------
			// バッファ(レイアウトがないため、同一キュー内はグローバルバリアのみ)
			//------------------------------------------------------------------

			const auto emitBufferTransition = [&](rhi::PipelineAccess before, rhi::PipelineAccess after, bool crossQueue, uint16_t lastBatch,
				uint16_t bufferIndex)
			{
				if (crossQueue)
				{
					// フェンスが同期と可視性を保証する。
					return;
				}
				if (isComputeQueue && before != rhi::PipelineAccess::Undefined && !rhi::IsComputeQueueCompatible(before))
				{
					// グラフィックス専用の遷移元 → 直前のグラフィックスバッチ末尾でグローバルバリア。
					const uint16_t handoffBatch{ (lastBatch != InvalidIndex16 && _batches[lastBatch].queue == rhi::CommandQueueType::Graphics)
						? lastBatch
						: lastGraphicsBatch };
					ZEN_ASSERT(handoffBatch != InvalidIndex16);
					Batch& batch{ _batches[handoffBatch] };
					batch.handoffGlobalBarrier.before |= before;
					batch.handoffGlobalBarrier.after |= after;
					batch.hasHandoffGlobalBarrier = true;
					AddWaitEdge(batchIndex, handoffBatch, pass, WaitReasonKind::BufferHandoff, bufferIndex);
					return;
				}
				AddGlobalTransition(pass, before, after);
			};

			for (const RenderGraphPass::BufferAccess& access : pass._bufferAccesses)
			{
				BufferRecord& record{ _buffers[access.bufferIndex] };

				if (!record.physical.IsValid() && !record.imported)
				{
					const RenderGraphResourcePool::AcquiredBuffer acquired{ _pool.AcquireBuffer(record.desc, record.name) };
					record.physical = acquired.handle;
					record.acquiredFromPool = true;
					record.state.currentAccess = acquired.lastAccess;
				}

				bool crossQueue{ false };
				if (record.state.lastBatchIndex != InvalidIndex16 && record.state.lastBatchIndex != batchIndex
					&& _batches[record.state.lastBatchIndex].queue != _batches[batchIndex].queue)
				{
					AddWaitEdge(batchIndex, record.state.lastBatchIndex, pass, WaitReasonKind::BufferDependency, access.bufferIndex);
					crossQueue = true;
				}

				if (access.write)
				{
					emitBufferTransition(record.state.currentAccess, access.access, crossQueue, record.state.lastBatchIndex, access.bufferIndex);
					record.state.currentAccess = access.access;
					record.state.accessUnion |= access.access;
				}
				else
				{
					const VersionInfo& version{ record.versions[access.version] };
					const rhi::PipelineAccess target{ readTargetForQueue(version.readUnion, access.access) };
					if (record.state.currentAccess != target)
					{
						emitBufferTransition(record.state.currentAccess, target, crossQueue, record.state.lastBatchIndex, access.bufferIndex);
						record.state.currentAccess = target;
					}
					record.state.accessUnion |= target;
				}

				record.state.lastTouchPassIndex = passIndex;
				record.state.lastBatchIndex = batchIndex;
			}

			//------------------------------------------------------------------
			// このパスが最後の使用となるトランジェントテクスチャのメモリを解放する。
			// 以降のパスのトランジェントが同じメモリにエイリアスできる。
			//------------------------------------------------------------------

			for (const RenderGraphPass::TextureAccess& access : pass._textureAccesses)
			{
				TextureRecord& record{ _textures[access.textureIndex] };
				if (record.acquiredFromPool
					&& record.poolAllocationId != InvalidPoolAllocationId
					&& record.state.lastUsePassIndex == passIndex
					&& GCVarRenderGraphNoAliasing.Get() == 0)
				{
					// 解放バッチ(キュー付き)を記録 = 別キューの後続 Acquire が wait edge を張る根拠。
					_pool.ReleaseTexture(record.poolAllocationId, record.state.accessUnion,
						_batches[batchIndex].queue, batchIndex);
					record.poolAllocationId = InvalidPoolAllocationId;
				}
			}
		}
	}

	void RenderGraph::AnchorComputeBatchesToGraphics()
	{
		// 前のフレームのグラフィックスとの順序はフェンスでしか作れない(フレームの合流は「グラフィックスがコンピュートを待つ」向きだけ)。
		// 宣言された依存(資源・handoff・範囲の重なるエイリアス)が無いコンピュートバッチは待ちを 1 つも持たず、前のフレームの
		// グラフィックスの末尾と並走する = 毎フレーム同じ割り当てになるプールの資源(範囲が重ならないので同じグラフ内では安全な
		// トランジェント)や import を、前のフレームがまだ読んでいる間に書きうる。ヒープ単位の解放追跡(旧)はこの待ちを偶然作っていた。
		// 待ち先は常に前方のバッチなので、バッチ順に「グラフィックスの後ろに置かれているか」を伝播できる。
		std::pmr::vector<uint8_t> anchored{ &_memoryResource };
		anchored.resize(_batches.size(), 0);
		uint16_t lastGraphicsBatch{ InvalidIndex16 };
		for (uint16_t batchIndex{ 0 }; batchIndex < _batches.size(); ++batchIndex)
		{
			const Batch& batch{ _batches[batchIndex] };
			if (batch.queue == rhi::CommandQueueType::Graphics)
			{
				lastGraphicsBatch = batchIndex;
				anchored[batchIndex] = 1;
				continue;
			}
			for (const uint16_t waitBatch : batch.waitBatches)
			{
				if (anchored[waitBatch] != 0)
				{
					anchored[batchIndex] = 1; // 直接か、グラフィックスの後ろに置かれたコンピュートバッチ経由で順序が付いている
					break;
				}
			}
			if (anchored[batchIndex] != 0 || batch.passIndices.empty())
			{
				continue;
			}
			if (lastGraphicsBatch == InvalidIndex16)
			{
				// 先頭にグラフィックスバッチが無いグラフ(コンピュートが batch0)は、このグラフの中には順序を付ける相手が無い。
				// Execute がグラフィックスキューの最後に提出した SyncPoint(= 前のグラフの末尾)を先頭で待つ(フェーズ 3)。
				_batches[batchIndex].waitsPreviousGraphics = true;
				anchored[batchIndex] = 1;
				continue;
			}
			AddWaitEdge(batchIndex, lastGraphicsBatch, *_passes[batch.passIndices[0]], WaitReasonKind::FrameOrder, InvalidIndex16);
			anchored[batchIndex] = 1;
		}
	}

	void RenderGraph::CompileEpilogue()
	{
		// 記録先のレーン(ヘッダ参照): 最後に使ったキューがグラフィックス(または未使用)ならグラフィックスの末尾、コンピュートなら
		// 遷移がコンピュートキューで合法な限りコンピュートの末尾(in-order なので同じキューの以前の使用より後)。
		const auto laneFor = [this](const uint16_t lastBatch, const rhi::PipelineAccess before, const rhi::PipelineAccess after)
		{
			if (lastBatch == InvalidIndex16 || _batches[lastBatch].queue == rhi::CommandQueueType::Graphics)
			{
				return EpilogueLane::AfterGraphics;
			}
			return rhi::IsComputeQueueCompatible(before) && rhi::IsComputeQueueCompatible(after)
				? EpilogueLane::AfterCompute : EpilogueLane::AfterAll;
		};
		const auto addGlobal = [this](const EpilogueLane lane, const rhi::PipelineAccess before, const rhi::PipelineAccess after)
		{
			_epilogueGlobalBarrier.before |= before;
			_epilogueGlobalBarrier.after |= after;
			_hasEpilogueGlobalBarrier = true;
			rhi::GlobalBarrier& global{ _epilogueLaneGlobal[static_cast<size_t>(lane)] };
			global.before |= before;
			global.after |= after;
			_hasEpilogueLaneGlobal[static_cast<size_t>(lane)] = true;
		};

		// インポートリソースを宣言されたfinalAccessへ遷移させる終端バリア(サブリソース単位の run で発行)。
		for (TextureRecord& record : _textures)
		{
			if (!record.imported || record.importedFinalAccess == rhi::PipelineAccess::Undefined)
			{
				continue;
			}
			const rhi::PipelineAccess final{ record.importedFinalAccess };
			const uint16_t numMips{ record.desc.numMipLevels };
			const uint16_t numSlices{ record.SliceCount() };

			const auto emitEpilogue = [&](rhi::PipelineAccess before,
				uint16_t baseMip, uint16_t mipCount, uint16_t baseSlice, uint16_t sliceCount)
			{
				if (before == final)
				{
					return;
				}
				if (rhi::GetTextureLayoutClass(before) != rhi::GetTextureLayoutClass(final))
				{
					rhi::TextureSubresourceRange range{};
					if (!(baseMip == 0 && mipCount == numMips && baseSlice == 0 && sliceCount == numSlices))
					{
						range.baseMip = static_cast<uint8_t>(baseMip);
						range.mipCount = static_cast<uint8_t>(mipCount);
						range.firstSlice = baseSlice;
						range.sliceCount = sliceCount;
					}
					_epilogueTextureBarriers.push_back(rhi::TextureBarrier
						{
							.texture = record.physical,
							.before = before,
							.after = final,
							.subresources = range
						});
					_epilogueTextureLanes.push_back(laneFor(record.state.lastBatchIndex, before, final));
				}
				else if (before != rhi::PipelineAccess::Undefined)
				{
					addGlobal(laneFor(record.state.lastBatchIndex, before, final), before, final);
				}
			};

			// 一様なら 1 件(従来と同じ出力)。そうでなければ slice ごとの mip run で発行する。
			bool uniform{ true };
			for (const rhi::PipelineAccess before : record.subAccess)
			{
				if (before != record.subAccess[0])
				{
					uniform = false;
					break;
				}
			}
			if (uniform)
			{
				emitEpilogue(record.subAccess[0], 0, numMips, 0, numSlices);
			}
			else
			{
				for (uint16_t slice{ 0 }; slice < numSlices; ++slice)
				{
					uint16_t runStart{ 0 };
					rhi::PipelineAccess runBefore{ record.subAccess[record.SubresourceIndex(0, slice)] };
					for (uint16_t mip{ 1 }; mip <= numMips; ++mip)
					{
						const rhi::PipelineAccess before{ mip < numMips
							? record.subAccess[record.SubresourceIndex(mip, slice)] : rhi::PipelineAccess::Undefined };
						if (mip == numMips || before != runBefore)
						{
							emitEpilogue(runBefore, runStart, static_cast<uint16_t>(mip - runStart), slice, 1);
							runStart = mip;
							runBefore = before;
						}
					}
				}
			}
			std::fill(record.subAccess.begin(), record.subAccess.end(), final);
		}

		for (BufferRecord& record : _buffers)
		{
			if (!record.imported
				|| record.importedFinalAccess == rhi::PipelineAccess::Undefined
				|| record.state.currentAccess == record.importedFinalAccess
				|| record.state.currentAccess == rhi::PipelineAccess::Undefined)
			{
				continue;
			}
			addGlobal(laneFor(record.state.lastBatchIndex, record.state.currentAccess, record.importedFinalAccess),
				record.state.currentAccess, record.importedFinalAccess);
			record.state.currentAccess = record.importedFinalAccess;
		}
	}

	//----------------------------------------------------------------------
	// RenderGraph: 実行
	//----------------------------------------------------------------------

	rhi::SyncPoint RenderGraph::Execute()
	{
		ZEN_PROFILE_ZONE_NAMED("RenderGraph::Execute");
		ZEN_EXPECTS(_lifecycle == Lifecycle::Compiled);
		_executeEvents.clear(); // 提出・待ちの列(DebugExecuteEvents)はこの Execute のものだけ
		// stats.RenderPhases: フェーズ 0〜2(実体化・区間分け・記録)= GraphRecord、フェーズ 3 以降(待ち・提出・後始末)= GraphSubmit。
		RenderPhaseScope recordPhase{ RenderPhaseZone::GraphRecord };

		// ---- フェーズ0(単一スレッド): 全ビューをデバイスへ実体化する。 ----
		// デバイス側の遅延生成(bindless 割当/ディスクリプタ確保)は非スレッドセーフのため、記録の
		// fork より前にここで済ませる(Compile ではなく Execute に置くのは、Compile のみ行い実行しない
		// 経路=テスト/エクスポートがデバイスへ触れないようにするため)。
		MaterializeViews();

		// ---- フェーズ1(単一スレッド): 記録区間(セグメント)を決め、コンテキストを先行取得する。 ----
		// バッチ(キュー連続区間)をさらにパス連続区間へ分割する。同一キューへ区間順に Submit すれば
		// 単一コンテキストと同じコマンド列になるので、区間ごとに別コンテキストで並列記録できる。
		// 全パスが単一キュー=単一バッチでも並列になるのはこの分割のおかげ。
		// 待ち点(Batch::waitPoints)の passOffset は必ず区間境界にする(フェーズ 3 が待ち点の手前までを先に Submit するため)。
		struct Segment final
		{
			uint16_t batchIndex{ 0 };
			uint16_t firstPass{ 0 };  // batch.passIndices 内のオフセット
			uint16_t passCount{ 0 };
			bool lastOfBatch{ false }; // バッチ末尾の区間(handoff バリアを併記する)
			rhi::CommandContext* context{ nullptr };
		};

		const bool parallel{ _taskSystem != nullptr && GCVarParallelRecording.Get() };
		constexpr uint16_t kMinPassesPerSegment{ 4 }; // 記録タスクの最低粒度(発行コストの回収ライン)
		const uint32_t workerCount{ parallel ? _taskSystem->GetWorkerCount() : 0 };

		std::pmr::vector<Segment> segments{ &_memoryResource };
		std::pmr::vector<uint16_t> boundaries{ &_memoryResource }; // 区間の先頭 offset(昇順・重複なし)+ 末尾 = passCount
		for (uint16_t batchIndex{ 0 }; batchIndex < _batches.size(); ++batchIndex)
		{
			const Batch& batch{ _batches[batchIndex] };
			const uint16_t passCount{ static_cast<uint16_t>(batch.passIndices.size()) };
			uint16_t segmentCount{ 1 };
			if (parallel && workerCount > 1 && passCount > kMinPassesPerSegment)
			{
				const uint16_t byGranularity{ static_cast<uint16_t>(passCount / kMinPassesPerSegment) };
				segmentCount = byGranularity < workerCount ? byGranularity : static_cast<uint16_t>(workerCount);
				if (segmentCount == 0)
				{
					segmentCount = 1;
				}
			}
			const uint16_t perSegment{ static_cast<uint16_t>((passCount + segmentCount - 1) / segmentCount) };
			boundaries.clear();
			for (uint16_t first{ 0 }; first < passCount; first = static_cast<uint16_t>(first + perSegment))
			{
				boundaries.push_back(first); // 並列記録の分割(従来)
			}
			for (const Batch::WaitPoint& waitPoint : batch.waitPoints)
			{
				ZEN_ASSERT(waitPoint.passOffset < passCount);
				boundaries.push_back(waitPoint.passOffset); // 待ち点 = 提出の切れ目
			}
			boundaries.push_back(passCount);
			std::sort(boundaries.begin(), boundaries.end());
			boundaries.erase(std::unique(boundaries.begin(), boundaries.end()), boundaries.end());
			for (size_t i{ 0 }; i + 1 < boundaries.size(); ++i)
			{
				const uint16_t first{ boundaries[i] };
				const uint16_t count{ static_cast<uint16_t>(boundaries[i + 1] - first) };
				segments.push_back(Segment
					{
						.batchIndex = batchIndex,
						.firstPass = first,
						.passCount = count,
						.lastOfBatch = (first + count == passCount),
						.context = _device.AcquireContext(batch.queue) // 取得は単一スレッドのここで
					});
			}
			// 空バッチ(パス0)でも handoff バリアがあり得るため、区間を最低1つ確保する。
			if (passCount == 0)
			{
				segments.push_back(Segment
					{
						.batchIndex = batchIndex,
						.firstPass = 0,
						.passCount = 0,
						.lastOfBatch = true,
						.context = _device.AcquireContext(batch.queue)
					});
			}
		}

		// ---- フェーズ2: 区間単位の記録(1区間=1コンテキスト=1スレッド)。 ----
		// 記録中に触れる共有状態は同期済みのものだけ(AllocateTransient/AllocateTimestamp=内部同期、
		// ビュー index=フェーズ0で実体化済み=読み取りのみ、Tracy query=atomic、profiler=内部 mutex)。
		if (parallel && segments.size() > 1)
		{
			TaskGroup group{ *_taskSystem };
			for (Segment& segment : segments)
			{
				group.Launch(TaskDesc{ .name = u8"RenderGraph.Record" },
					[this, &segment]
					{
						RecordSegment(_batches[segment.batchIndex], segment.firstPass, segment.passCount,
							*segment.context, segment.lastOfBatch);
					});
			}
			group.Wait();
		}
		else
		{
			for (Segment& segment : segments)
			{
				RecordSegment(_batches[segment.batchIndex], segment.firstPass, segment.passCount,
					*segment.context, segment.lastOfBatch);
			}
		}

		recordPhase.Stop();
		const RenderPhaseScope submitPhase{ RenderPhaseZone::GraphSubmit };

		// ---- フェーズ3(単一スレッド): バッチ順に GPU 依存を積み、区間コンテキストを順に Submit する。 ----
		// waitPoints / waitBatches は常に前方のバッチを指すため、順に Submit すれば依存先の syncPoint は確定済み
		// (待つのは依存先バッチの**最後の** Submit の値 = そのバッチ全体の完了)。
		uint16_t lastComputeBatch{ InvalidIndex16 };
		for (uint16_t batchIndex{ 0 }; batchIndex < _batches.size(); ++batchIndex)
		{
			if (_batches[batchIndex].queue != rhi::CommandQueueType::Graphics)
			{
				lastComputeBatch = batchIndex;
			}
		}
		// 末尾のコンピュートがグラフィックスキューへ合流済みか(いずれかのグラフィックスバッチが待つ)。
		// コンピュートキューは in-order なので、最後のコンピュートバッチの完了 = 全コンピュートの完了。
		bool computeJoinedByGraphics{ lastComputeBatch == InvalidIndex16 };
		for (const Batch& batch : _batches)
		{
			if (batch.queue == rhi::CommandQueueType::Graphics
				&& std::find(batch.waitBatches.begin(), batch.waitBatches.end(), lastComputeBatch) != batch.waitBatches.end())
			{
				computeJoinedByGraphics = true;
			}
		}
		const bool needsJoin{ !computeJoinedByGraphics };

		// エピローグ(import の最終状態への復帰 + タイムスタンプ解決)。バリアだけの独立提出を作らない
		// (D3D12 警告 1356 NON_OPTIMAL_BARRIER_ONLY_EXECUTE_COMMAND_LISTS)。
		//  - 最後のバッチがグラフィックスでコンピュートも合流済み: 全部をそのバッチ最後のコマンドリスト末尾へ。
		//  - 末尾が async compute(合流していない): 最後のグラフィックスを待たせると重なりが消えるので、リソースを最後に使ったキューで
		//    振り分ける(CompileEpilogue のレーン)。グラフィックスで最後に使ったもの = 最後のグラフィックスバッチの末尾、
		//    コンピュートで最後に使ったもの = 最後のコンピュートバッチの末尾。コンピュートキューで遷移できないものと
		//    タイムスタンプ解決(全キューの完了が要る)だけが合流待ちの独立提出に残る(解決を含むのでバリアだけにはならない)。
		uint16_t lastGraphicsBatch{ InvalidIndex16 };
		for (uint16_t batchIndex{ 0 }; batchIndex < _batches.size(); ++batchIndex)
		{
			if (_batches[batchIndex].queue == rhi::CommandQueueType::Graphics)
			{
				lastGraphicsBatch = batchIndex;
			}
		}
		const auto laneHasBarriers = [this](const EpilogueLane lane)
		{
			return _hasEpilogueLaneGlobal[static_cast<size_t>(lane)]
				|| std::find(_epilogueTextureLanes.begin(), _epilogueTextureLanes.end(), lane) != _epilogueTextureLanes.end();
		};
		const bool hasEpilogue{ !_epilogueTextureBarriers.empty() || _hasEpilogueGlobalBarrier || _profiler != nullptr };
		const bool mergeEpilogue{ hasEpilogue && !_batches.empty()
			&& _batches.back().queue == rhi::CommandQueueType::Graphics && computeJoinedByGraphics };
		// 振り分けのとき、グラフィックスのバッチが 1 つも無ければグラフィックスのレーンも合流後へ回す。
		const bool graphicsLaneDeferred{ !mergeEpilogue && lastGraphicsBatch == InvalidIndex16 };
		// afterJoin = コンピュートの完了をフェンスで待った後、グラフの最後の提出として記録する(AfterAll)。前の使用(コンピュート)との
		// 同期はフェンス、次の使用(後のグラフ)とは ExecuteCommandLists の境界が済ませるので、テクスチャはレイアウトだけ移し
		// (externallySynchronized)、グローバルバリアは要らない。バリアだけの提出でも GPU を待たせない(D3D12 警告 1356 の指示どおり)。
		const auto recordLane = [this](rhi::CommandContext& commandContext, const EpilogueLane lane, const bool afterJoin)
		{
			std::pmr::vector<rhi::TextureBarrier> barriers{ &_memoryResource };
			for (size_t index{ 0 }; index < _epilogueTextureBarriers.size(); ++index)
			{
				if (_epilogueTextureLanes[index] == lane)
				{
					barriers.push_back(_epilogueTextureBarriers[index]);
					barriers.back().externallySynchronized = afterJoin;
				}
			}
			if (!barriers.empty())
			{
				commandContext.TextureLayoutBarrier(Span{ barriers.data(), barriers.size() });
			}
			if (_hasEpilogueLaneGlobal[static_cast<size_t>(lane)] && !afterJoin)
			{
				commandContext.Barrier(_epilogueLaneGlobal[static_cast<size_t>(lane)]);
			}
		};
		const auto recordEpilogue = [this](rhi::CommandContext& commandContext)
		{
			if (!_epilogueTextureBarriers.empty())
			{
				commandContext.TextureLayoutBarrier(Span{ _epilogueTextureBarriers.data(), _epilogueTextureBarriers.size() });
			}
			if (_hasEpilogueGlobalBarrier)
			{
				commandContext.Barrier(_epilogueGlobalBarrier);
			}
			if (_profiler)
			{
				// このフレームに書かれた全タイムスタンプをReadbackバッファへ解決する。
				// (コンピュートキューのものもジョイン待ちにより読み取り可能)
				_device.ResolveTimestamps(commandContext);
			}
		};
		// 振り分けのとき合流後に残るもの(コンピュートキューで遷移できないもの・グラフィックスの無いグラフのグラフィックスレーン・解決)。
		const bool needsJoinedEpilogue{ !mergeEpilogue && hasEpilogue
			&& (laneHasBarriers(EpilogueLane::AfterAll) || (graphicsLaneDeferred && laneHasBarriers(EpilogueLane::AfterGraphics))
				|| _profiler != nullptr) };

		rhi::SyncPoint lastGraphicsSync{};
		size_t segmentCursor{ 0 };
		// 先頭にグラフィックスバッチが無いグラフのコンピュートバッチ(Batch::waitsPreviousGraphics)が先頭で待つ相手 = グラフィックス
		// キューが**この Execute より前に**最後に提出した SyncPoint(前のフレーム・同じフレームの別グラフの末尾)。このグラフの提出より
		// 前に取る。0(まだ何も提出していない)なら待つ相手が無い。
		const rhi::SyncPoint previousGraphicsSync{ .queue = rhi::CommandQueueType::Graphics,
			.fenceValue = _device.GetQueue(rhi::CommandQueueType::Graphics).GetLastSubmittedFenceValue() };

		for (uint16_t batchIndex{ 0 }; batchIndex < _batches.size(); ++batchIndex)
		{
			Batch& batch{ _batches[batchIndex] };
			rhi::CommandQueue& queue{ _device.GetQueue(batch.queue) };
			if (batch.waitsPreviousGraphics && previousGraphicsSync.IsValid())
			{
				queue.WaitGpu(previousGraphicsSync);
				_executeEvents.push_back(ExecuteEvent{ .kind = ExecuteEvent::Kind::WaitGpu, .batchIndex = batchIndex }); // waitBatch = 0xFFFF = 前のグラフ
			}

			// このバッチの区間コンテキストを記録順に集める。区間の先頭に待ち点があれば、溜めた区間を先に Submit してから
			// 依存するバッチを GPU 側で待機し(サブミットより先に積む)、続きを溜め直す。空の提出は作らない
			// (待ち点が先頭 = 従来どおり最初の Submit の前に全部待つ)。
			std::pmr::vector<rhi::CommandContext*> contexts{ &_memoryResource };
			uint16_t pendingFirstPass{ 0 };  // 溜めた区間の先頭 offset とパス数(DebugExecuteEvents 用)
			uint16_t pendingPassCount{ 0 };
			const auto submitPending = [&]()
			{
				ZEN_PROFILE_ZONE_NAMED("Queue::Submit");
				batch.syncPoint = queue.Submit(Span{ contexts.data(), contexts.size() });
				_executeEvents.push_back(ExecuteEvent{ .kind = ExecuteEvent::Kind::Submit, .batchIndex = batchIndex,
					.firstPassOffset = pendingFirstPass, .passCount = pendingPassCount });
				contexts.clear();
				pendingPassCount = 0;
			};
			[[maybe_unused]] size_t waitedPoints{ 0 }; // ZEN_ASSERT 専用(Retail では未参照)
			while (segmentCursor < segments.size() && segments[segmentCursor].batchIndex == batchIndex)
			{
				const Segment& segment{ segments[segmentCursor] };
				bool waitHere{ false };
				for (const Batch::WaitPoint& waitPoint : batch.waitPoints)
				{
					waitHere = waitHere || waitPoint.passOffset == segment.firstPass;
				}
				if (waitHere)
				{
					if (!contexts.empty())
					{
						submitPending();
					}
					for (const Batch::WaitPoint& waitPoint : batch.waitPoints)
					{
						if (waitPoint.passOffset != segment.firstPass)
						{
							continue;
						}
						ZEN_ASSERT(waitPoint.waitBatch < batchIndex);
						queue.WaitGpu(_batches[waitPoint.waitBatch].syncPoint);
						_executeEvents.push_back(ExecuteEvent{ .kind = ExecuteEvent::Kind::WaitGpu, .batchIndex = batchIndex,
							.waitBatch = waitPoint.waitBatch });
						++waitedPoints;
					}
				}
				if (contexts.empty())
				{
					pendingFirstPass = segment.firstPass;
				}
				contexts.push_back(segment.context);
				pendingPassCount = static_cast<uint16_t>(pendingPassCount + segment.passCount);
				++segmentCursor;
			}
			ZEN_ASSERT(waitedPoints == batch.waitPoints.size()); // 待ち点は必ず区間境界(フェーズ 1)
			if (mergeEpilogue && batchIndex + 1u == _batches.size())
			{
				ZEN_ASSERT(!contexts.empty()); // 空バッチでも区間は最低 1 つある(フェーズ1)
				recordEpilogue(*contexts.back());
			}
			else if (!mergeEpilogue && hasEpilogue)
			{
				ZEN_ASSERT(!contexts.empty());
				if (batchIndex == lastGraphicsBatch)
				{
					recordLane(*contexts.back(), EpilogueLane::AfterGraphics, /*afterJoin*/ false);
				}
				if (batchIndex == lastComputeBatch)
				{
					recordLane(*contexts.back(), EpilogueLane::AfterCompute, /*afterJoin*/ false);
				}
			}
			submitPending(); // 最後の区間 = batch.syncPoint はこの値

			if (batch.queue == rhi::CommandQueueType::Graphics)
			{
				lastGraphicsSync = batch.syncPoint;
			}
		}

		rhi::CommandQueue& graphicsQueue{ _device.GetQueue(rhi::CommandQueueType::Graphics) };

		if (needsJoinedEpilogue)
		{
			// 合流後に残ったエピローグ(ヘッダの AfterAll + タイムスタンプ解決)をグラフィックスキューの最終サブミットとして発行する。
			if (needsJoin)
			{
				graphicsQueue.WaitGpu(_batches[lastComputeBatch].syncPoint);
				_executeEvents.push_back(ExecuteEvent{ .kind = ExecuteEvent::Kind::WaitGpu, .waitBatch = lastComputeBatch });
			}

			rhi::CommandContext* commandContext{ _device.AcquireContext(rhi::CommandQueueType::Graphics) };
			recordLane(*commandContext, EpilogueLane::AfterAll, /*afterJoin*/ needsJoin);
			if (graphicsLaneDeferred)
			{
				// グラフィックスのバッチが無いグラフ = このグラフでは使われていない import の復帰(前のグラフの使用とは同期が要る)。
				recordLane(*commandContext, EpilogueLane::AfterGraphics, /*afterJoin*/ false);
			}
			if (_profiler)
			{
				_device.ResolveTimestamps(*commandContext); // 全キューのタイムスタンプ(合流待ちで読み取り可能)
			}

			rhi::CommandContext* contexts[]{ commandContext };
			{
				ZEN_PROFILE_ZONE_NAMED("Queue::Submit(Graphics)");
				lastGraphicsSync = graphicsQueue.Submit(contexts);
				_executeEvents.push_back(ExecuteEvent{ .kind = ExecuteEvent::Kind::Submit }); // エピローグ(batchIndex = 0xFFFF)
			}
		}
		else if (needsJoin)
		{
			// フレームジョイン: 以降のグラフィックス投入(次フレームを含む)がコンピュート完了後になる。
			// これによりフレームを跨ぐメモリエイリアスもグラフィックスタイムライン上で安全になる。
			graphicsQueue.WaitGpu(_batches[lastComputeBatch].syncPoint);
			_executeEvents.push_back(ExecuteEvent{ .kind = ExecuteEvent::Kind::WaitGpu, .waitBatch = lastComputeBatch });
			// **合成 SyncPoint**: 戻り値はコンピュート完了も含まなければならない(呼び出し側の WaitCpu /
			// readback / リソース再利用が「グラフ全体の完了」を意味する契約)。WaitGpu だけでは戻り値の
			// フェンス値が末尾コンピュートより前を指す = 末尾が async のグラフで CPU が早すぎる。
			// 空コンテキストを Submit して、待機後にシグナルされるフェンス値を返す。
			rhi::CommandContext* joinContext{ _device.AcquireContext(rhi::CommandQueueType::Graphics) };
			rhi::CommandContext* contexts[]{ joinContext };
			lastGraphicsSync = graphicsQueue.Submit(contexts);
			_executeEvents.push_back(ExecuteEvent{ .kind = ExecuteEvent::Kind::Submit }); // 合流(batchIndex = 0xFFFF)
		}
		// needsJoin が偽 = コンピュートは既にグラフィックスバッチが待っている(lastGraphicsSync がその完了を含む)。

		ReleaseTransients();
		_lifecycle = Lifecycle::Executed;

		// 提出後 commit(履歴テクスチャのパリティ確定等)。Compile だけで破棄されたグラフでは走らない。
		for (PostExecuteCallback& callback : _postExecute)
		{
			callback(*this);
		}
		_postExecute.clear();
		return lastGraphicsSync;
	}

	bool RenderGraph::WasWritten(const RGTextureHandle handle) const
	{
		ZEN_EXPECTS(_lifecycle == Lifecycle::Compiled || _lifecycle == Lifecycle::Executed);
		if (!handle.IsValid() || handle.index >= _textures.size())
		{
			return false;
		}
		const TextureRecord& record{ _textures[handle.index] };
		// バージョン 0 は初期状態(import 内容)。1 以降は書き手が切った版で、その生産者が cull されていなければ書かれる。
		for (size_t version{ 1 }; version < record.versions.size(); ++version)
		{
			const uint16_t producer{ record.versions[version].producerPassIndex };
			if (producer < _passes.size() && !_passes[producer]->IsCulled())
			{
				return true;
			}
		}
		return false;
	}

	void RenderGraph::RecordSegment(Batch& batch, uint16_t firstPass, uint16_t passCount,
		rhi::CommandContext& context, bool emitHandoff)
	{
		ZEN_PROFILE_ZONE_NAMED("RenderGraph::RecordSegment");

		for (uint16_t i{ 0 }; i < passCount; ++i)
		{
			const uint16_t passIndex{ batch.passIndices[firstPass + i] };
			ExecutePass(*_passes[passIndex], context);
		}

		if (emitHandoff)
		{
			// 後続の非同期バッチへの引き渡し遷移(このバッチのSignal前に完了する)。
			if (!batch.handoffTextureBarriers.empty())
			{
				context.TextureLayoutBarrier(Span{ batch.handoffTextureBarriers.data(), batch.handoffTextureBarriers.size() });
			}
			if (batch.hasHandoffGlobalBarrier)
			{
				context.Barrier(batch.handoffGlobalBarrier);
			}
		}
	}

	void RenderGraph::MaterializeViews()
	{
		ZEN_PROFILE_ZONE_NAMED("RenderGraph::MaterializeViews");

		// 宣言済みの全ビューを単一スレッドでデバイスへ実体化しておく(SRV/UAV=bindless index、
		// RTV/DSV=CPU descriptor)。並列コマンド記録の前提(Execute 冒頭・fork 前に呼ぶ)。
		// 副次効果として実行中の生成ヒッチも消える。culled パス専用のビュー(physical 未確保)はスキップ。
		for (const TextureViewRecord& record : _textureViews)
		{
			const rhi::TextureHandle physical{ _textures[record.textureIndex].physical };
			if (!physical.IsValid())
			{
				continue; // culled(実体化されていない)
			}

			rhi::TextureViewDesc viewDesc{};
			viewDesc.dimension = record.dimension;
			viewDesc.baseMip = static_cast<uint8_t>(record.baseMip);
			viewDesc.mipCount = static_cast<uint8_t>(record.mipCount);
			viewDesc.firstSlice = record.baseSlice;
			viewDesc.sliceCount = record.sliceCount;
			// グラフの slice ドメイン全域は既定(0 = 残り全部)へ翻訳する(registry の解決と同一規則)。
			if (record.baseSlice == 0 && record.sliceCount == _textures[record.textureIndex].SliceCount())
			{
				viewDesc.sliceCount = 0;
			}

			switch (record.type)
			{
			case RGViewType::Srv:
				// ShaderResource usage の無いテクスチャ(CopyDst/CopySrc の追跡だけに SRV ビューを使う
				// 部分領域コピー等)は記述子を作れない=作らない(ビューは範囲指定にしか使われない)。
				if (!EnumContainsFlags(_textures[record.textureIndex].desc.usage, rhi::TextureUsage::ShaderResource))
				{
					break;
				}
				viewDesc.colorSpace = record.colorSpace;
				(void)_device.GetSrvIndex(physical, viewDesc);
				break;
			case RGViewType::Uav:
				(void)_device.GetUavIndex(physical, viewDesc);
				break;
			case RGViewType::Rtv:
				(void)_device.GetRtvDescriptor(physical, static_cast<uint8_t>(record.baseMip),
					record.baseSlice, record.sliceCount);
				break;
			case RGViewType::Dsv:
				// readOnly は使用パス側の属性のため両方温める(生成は冪等・低コスト)。
				(void)_device.GetDsvDescriptor(physical, static_cast<uint8_t>(record.baseMip),
					record.baseSlice, record.sliceCount, false);
				(void)_device.GetDsvDescriptor(physical, static_cast<uint8_t>(record.baseMip),
					record.baseSlice, record.sliceCount, true);
				break;
			default:
				break;
			}
		}
	}

	void RenderGraph::ExecutePass(RenderGraphPass& pass, rhi::CommandContext& commandContext)
	{
		// CPUゾーン(パス名で命名)。GPU側は BeginEvent/EndEvent(下)でPIX/Tracyに出る。
		[[maybe_unused]] const char* zoneName{ pass._name ? AsChar(pass._name) : "<unnamed pass>" };
		ZEN_PROFILE_ZONE();
		ZEN_PROFILE_ZONE_NAME(zoneName, std::strlen(zoneName));
		const PassConstantsCapture::CurrentPassScope passConstantsScope{ pass._name }; // 切り分け用の定数の書き出しが記録するパス名(このスレッド)

		// パス境界のGPUタイムスタンプ(バリアのコストもパスに含めて計測する)。
		uint32_t beginTimestamp{ 0 };
		if (_profiler)
		{
			beginTimestamp = _device.AllocateTimestamp();
			commandContext.WriteTimestamp(beginTimestamp);
		}

		if (!pass._splitEndTextureBarriers.empty())
		{
			commandContext.TextureLayoutBarrierEnd(Span{ pass._splitEndTextureBarriers.data(), pass._splitEndTextureBarriers.size() });
		}
		if (!pass._compiledTextureBarriers.empty())
		{
			commandContext.TextureLayoutBarrier(Span{ pass._compiledTextureBarriers.data(), pass._compiledTextureBarriers.size() });
		}
		if (pass._hasGlobalBarrier)
		{
			commandContext.Barrier(pass._compiledGlobalBarrier);
		}

		// PIXの区間名 兼 TracyのGPUゾーン(パス粒度)。実行時に選ばれたバックエンドへ落ちる(排他)。
		// BeginRendering〜EndRenderingを内側に含めるため、TracyのResolveQueryDataはレンダーパス外で走る。
		{
			ZEN_GPU_EVENT(commandContext, pass._name);

			if (pass._type == RGPassType::Raster)
			{
				rhi::RenderingInfo renderingInfo{};
				renderingInfo.numColorAttachments = pass._numColorAttachments;
				for (uint32_t i{ 0 }; i < pass._numColorAttachments; ++i)
				{
					const RenderGraphPass::ColorAttachment& attachment{ pass._colorAttachments[i] };
					const TextureViewRecord& view{ _textureViews[attachment.viewIndex] };
					renderingInfo.colorAttachments[i] = rhi::RenderingInfo::ColorAttachment
					{
						.texture = _textures[view.textureIndex].physical,
						.mipLevel = static_cast<uint8_t>(view.baseMip),
						.firstSlice = view.baseSlice,
						.sliceCount = view.sliceCount,
						.action = attachment.action,
						.clearColor = attachment.clearColor
					};
				}
				if (pass._depthAttachment.IsValid())
				{
					const TextureViewRecord& view{ _textureViews[pass._depthAttachment.viewIndex] };
					renderingInfo.depthStencil = rhi::RenderingInfo::DepthStencilAttachment
					{
						.texture = _textures[view.textureIndex].physical,
						.mipLevel = static_cast<uint8_t>(view.baseMip),
						.firstSlice = view.baseSlice,
						.sliceCount = view.sliceCount,
						.depthAction = pass._depthAttachment.action,
						.clearDepth = pass._depthAttachment.clearDepth,
						.clearStencil = pass._depthAttachment.clearStencil,
						.readOnly = pass._depthAttachment.readOnly
					};
				}

				commandContext.BeginRendering(renderingInfo);
				RenderGraphRegistry registry{ *this };
				pass._executor->Execute(registry, commandContext);
				commandContext.EndRendering();
			}
			else
			{
				RenderGraphRegistry registry{ *this };
				pass._executor->Execute(registry, commandContext);
			}
		}

		// 遷移先パスから遠い遷移は、ここでSplit Barrierを開始しておく。
		if (!pass._splitBeginTextureBarriers.empty())
		{
			commandContext.TextureLayoutBarrierBegin(Span{ pass._splitBeginTextureBarriers.data(), pass._splitBeginTextureBarriers.size() });
		}

		if (_profiler)
		{
			const uint32_t endTimestamp{ _device.AllocateTimestamp() };
			commandContext.WriteTimestamp(endTimestamp);
			// フレーム内予算満杯(InvalidTimestampIndex)のパスは記録しない(このパスの計測だけ欠ける)。
			if (beginTimestamp != rhi::InvalidTimestampIndex && endTimestamp != rhi::InvalidTimestampIndex)
			{
				_profiler->RecordPassRange(pass._name,
					pass._asyncCompute ? rhi::CommandQueueType::Compute : rhi::CommandQueueType::Graphics,
					beginTimestamp, endTimestamp);
			}
		}
	}

	void RenderGraph::ReleaseTransients()
	{
		// 通常、テクスチャのメモリは Compile 中の最後の使用パスで解放される。
		// 途中終了にも耐えるよう、残存する割り当てがあればここで回収する。
		for (TextureRecord& record : _textures)
		{
			if (record.acquiredFromPool && record.poolAllocationId != InvalidPoolAllocationId)
			{
				_pool.ReleaseTexture(record.poolAllocationId, record.state.accessUnion);
				record.poolAllocationId = InvalidPoolAllocationId;
			}
		}

		for (BufferRecord& record : _buffers)
		{
			if (record.acquiredFromPool)
			{
				_pool.ReleaseBuffer(record.physical, record.state.currentAccess);
				record.acquiredFromPool = false;
			}
		}
	}
}
