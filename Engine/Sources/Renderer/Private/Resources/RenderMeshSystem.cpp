#include <ZnRenderer/RenderMeshSystem.h>
#include <ZnRenderer/MeshStreamer.h>
#include <ZnCore/Console/Console.h>
#include <ZnCore/Logging/Log.h>
#include <ZnRenderer/RenderSceneWriteGate.h>
#include <ZnRenderer/StaticMeshRenderResource.h>
#include <ZnRenderer/SkinnedMeshRenderResource.h>
#include <ZnMeshCook/RenderMesh.h>
#include <ZnMeshCook/SkinnedMesh.h>
#include <ZnRhi/Rhi.h>
#include <algorithm>
#include <cstddef>
#include <utility>

namespace zen
{
	ZEN_DEFINE_LOG_CATEGORY_STATIC(LogRenderMesh, Info, All);

	namespace
	{
		// メッシュのページストリーミングの大きさ(起動時に読む。Docs/Design/MeshStreaming.md §9)。
		CVarInt GCVarMeshStreamingRootPoolMB(u8"r.MeshStreaming.RootPoolMB", 64,
			u8"ページ化メッシュの根ブロック(常に常駐)の領域(MB。起動時のみ)。足りないメッシュは登録に失敗して描かれない");
		CVarInt GCVarMeshStreamingPagePoolMB(u8"r.MeshStreaming.PagePoolMB", 256,
			u8"ページ化メッシュの細部のページの領域(MB。起動時のみ。根 + ページで 512 MB まで)");
		CVarInt GCVarMeshStreamingEvictGrace(u8"r.MeshStreaming.EvictGraceFrames", 30,
			u8"最後に使ってから追い出しを許すまでのフレーム数(起動時のみ)");
		CVarInt GCVarMeshStreamingWantTimeout(u8"r.MeshStreaming.WantTimeoutFrames", 8,
			u8"要求がこのフレーム数来なければ読み込み待ちを取り消す(起動時のみ。読み戻しの遅れより長くする)");
		CVarInt GCVarMeshStreamingRequestCapacity(u8"r.MeshStreaming.RequestCapacity", 16384,
			u8"ビューごとの要求リストの容量(起動時のみ)");

		[[nodiscard]] MeshStreamer::Config MakeStreamerConfig()
		{
			MeshStreamer::Config config{};
			config.rootPoolBytes = static_cast<uint64_t>((std::max)(GCVarMeshStreamingRootPoolMB.Get(), 1)) << 20;
			config.pagePoolBytes = static_cast<uint64_t>((std::max)(GCVarMeshStreamingPagePoolMB.Get(), 1)) << 20;
			config.evictGraceFrames = static_cast<uint32_t>((std::max)(GCVarMeshStreamingEvictGrace.Get(), 0));
			config.wantTimeoutFrames = static_cast<uint32_t>((std::max)(GCVarMeshStreamingWantTimeout.Get(), 1));
			config.requestCapacity = static_cast<uint32_t>((std::max)(GCVarMeshStreamingRequestCapacity.Get(), 64));
			return config;
		}
	}

	namespace
	{
		// 準備の予算(§7-6): 1 フレームに GPU 実体を作る件数の上限。時間ではなく件数で置く(読み込みの順が同じなら結果が再現する)。
		// 0 = 無制限(要求の次の描画フレームで全部作る)。
		CVarInt GCVarMeshPrepareMaxPerFrame{ u8"r.AssetPrep.MaxMeshesPerFrame", 0,
			u8"1 フレームに準備(GPU 実体の生成)するメッシュの数の上限(0 = 無制限)" };
	}

	RenderMeshSystem::RenderMeshSystem(rhi::Device& device, GpuUploadManager& uploads)
		: _device{ device }
		, _uploads{ uploads }
		, _streamer{ std::make_unique<MeshStreamer>(device, MakeStreamerConfig()) }
	{
	}

	void RenderMeshSystem::BeginFrame()
	{
		// 準備待ちの GPU 実体を作る(ゲーム側の同期点の外。転送は、このフレームの描画より前の submit に乗る)。
		ProcessPreparations(static_cast<uint32_t>((std::max)(GCVarMeshPrepareMaxPerFrame.Get(), 0)));
		_streamer->BeginFrame();
	}

	const StaticMeshRenderResource* RenderMeshSystem::Find(const RenderAssetKey& key) const noexcept
	{
		const auto it{ _meshes.find(key) };
		return it != _meshes.end() ? it->second.get() : nullptr;
	}

	void RenderMeshSystem::EnqueuePreparation(PrepareRequest request)
	{
		_pendingPreparations.push_back(std::move(request));
	}

	void RenderMeshSystem::EnqueueSkinnedPreparation(SkinnedPrepareRequest request)
	{
		_pendingSkinnedPreparations.push_back(std::move(request));
	}

	void RenderMeshSystem::ProcessPreparations(const uint32_t maxCount)
	{
		// 予算(件数)は静的メッシュとスキンメッシュで共有する。静的メッシュが先。
		const size_t staticCount{ maxCount == 0 ? _pendingPreparations.size()
			: (std::min)(_pendingPreparations.size(), static_cast<size_t>(maxCount)) };
		const size_t remaining{ maxCount == 0 ? _pendingSkinnedPreparations.size() : static_cast<size_t>(maxCount) - staticCount };
		const size_t skinnedCount{ (std::min)(_pendingSkinnedPreparations.size(), remaining) };
		for (size_t i{ 0 }; i < skinnedCount; ++i)
		{
			const SkinnedPrepareRequest& request{ _pendingSkinnedPreparations[i] };
			const SkinnedMeshRenderResource* const resource{ request.data != nullptr
				? ResolveSkinned(request.key, *request.data, request.lods) : nullptr };
			_preparationResults.push_back(PrepareResult{ request.key, resource != nullptr, /*skinned=*/true });
		}
		_pendingSkinnedPreparations.erase(_pendingSkinnedPreparations.begin(),
			_pendingSkinnedPreparations.begin() + static_cast<std::ptrdiff_t>(skinnedCount));
		if (_pendingPreparations.empty())
		{
			return;
		}
		const size_t count{ staticCount };
		for (size_t i{ 0 }; i < count; ++i)
		{
			PrepareRequest& request{ _pendingPreparations[i] };
			// 同じキーの要求が複数あってもよい(別の scene の結線が同じ資産を頼んだ): 2 件目以降は既存を引くだけ。
			const StaticMeshRenderResource* const resource{ request.data != nullptr
				? Resolve(request.key, *request.data, std::move(request.pageSource)) : nullptr };
			_preparationResults.push_back(PrepareResult{ request.key, resource != nullptr });
		}
		_pendingPreparations.erase(_pendingPreparations.begin(), _pendingPreparations.begin() + static_cast<std::ptrdiff_t>(count));
	}

	void RenderMeshSystem::TakePreparationResults(std::vector<PrepareResult>& out)
	{
		out.insert(out.end(), _preparationResults.begin(), _preparationResults.end());
		_preparationResults.clear();
	}

	RenderMeshSystem::~RenderMeshSystem()
	{
		// 生存分も含めて解放(RenderSystem 破棄時=device より先)。
		DrainRetired();
		for (auto& [mesh, entry] : _blas)
		{
			ResetBlas(entry);
		}
		_blas.clear();
		for (auto& [key, mesh] : _meshes)
		{
			if (mesh) { mesh->Destroy(_device); }
		}
		_meshes.clear();
		for (auto& [key, mesh] : _skinned)
		{
			if (mesh) { mesh->Destroy(_device); }
		}
		_skinned.clear();
		_streamer.reset(); // ページ化メッシュの登録を外した後(device より先)
	}

	const StaticMeshRenderResource* RenderMeshSystem::Resolve(
		const RenderAssetKey& key, const RenderMeshView& data, std::shared_ptr<IMeshPageSource> pageSource)
	{
		if (const auto it{ _meshes.find(key) }; it != _meshes.end())
		{
			return it->second.get();
		}
		if (data.streaming.paged)
		{
			if (data.streaming.rootBlock.empty() || data.streaming.fallbackIndices.empty())
			{
				// CPU の描画データが無い(GPU 化の後に解放済み)= 未解決。全体常駐のメッシュの vertices.empty() と同じ扱いで、
				// 失敗として記録しない。例: 再登録(ホットリロード)で GPU 実体は全世代 retire 済み・新しい世代が Ready になるまで
				// ResourceManager が旧世代(解放済み)を返す間。新しい世代の Ready で別のキーとして解決される。
				return nullptr;
			}
			if (_failedPaged.contains(key))
			{
				return nullptr; // 登録に失敗済み(プール不足等。繰り返しても同じ)
			}
			std::string error;
			auto resource{ std::make_unique<StaticMeshRenderResource>(StaticMeshRenderResource::CreatePaged(
				_device, _uploads, *_streamer, data, std::move(pageSource), &error, u8"StaticMeshPaged")) };
			if (!resource->IsValid())
			{
				_failedPaged.emplace(key, true);
				const std::u8string reason{ error.begin(), error.end() };
				ZEN_LOG(LogRenderMesh, Error, u8"ページ化メッシュを登録できません(描かれません): {Reason}", reason.c_str());
				return nullptr;
			}
			resource->SetAssetId(key.id);
			RenderSceneWriteGate::NoteSharedServiceUse(u8"RenderMeshSystem::Resolve(paged)");
			return _meshes.emplace(key, std::move(resource)).first->second.get();
		}
		if (data.vertices.empty() && data.packedVertexStream.empty())
		{
			return nullptr; // CPU データ無し(復号失敗/未ロード)= 未解決
		}
		auto resource{ std::make_unique<StaticMeshRenderResource>(
			StaticMeshRenderResource::Create(_device, _uploads, data, u8"StaticMesh")) };
		if (!resource->IsValid())
		{
			return nullptr; // GPU 生成失敗(キャッシュしない=次回再試行)
		}
		resource->SetAssetId(key.id);
		RenderSceneWriteGate::NoteSharedServiceUse(u8"RenderMeshSystem::Resolve(create)"); // GPU generation + upload enqueue
		return _meshes.emplace(key, std::move(resource)).first->second.get();
	}

	const SkinnedMeshRenderResource* RenderMeshSystem::ResolveSkinned(
		const RenderAssetKey& key, const SkinnedRenderMeshView& data,
		const Span<const LoadedSkinnedMeshLod> lods)
	{
		if (const auto it{ _skinned.find(key) }; it != _skinned.end())
		{
			return it->second.get();
		}
		auto resource{ std::make_unique<SkinnedMeshRenderResource>(
			SkinnedMeshRenderResource::Create(_device, _uploads, data, u8"SkinnedMesh")) };
		if (!resource->IsValid())
		{
			resource->Destroy(_device);
			return nullptr;
		}
		// 離散 LOD(LOD1..)。cooked 順のまま積む(しきい値は cook 済み。SkinnedMeshLod.md)。
		for (const LoadedSkinnedMeshLod& lod : lods)
		{
			resource->AddLod(_device, _uploads, lod.view, lod.screenSize);
		}
		RenderSceneWriteGate::NoteSharedServiceUse(u8"RenderMeshSystem::ResolveSkinned(create)"); // GPU generation + upload enqueue
		return _skinned.emplace(key, std::move(resource)).first->second.get();
	}

	const SkinnedMeshRenderResource* RenderMeshSystem::FindSkinned(const RenderAssetKey& key) const noexcept
	{
		const auto it{ _skinned.find(key) };
		return it != _skinned.end() ? it->second.get() : nullptr;
	}

	bool RenderMeshSystem::Invalidate(const Guid& id)
	{
		bool any{ false };
		// 準備待ちの要求は取り消す(この Guid の資産は差し替わる / 外れる。data の指す先も要求した側が放す)。
		// 取り消しは「作れなかった」結果として返す = 要求した側がピンを放せる。
		for (auto it{ _pendingPreparations.begin() }; it != _pendingPreparations.end();)
		{
			if (it->key.id == id)
			{
				_preparationResults.push_back(PrepareResult{ it->key, false });
				it = _pendingPreparations.erase(it);
			}
			else
			{
				++it;
			}
		}
		for (auto it{ _pendingSkinnedPreparations.begin() }; it != _pendingSkinnedPreparations.end();)
		{
			if (it->key.id == id)
			{
				_preparationResults.push_back(PrepareResult{ it->key, false, /*skinned=*/true });
				it = _pendingSkinnedPreparations.erase(it);
			}
			else
			{
				++it;
			}
		}
		for (auto it{ _failedPaged.begin() }; it != _failedPaged.end();)
		{
			it = it->first.id == id ? _failedPaged.erase(it) : std::next(it); // 再 cook 後に登録を試し直す
		}
		for (auto it{ _meshes.begin() }; it != _meshes.end();)
		{
			if (it->first.id == id)
			{
				// メッシュ実体と一体の BLAS は即時破棄する(旧実体はもう収集されない。
				// in-flight フレームの参照は RHI の遅延破棄がフェンスで守る)。
				if (const auto blasIt{ _blas.find(it->second.get()) }; blasIt != _blas.end())
				{
					ResetBlas(blasIt->second);
					_blas.erase(blasIt);
				}
				// GPU バッファは retire 列へ(呼び側 binder が同一呼び出し内で再バインドし、
				// 実破棄はフレーム末 DrainRetired=描画は再バインド後にしか起きない)。
				_retiredMeshes.push_back(std::move(it->second));
				it = _meshes.erase(it);
				any = true;
			}
			else
			{
				++it;
			}
		}
		for (auto it{ _skinned.begin() }; it != _skinned.end();)
		{
			if (it->first.id == id)
			{
				_retiredSkinned.push_back(std::move(it->second));
				it = _skinned.erase(it);
				any = true;
			}
			else
			{
				++it;
			}
		}
		if (any)
		{
			++_invalidateSerial; // 据え置いた TLAS を使わせない(RayTracingScene の据え置き)
		}
		return any;
	}

	bool RenderMeshSystem::Retire(const RenderAssetKey& key)
	{
		for (auto it{ _pendingPreparations.begin() }; it != _pendingPreparations.end();)
		{
			if (it->key == key)
			{
				_preparationResults.push_back(PrepareResult{ it->key, false });
				it = _pendingPreparations.erase(it);
			}
			else
			{
				++it;
			}
		}
		_failedPaged.erase(key);
		const auto it{ _meshes.find(key) };
		if (it == _meshes.end())
		{
			return false;
		}
		if (const auto blasIt{ _blas.find(it->second.get()) }; blasIt != _blas.end())
		{
			ResetBlas(blasIt->second);
			_blas.erase(blasIt);
		}
		_retiredMeshes.push_back(std::move(it->second));
		_meshes.erase(it);
		++_invalidateSerial; // 据え置いた TLAS を使わせない
		return true;
	}

	bool RenderMeshSystem::RetireSkinned(const RenderAssetKey& key)
	{
		for (auto it{ _pendingSkinnedPreparations.begin() }; it != _pendingSkinnedPreparations.end();)
		{
			if (it->key == key)
			{
				_preparationResults.push_back(PrepareResult{ it->key, false, /*skinned=*/true });
				it = _pendingSkinnedPreparations.erase(it);
			}
			else
			{
				++it;
			}
		}
		const auto it{ _skinned.find(key) };
		if (it == _skinned.end())
		{
			return false;
		}
		_retiredSkinned.push_back(std::move(it->second));
		_skinned.erase(it);
		++_invalidateSerial;
		return true;
	}

	bool RenderMeshSystem::InvalidateSkinned(const Guid& id)
	{
		bool any{ false };
		for (auto it{ _pendingSkinnedPreparations.begin() }; it != _pendingSkinnedPreparations.end();)
		{
			if (it->key.id == id)
			{
				_preparationResults.push_back(PrepareResult{ it->key, false, /*skinned=*/true });
				it = _pendingSkinnedPreparations.erase(it);
			}
			else
			{
				++it;
			}
		}
		for (auto it{ _skinned.begin() }; it != _skinned.end();)
		{
			if (it->first.id == id)
			{
				_retiredSkinned.push_back(std::move(it->second));
				it = _skinned.erase(it);
				any = true;
			}
			else
			{
				++it;
			}
		}
		if (any)
		{
			++_invalidateSerial;
		}
		return any;
	}

	void RenderMeshSystem::DrainRetired()
	{
		for (auto& retired : _retiredMeshes)
		{
			if (retired) { retired->Destroy(_device); }
		}
		_retiredMeshes.clear();
		for (auto& retired : _retiredSkinned)
		{
			if (retired) { retired->Destroy(_device); }
		}
		_retiredSkinned.clear();
	}

	uint64_t RenderMeshSystem::BeginBlasUpdate()
	{
		++_blasTick;
		for (auto it{ _blas.begin() }; it != _blas.end();)
		{
			BlasEntry& entry{ it->second };
			if (entry.lastUsedTick + kBlasRetireTicks <= _blasTick)
			{
				ResetBlas(entry);
				it = _blas.erase(it);
				continue;
			}
			// 詰め直す前の BLAS は、コピーを記録したフレームが終わってから破棄する(GPU 完了までは RHI が遅延する)。
			if (entry.retiringSource.IsValid() && entry.retireFrame < _device.FrameCount())
			{
				_device.DestroyAccelStruct(entry.retiringSource);
				entry.retiringSource = {};
			}
			// ビルドを記録したフレームが終わった(= その提出が済んだ)BLAS は scratch を返す。GPU 完了までは RHI が遅延する。
			// 静的メッシュの BLAS は作り直さない(頂点バッファが変われば BLAS ごと作り直す)ので scratch は二度と使わない。
			if (entry.built && !entry.scratchReleased && entry.handle.IsValid() && entry.builtFrame < _device.FrameCount())
			{
				_device.ReleaseAccelStructScratch(entry.handle);
				entry.scratchReleased = true;
			}
			++it;
		}
		return _blasTick;
	}

	void RenderMeshSystem::ResetBlas(BlasEntry& entry)
	{
		if (entry.handle.IsValid()) { _device.DestroyAccelStruct(entry.handle); }
		if (entry.retiringSource.IsValid()) { _device.DestroyAccelStruct(entry.retiringSource); }
		const uint64_t lastUsedTick{ entry.lastUsedTick };
		entry = BlasEntry{};
		entry.lastUsedTick = lastUsedTick;
	}

	RenderMeshSystem::BlasEntry& RenderMeshSystem::AccessBlas(const StaticMeshRenderResource& mesh)
	{
		BlasEntry& entry{ _blas[&mesh] };
		if (entry.lastUsedTick == 0)
		{
			entry.lastUsedTick = _blasTick; // 新規スロットは現 tick 起点(即 sweep されない)
		}
		return entry;
	}

	bool RenderMeshSystem::TouchBlas(const StaticMeshRenderResource& mesh, const rhi::AccelStructHandle expected, const uint64_t tick)
	{
		const auto it{ _blas.find(&mesh) };
		if (it == _blas.end())
		{
			return false;
		}
		BlasEntry& entry{ it->second };
		if (!entry.handle.IsValid() || !(entry.handle == expected)
			|| !(entry.vertexBuffer == mesh.VertexBuffer()) || entry.resourceSerial != mesh.Serial())
		{
			return false;
		}
		entry.lastUsedTick = tick;
		return true;
	}
}
