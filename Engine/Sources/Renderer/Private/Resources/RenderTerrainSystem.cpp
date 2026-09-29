#include <ZnRenderer/RenderTerrainSystem.h>
#include <ZnRenderer/RenderSceneWriteGate.h>
#include <ZnRhi/Rhi.h>
#include <bit>
#include <ZnCore/Logging/Log.h>
#include <algorithm>
#include <utility>
#include <vector>

namespace zen
{
	//--- TerrainGenerationRef ------------------------------------------------------------------------

	TerrainGenerationRef::TerrainGenerationRef(RenderTerrainSystem& system, const TerrainRenderResource& resource) noexcept
		: _system{ &system }
		, _resource{ &resource }
	{
		_system->AddHold(_resource);
	}

	TerrainGenerationRef::TerrainGenerationRef(const TerrainGenerationRef& other)
		: _system{ other._system }
		, _resource{ other._resource }
	{
		if (_system != nullptr && _resource != nullptr)
		{
			_system->AddHold(_resource);
		}
	}

	TerrainGenerationRef::TerrainGenerationRef(TerrainGenerationRef&& other) noexcept
		: _system{ std::exchange(other._system, nullptr) }
		, _resource{ std::exchange(other._resource, nullptr) }
	{
	}

	TerrainGenerationRef& TerrainGenerationRef::operator=(const TerrainGenerationRef& other)
	{
		if (this != &other)
		{
			TerrainGenerationRef copy{ other };
			*this = std::move(copy);
		}
		return *this;
	}

	TerrainGenerationRef& TerrainGenerationRef::operator=(TerrainGenerationRef&& other) noexcept
	{
		if (this != &other)
		{
			Reset();
			_system = std::exchange(other._system, nullptr);
			_resource = std::exchange(other._resource, nullptr);
		}
		return *this;
	}

	TerrainGenerationRef::~TerrainGenerationRef()
	{
		Reset();
	}

	void TerrainGenerationRef::Reset() noexcept
	{
		if (_system != nullptr && _resource != nullptr)
		{
			_system->ReleaseHold(_resource);
		}
		_system = nullptr;
		_resource = nullptr;
	}

	//--- RenderTerrainSystem -------------------------------------------------------------------------

	RenderTerrainSystem::RenderTerrainSystem(rhi::Device& device, GpuUploadManager& uploads, MaterialSystem& materials)
		: _device{ device }
		, _uploads{ uploads }
		, _materials{ materials }
	{
	}

	RenderTerrainSystem::~RenderTerrainSystem()
	{
		DrainRetired();
		DrainRetired(); // 直前の呼び出しで retire へ移った分
		for (auto& [key, owned] : _terrains)
		{
			owned.resource->Destroy(_device);
			ReleaseSharedTopology(owned.topology);
		}
		_terrains.clear();
		_keyOf.clear();
		for (auto& [key, shared] : _sharedTopology) // 参照が残っていても終了時は全部捨てる
		{
			for (StaticMeshRenderResource& lod : shared.lods)
			{
				lod.Destroy(_device);
			}
		}
		_sharedTopology.clear();
	}

	size_t RenderTerrainSystem::TopologyKeyHash::operator()(const TopologyKey& key) const noexcept
	{
		const uint64_t a{ std::bit_cast<uint32_t>(key.sampleSpacing) };
		const uint64_t b{ std::bit_cast<uint32_t>(key.heightOffset) };
		const uint64_t c{ std::bit_cast<uint32_t>(key.heightScale) };
		return static_cast<size_t>((a * 0x9E3779B97F4A7C15ull) ^ (b << 21) ^ (c << 42) ^ key.lodCount);
	}

	Span<const StaticMeshRenderResource> RenderTerrainSystem::AcquireSharedTopology(const TopologyKey& key, const TerrainRenderView& view)
	{
		auto it{ _sharedTopology.find(key) };
		if (it == _sharedTopology.end())
		{
			SharedTopology shared{};
			shared.lods.reserve(key.lodCount);
			if (view.topology.size() == key.lodCount)
			{
				for (uint32_t lod = 0; lod < key.lodCount; ++lod) // 事前構築(ワーカー)済み = GPU 化だけ
				{
					shared.lods.push_back(StaticMeshRenderResource::Create(_device, _uploads, view.topology[lod], u8"TerrainTopology"));
				}
			}
			else
			{
				const std::vector<RenderMeshData> topology{
					TerrainRenderResource::BuildTopology(key.sampleSpacing, key.heightOffset, key.heightScale, key.lodCount) };
				for (uint32_t lod = 0; lod < key.lodCount; ++lod)
				{
					shared.lods.push_back(StaticMeshRenderResource::Create(_device, _uploads, topology[lod], u8"TerrainTopology"));
				}
			}
			it = _sharedTopology.emplace(key, std::move(shared)).first;
		}
		++it->second.refs;
		return Span<const StaticMeshRenderResource>{ it->second.lods.data(), it->second.lods.size() };
	}

	void RenderTerrainSystem::ReleaseSharedTopology(const TopologyKey& key)
	{
		const auto it{ _sharedTopology.find(key) };
		if (it == _sharedTopology.end() || it->second.refs == 0)
		{
			return;
		}
		if (--it->second.refs == 0)
		{
			for (StaticMeshRenderResource& lod : it->second.lods)
			{
				lod.Destroy(_device);
			}
			_sharedTopology.erase(it);
		}
	}

	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogRenderTerrainSystem, Info, All);
	}

	bool RenderTerrainSystem::IsSupersededGeneration(const RenderAssetKey& key) const noexcept
	{
		const auto it{ _supersededGeneration.find(key.id) };
		return it != _supersededGeneration.end() && key.generation <= it->second;
	}

	const TerrainRenderResource* RenderTerrainSystem::Resolve(const RenderAssetKey& key, const TerrainRenderView& view)
	{
		if (const auto it{ _terrains.find(key) }; it != _terrains.end())
		{
			return it->second.resource.get(); // Supersede 済みでも常駐中なら使える(保持者が付け替えるまで)
		}
		if (IsSupersededGeneration(key))
		{
			// 置き換え予定/退役した世代の復活は禁止(呼び手が旧 ResTerrain を握っている = 新世代へ差し替わるまで待つ)。
			ZEN_LOG(LogRenderTerrainSystem, Warning, u8"置き換え済みの世代の地形 GPU 実体は再生成しません: id={Id} generation={Gen}(呼び手が旧 ResTerrain を参照している)",
				key.id.ToString().GetData(), key.generation);
			return nullptr;
		}
		// 共有トポロジ(§3-6): 同じ寸法の世代/地形は 1 つの GPU 実体を参照する(世代切り替えで作り直さない)。
		const TopologyKey topologyKey{ view.sampleSpacing, view.heightOffset, view.heightScale, view.lodCount };
		TerrainRenderView shared{ view };
		shared.sharedTopology = AcquireSharedTopology(topologyKey, view);
		std::unique_ptr<TerrainRenderResource> resource{ TerrainRenderResource::Create(_device, _uploads, _materials, shared) };
		if (!resource || !resource->IsValid())
		{
			ReleaseSharedTopology(topologyKey);
			return nullptr;
		}
		const TerrainRenderResource* result{ resource.get() };
		RenderSceneWriteGate::NoteSharedServiceUse(u8"RenderTerrainSystem::Resolve(create)"); // GPU generation + upload enqueue
		_terrains.emplace(key, Owned{ .resource = std::move(resource), .topology = topologyKey });
		_keyOf.emplace(result, key);
		return result;
	}

	const TerrainRenderResource* RenderTerrainSystem::Find(const RenderAssetKey& key) const noexcept
	{
		const auto it{ _terrains.find(key) };
		return it != _terrains.end() ? it->second.resource.get() : nullptr;
	}

	bool RenderTerrainSystem::SetLayerTextures(const RenderAssetKey& key, const uint32_t layer, const uint32_t albedoSrv,
		const uint32_t normalSrv, const uint32_t armSrv)
	{
		const auto it{ _terrains.find(key) };
		return it != _terrains.end() && it->second.resource
			&& it->second.resource->SetLayerTextures(_uploads, layer, albedoSrv, normalSrv, armSrv);
	}

	TerrainGenerationRef RenderTerrainSystem::Hold(const TerrainRenderResource& resource)
	{
		if (!_keyOf.contains(&resource))
		{
			return TerrainGenerationRef{}; // 所有外(retire 済み・別システム)
		}
		return TerrainGenerationRef{ *this, resource };
	}

	uint32_t RenderTerrainSystem::HoldCount(const TerrainRenderResource& resource) const noexcept
	{
		const auto keyIt{ _keyOf.find(&resource) };
		if (keyIt == _keyOf.end())
		{
			return 0;
		}
		const auto it{ _terrains.find(keyIt->second) };
		return it != _terrains.end() ? it->second.holds : 0;
	}

	void RenderTerrainSystem::AddHold(const TerrainRenderResource* resource) noexcept
	{
		if (const auto keyIt{ _keyOf.find(resource) }; keyIt != _keyOf.end())
		{
			if (const auto it{ _terrains.find(keyIt->second) }; it != _terrains.end())
			{
				++it->second.holds;
			}
		}
	}

	void RenderTerrainSystem::ReleaseHold(const TerrainRenderResource* resource) noexcept
	{
		// retire 済み(強制 Invalidate 後)の実体は _keyOf に無い = 空振り(遅れて手放す保持者を許す)。
		if (const auto keyIt{ _keyOf.find(resource) }; keyIt != _keyOf.end())
		{
			if (const auto it{ _terrains.find(keyIt->second) }; it != _terrains.end() && it->second.holds > 0)
			{
				--it->second.holds;
			}
		}
	}

	bool RenderTerrainSystem::Supersede(const Guid& id)
	{
		bool any{ false };
		uint32_t maxGeneration{ 0 };
		for (auto& [key, owned] : _terrains)
		{
			if (key.id == id)
			{
				owned.superseded = true;
				maxGeneration = (std::max)(maxGeneration, key.generation);
				any = true;
			}
		}
		if (any)
		{
			uint32_t& superseded{ _supersededGeneration[id] };
			superseded = (std::max)(superseded, maxGeneration);
		}
		return any;
	}

	void RenderTerrainSystem::RetireEntry(const RenderAssetKey& key)
	{
		const auto it{ _terrains.find(key) };
		if (it == _terrains.end())
		{
			return;
		}
		for (ListenerEntry& entry : _retireListeners)
		{
			entry.listener(*it->second.resource);
		}
		uint32_t& superseded{ _supersededGeneration[key.id] };
		superseded = (std::max)(superseded, key.generation);
		_keyOf.erase(it->second.resource.get());
		_retired.push_back(Retired{ .resource = std::move(it->second.resource), .topology = it->second.topology });
		_terrains.erase(it);
	}

	bool RenderTerrainSystem::Invalidate(const Guid& id)
	{
		std::vector<RenderAssetKey> keys{};
		for (const auto& [key, owned] : _terrains)
		{
			if (key.id == id)
			{
				keys.push_back(key);
			}
		}
		for (const RenderAssetKey& key : keys)
		{
			RetireEntry(key);
		}
		return !keys.empty();
	}

	uint32_t RenderTerrainSystem::AddRetireListener(RetireListener listener)
	{
		const uint32_t token{ _nextListenerToken++ };
		_retireListeners.push_back(ListenerEntry{ .token = token, .listener = std::move(listener) });
		return token;
	}

	void RenderTerrainSystem::RemoveRetireListener(const uint32_t token)
	{
		std::erase_if(_retireListeners, [token](const ListenerEntry& entry) { return entry.token == token; });
	}

	bool RenderTerrainSystem::UploadWorldDataLayer(const TerrainRenderResource& resource, const uint32_t nodeIndex,
		const uint32_t slot, const Span<const uint8_t> data)
	{
		const auto keyIt{ _keyOf.find(&resource) };
		if (keyIt == _keyOf.end())
		{
			return false; // 所有外(retire 済み・別システム)
		}
		const auto it{ _terrains.find(keyIt->second) };
		return it != _terrains.end() && it->second.resource->UploadWorldDataLayer(_device, _uploads, nodeIndex, slot, data);
	}

	void RenderTerrainSystem::DrainRetired()
	{
		// (1) 前回 retire した実体の実破棄(retire したフレームの描画は既にその実体を読んでいない)。
		for (Retired& retired : _retired)
		{
			retired.resource->Destroy(_device);
			ReleaseSharedTopology(retired.topology); // 最後の参照なら共有トポロジもここで実破棄
		}
		_retired.clear();
		// (2) 置き換え予定 かつ 保持 0 の世代を retire へ(保持そのものを根拠にする。通知の数は数えない)。
		std::vector<RenderAssetKey> done{};
		for (const auto& [key, owned] : _terrains)
		{
			if (owned.superseded && owned.holds == 0)
			{
				done.push_back(key);
			}
		}
		for (const RenderAssetKey& key : done)
		{
			ZEN_LOG(LogRenderTerrainSystem, Info, u8"地形 GPU 実体を退役(保持 0): id={Id} generation={Gen}",
				key.id.ToString().GetData(), key.generation);
			RetireEntry(key);
		}
	}
}
