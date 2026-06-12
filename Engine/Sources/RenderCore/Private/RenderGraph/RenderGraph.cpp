#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/AssertionMacros.h>
#include <span>

namespace zen
{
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

	rhi::BufferHandle RenderGraphRegistry::GetBuffer(RGBufferHandle handle) const
	{
		ZEN_EXPECTS(handle.index < _renderGraph._buffers.size());
		const rhi::BufferHandle physical{ _renderGraph._buffers[handle.index].physical };
		ZEN_ASSERT(physical.IsValid());
		return physical;
	}

	const rhi::TextureDesc& RenderGraphRegistry::GetTextureDesc(RGTextureHandle handle) const
	{
		ZEN_EXPECTS(handle.index < _renderGraph._textures.size());
		return _renderGraph._textures[handle.index].desc;
	}

	//----------------------------------------------------------------------
	// RenderGraphBuilder
	//----------------------------------------------------------------------

	RGTextureHandle RenderGraphBuilder::Read(RGTextureHandle handle, rhi::PipelineAccess access)
	{
		auto& record{ _renderGraph._textures[handle.index] };
		// 古いバージョンの読み取りは、その内容が既に上書きされているため不正。
		ZEN_EXPECTS(handle.version == record.latestVersion);

		RenderGraph::VersionInfo& version{ record.versions[handle.version] };
		++version.readerCount;
		version.readUnion |= access;

		_pass._textureAccesses.push_back({ handle, access, false });
		return handle;
	}

	RGBufferHandle RenderGraphBuilder::Read(RGBufferHandle handle, rhi::PipelineAccess access)
	{
		auto& record{ _renderGraph._buffers[handle.index] };
		ZEN_EXPECTS(handle.version == record.latestVersion);

		RenderGraph::VersionInfo& version{ record.versions[handle.version] };
		++version.readerCount;
		version.readUnion |= access;

		_pass._bufferAccesses.push_back({ handle, access, false });
		return handle;
	}

	RGTextureHandle RenderGraphBuilder::Write(RGTextureHandle handle, rhi::PipelineAccess access)
	{
		auto& record{ _renderGraph._textures[handle.index] };
		ZEN_EXPECTS(handle.version == record.latestVersion);

		// Read-Modify-Write: 直前バージョンの生産者をカリングから保護する。
		++record.versions[handle.version].readerCount;

		++record.latestVersion;
		RenderGraph::VersionInfo newVersion{};
		newVersion.producerPassIndex = _passIndex;
		record.versions.push_back(newVersion);

		// インポートリソースへの書き込みは外部から観測されるため、サイドエフェクト扱い。
		if (record.imported)
		{
			_pass._hasSideEffect = true;
		}

		const RGTextureHandle newHandle{ .index = handle.index, .version = record.latestVersion };
		_pass._textureAccesses.push_back({ newHandle, access, true });
		return newHandle;
	}

	RGBufferHandle RenderGraphBuilder::Write(RGBufferHandle handle, rhi::PipelineAccess access)
	{
		auto& record{ _renderGraph._buffers[handle.index] };
		ZEN_EXPECTS(handle.version == record.latestVersion);

		++record.versions[handle.version].readerCount;

		++record.latestVersion;
		RenderGraph::VersionInfo newVersion{};
		newVersion.producerPassIndex = _passIndex;
		record.versions.push_back(newVersion);

		if (record.imported)
		{
			_pass._hasSideEffect = true;
		}

		const RGBufferHandle newHandle{ .index = handle.index, .version = record.latestVersion };
		_pass._bufferAccesses.push_back({ newHandle, access, true });
		return newHandle;
	}

	RGTextureHandle RenderGraphBuilder::UseColorTarget(RGTextureHandle handle, rhi::RenderTargetAction action, const LinearColor& clearColor, uint8_t mipLevel)
	{
		ZEN_EXPECTS(_pass._type == RGPassType::Raster);
		ZEN_EXPECTS(_pass._numColorAttachments < rhi::MaxColorAttachments);

		const RGTextureHandle newHandle{ Write(handle, rhi::PipelineAccess::Rtv) };
		_pass._colorAttachments[_pass._numColorAttachments++] = RenderGraphPass::ColorAttachment
		{
			.texture = newHandle,
			.mipLevel = mipLevel,
			.action = action,
			.clearColor = clearColor
		};
		return newHandle;
	}

	RGTextureHandle RenderGraphBuilder::UseDepthTarget(RGTextureHandle handle, rhi::DepthStencilTargetAction action, float clearDepth, bool readOnly)
	{
		ZEN_EXPECTS(_pass._type == RGPassType::Raster);
		ZEN_EXPECTS(!_pass._depthAttachment.texture.IsValid());

		const RGTextureHandle resultHandle{ readOnly
			? Read(handle, rhi::PipelineAccess::DsvRead)
			: Write(handle, rhi::PipelineAccess::DsvWrite) };

		_pass._depthAttachment = RenderGraphPass::DepthAttachment
		{
			.texture = resultHandle,
			.action = action,
			.clearDepth = clearDepth
		};
		return resultHandle;
	}

	//----------------------------------------------------------------------
	// RenderGraph
	//----------------------------------------------------------------------

	RenderGraph::RenderGraph(rhi::Device& device, RenderGraphResourcePool& pool)
		: _device{ device }
		, _pool{ pool }
	{
	}

	RGTextureHandle RenderGraph::CreateTexture(const char* name, const rhi::TextureDesc& desc)
	{
		const uint16_t index{ static_cast<uint16_t>(_textures.size()) };
		TextureRecord& record{ _textures.emplace_back(_allocator) };
		record.name = name;
		record.desc = desc;
		record.versions.emplace_back(); // バージョン0 = 初期状態(未定義の内容)。
		return RGTextureHandle{ .index = index, .version = 0 };
	}

	RGTextureHandle RenderGraph::ImportTexture(const char* name, rhi::TextureHandle texture, const rhi::TextureDesc& desc,
		rhi::PipelineAccess currentAccess, rhi::PipelineAccess finalAccess)
	{
		ZEN_EXPECTS(texture.IsValid());
		const uint16_t index{ static_cast<uint16_t>(_textures.size()) };
		TextureRecord& record{ _textures.emplace_back(_allocator) };
		record.name = name;
		record.desc = desc;
		record.physical = texture;
		record.currentAccess = currentAccess;
		record.importedFinalAccess = finalAccess;
		record.imported = true;
		record.versions.emplace_back();
		return RGTextureHandle{ .index = index, .version = 0 };
	}

	RGBufferHandle RenderGraph::CreateBuffer(const char* name, const rhi::BufferDesc& desc)
	{
		const uint16_t index{ static_cast<uint16_t>(_buffers.size()) };
		BufferRecord& record{ _buffers.emplace_back(_allocator) };
		record.name = name;
		record.desc = desc;
		record.versions.emplace_back();
		return RGBufferHandle{ .index = index, .version = 0 };
	}

	RGBufferHandle RenderGraph::ImportBuffer(const char* name, rhi::BufferHandle buffer, const rhi::BufferDesc& desc,
		rhi::PipelineAccess currentAccess, rhi::PipelineAccess finalAccess)
	{
		ZEN_EXPECTS(buffer.IsValid());
		const uint16_t index{ static_cast<uint16_t>(_buffers.size()) };
		BufferRecord& record{ _buffers.emplace_back(_allocator) };
		record.name = name;
		record.desc = desc;
		record.physical = buffer;
		record.currentAccess = currentAccess;
		record.importedFinalAccess = finalAccess;
		record.imported = true;
		record.versions.emplace_back();
		return RGBufferHandle{ .index = index, .version = 0 };
	}

	void RenderGraph::Compile()
	{
		ZEN_EXPECTS(!_compiled);
		CullPasses();
		CompileBarriers();
		_compiled = true;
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
					if (access.write && _textures[access.handle.index].versions[access.handle.version].readerCount > 0)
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
					if (access.write && _buffers[access.handle.index].versions[access.handle.version].readerCount > 0)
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

			// このパスの読み取り(Writeの暗黙RMW読み取りは1つ前のバージョン)を取り消す。
			for (const RenderGraphPass::TextureAccess& access : pass._textureAccesses)
			{
				const uint16_t readVersion{ static_cast<uint16_t>(access.write ? access.handle.version - 1 : access.handle.version) };
				--_textures[access.handle.index].versions[readVersion].readerCount;
			}
			for (const RenderGraphPass::BufferAccess& access : pass._bufferAccesses)
			{
				const uint16_t readVersion{ static_cast<uint16_t>(access.write ? access.handle.version - 1 : access.handle.version) };
				--_buffers[access.handle.index].versions[readVersion].readerCount;
			}
		}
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

	void RenderGraph::AddTransition(RenderGraphPass& pass, rhi::TextureHandle physical, rhi::PipelineAccess before, rhi::PipelineAccess after)
	{
		if (rhi::GetTextureLayoutClass(before) != rhi::GetTextureLayoutClass(after))
		{
			pass._compiledTextureBarriers.push_back(rhi::TextureBarrier
				{
					.texture = physical,
					.before = before,
					.after = after
				});
		}
		else
		{
			AddGlobalTransition(pass, before, after);
		}
	}

	void RenderGraph::CompileBarriers()
	{
		for (RenderGraphPass* passPtr : _passes)
		{
			RenderGraphPass& pass{ *passPtr };
			if (pass._culled)
			{
				continue;
			}

			for (const RenderGraphPass::TextureAccess& access : pass._textureAccesses)
			{
				TextureRecord& record{ _textures[access.handle.index] };

				// 最初の使用ならプールから物理リソースを取得する(Devirtualize)。
				if (!record.physical.IsValid())
				{
					const RenderGraphResourcePool::AcquiredTexture acquired{ _pool.AcquireTexture(record.desc, record.name) };
					record.physical = acquired.handle;
					record.currentAccess = acquired.lastAccess;
					record.acquiredFromPool = true;
				}

				if (access.write)
				{
					// ラスタ出力同士(RTV/DSV)はハードウェアが順序を保証するため、同一アクセスの連続書き込みにバリアは不要。
					const bool orderedByRop{ record.currentAccess == access.access
						&& (access.access == rhi::PipelineAccess::Rtv || access.access == rhi::PipelineAccess::DsvWrite) };
					if (!orderedByRop)
					{
						AddTransition(pass, record.physical, record.currentAccess, access.access);
					}
					record.currentAccess = access.access;
				}
				else
				{
					// 読み取りは「このバージョンを読む全パスの和集合」へ最初の読み取りで一括遷移する。
					VersionInfo& version{ record.versions[access.handle.version] };
					if (!version.readTransitionDone)
					{
						if (record.currentAccess != version.readUnion)
						{
							AddTransition(pass, record.physical, record.currentAccess, version.readUnion);
						}
						record.currentAccess = version.readUnion;
						version.readTransitionDone = true;
					}
				}
			}

			for (const RenderGraphPass::BufferAccess& access : pass._bufferAccesses)
			{
				BufferRecord& record{ _buffers[access.handle.index] };

				if (!record.physical.IsValid())
				{
					const RenderGraphResourcePool::AcquiredBuffer acquired{ _pool.AcquireBuffer(record.desc, record.name) };
					record.physical = acquired.handle;
					record.currentAccess = acquired.lastAccess;
					record.acquiredFromPool = true;
				}

				if (access.write)
				{
					AddGlobalTransition(pass, record.currentAccess, access.access);
					record.currentAccess = access.access;
				}
				else
				{
					VersionInfo& version{ record.versions[access.handle.version] };
					if (!version.readTransitionDone)
					{
						if (record.currentAccess != version.readUnion)
						{
							AddGlobalTransition(pass, record.currentAccess, version.readUnion);
						}
						record.currentAccess = version.readUnion;
						version.readTransitionDone = true;
					}
				}
			}
		}

		// インポートリソースを宣言されたfinalAccessへ遷移させる終端バリア。
		for (TextureRecord& record : _textures)
		{
			if (!record.imported
				|| record.importedFinalAccess == rhi::PipelineAccess::Undefined
				|| record.currentAccess == record.importedFinalAccess)
			{
				continue;
			}

			if (rhi::GetTextureLayoutClass(record.currentAccess) != rhi::GetTextureLayoutClass(record.importedFinalAccess))
			{
				_epilogueTextureBarriers.push_back(rhi::TextureBarrier
					{
						.texture = record.physical,
						.before = record.currentAccess,
						.after = record.importedFinalAccess
					});
			}
			else if (record.currentAccess != rhi::PipelineAccess::Undefined)
			{
				_epilogueGlobalBarrier.before |= record.currentAccess;
				_epilogueGlobalBarrier.after |= record.importedFinalAccess;
				_hasEpilogueGlobalBarrier = true;
			}
			record.currentAccess = record.importedFinalAccess;
		}

		for (BufferRecord& record : _buffers)
		{
			if (!record.imported
				|| record.importedFinalAccess == rhi::PipelineAccess::Undefined
				|| record.currentAccess == record.importedFinalAccess
				|| record.currentAccess == rhi::PipelineAccess::Undefined)
			{
				continue;
			}
			_epilogueGlobalBarrier.before |= record.currentAccess;
			_epilogueGlobalBarrier.after |= record.importedFinalAccess;
			_hasEpilogueGlobalBarrier = true;
			record.currentAccess = record.importedFinalAccess;
		}
	}

	void RenderGraph::Execute(rhi::CommandContext& commandContext)
	{
		ZEN_EXPECTS(_compiled);

		for (RenderGraphPass* pass : _passes)
		{
			if (!pass->_culled)
			{
				ExecutePass(*pass, commandContext);
			}
		}

		if (!_epilogueTextureBarriers.empty())
		{
			commandContext.TextureLayoutBarrier(std::span{ _epilogueTextureBarriers.data(), _epilogueTextureBarriers.size() });
		}
		if (_hasEpilogueGlobalBarrier)
		{
			commandContext.Barrier(_epilogueGlobalBarrier);
		}

		ReleaseTransients();
	}

	void RenderGraph::ExecutePass(RenderGraphPass& pass, rhi::CommandContext& commandContext)
	{
		if (!pass._compiledTextureBarriers.empty())
		{
			commandContext.TextureLayoutBarrier(std::span{ pass._compiledTextureBarriers.data(), pass._compiledTextureBarriers.size() });
		}
		if (pass._hasGlobalBarrier)
		{
			commandContext.Barrier(pass._compiledGlobalBarrier);
		}

		commandContext.BeginEvent(pass._name);

		if (pass._type == RGPassType::Raster)
		{
			rhi::RenderingInfo renderingInfo{};
			renderingInfo.numColorAttachments = pass._numColorAttachments;
			for (uint32_t i{ 0 }; i < pass._numColorAttachments; ++i)
			{
				const RenderGraphPass::ColorAttachment& attachment{ pass._colorAttachments[i] };
				renderingInfo.colorAttachments[i] = rhi::RenderingInfo::ColorAttachment
				{
					.texture = _textures[attachment.texture.index].physical,
					.mipLevel = attachment.mipLevel,
					.action = attachment.action,
					.clearColor = attachment.clearColor
				};
			}
			if (pass._depthAttachment.texture.IsValid())
			{
				renderingInfo.depthStencil = rhi::RenderingInfo::DepthStencilAttachment
				{
					.texture = _textures[pass._depthAttachment.texture.index].physical,
					.depthAction = pass._depthAttachment.action,
					.clearDepth = pass._depthAttachment.clearDepth,
					.clearStencil = pass._depthAttachment.clearStencil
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

		commandContext.EndEvent();
	}

	void RenderGraph::ReleaseTransients()
	{
		for (TextureRecord& record : _textures)
		{
			if (record.acquiredFromPool)
			{
				_pool.ReleaseTexture(record.physical, record.currentAccess);
				record.acquiredFromPool = false;
			}
		}
		for (BufferRecord& record : _buffers)
		{
			if (record.acquiredFromPool)
			{
				_pool.ReleaseBuffer(record.physical, record.currentAccess);
				record.acquiredFromPool = false;
			}
		}
	}
}
