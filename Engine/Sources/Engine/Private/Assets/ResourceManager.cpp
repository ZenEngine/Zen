#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Assets/ResStaticMesh.h>
#include <ZnEngine/Assets/ResMaterial.h>
#include <ZnEngine/Assets/ResTexture.h>
#include <ZnAsset/AssetFile.h>
#include <cstdio>
#include <optional>
#include <utility>
#include <vector>

namespace zen
{
	namespace
	{
		template<class T>
		std::unique_ptr<Resource> MakeResource()
		{
			return std::make_unique<T>();
		}
	}

	ResourceManager::ResourceManager()
	{
		// 汎用 Load の型 factory(assetTypeId → 空サブクラス生成)。Load が Serialize を駆動する。
		_factories[ResMaterial::kTypeId] = &MakeResource<ResMaterial>;
		_factories[ResTexture::kTypeId] = &MakeResource<ResTexture>;
		_factories[ResStaticMesh::kTypeId] = &MakeResource<ResStaticMesh>;
	}

	ResourceManager::~ResourceManager()
	{
		// 浮遊(detach 済み)の参照ゼロを先に回収してから畳む。
		DrainDeadResources();

		// owner を外す。以後に参照が残る Resource は zombie となり、最後の Release が CPU 実体を delete する
		// (World のコンポーネントが本マネージャより長生きする Shutdown 順への耐性)。
		for (Resource* resource : _allLive)
		{
			resource->_owner = nullptr;
		}
		// 正本(unique_ptr 所有)のうち参照が残るものは所有を手放す(zombie 化)。参照ゼロは unique_ptr が delete。
		for (auto& [key, owned] : _resources)
		{
			if (owned && owned->RefCount() > 0)
			{
				(void)owned.release();
			}
		}
		// 浮遊で参照ありのものは owner=null 化済み → 最後の Release が delete する(ここでは触らない)。
	}

	void ResourceManager::OnZeroRef(const Resource* resource) noexcept
	{
		// main thread 前提(ロード/解放とも)。二重積みは _inDeadRow で防ぐ(復活時は drain が旗を戻す)。
		if (!resource->_inDeadRow)
		{
			resource->_inDeadRow = true;
			_deadRow.push_back(resource);
		}
	}

	void ResourceManager::DrainDeadResources()
	{
		// drain 中の Destroy が新たな Release を誘発しても安全なよう、swap してから回す。
		std::vector<const Resource*> row{};
		row.swap(_deadRow);
		for (const Resource* dead : row)
		{
			Resource* resource{ const_cast<Resource*>(dead) };
			resource->_inDeadRow = false;
			if (resource->RefCount() != 0)
			{
				continue; // 再取得で復活(次の zero-ref で再度積まれる)
			}
			if (resource->_canonical)
			{
				continue; // 正本はマネージャがピンしている(参照ゼロでも生かす)
			}
			_allLive.erase(resource);
			delete resource;
		}
	}

	// Resource::Release の実体(DLL 越境のため out-of-line。OnZeroRef へアクセスする都合で本 cpp に置く)。
	void Resource::Release() const noexcept
	{
		if (_refCount.fetch_sub(1, std::memory_order_acq_rel) == 1)
		{
			if (_owner != nullptr)
			{
				_owner->OnZeroRef(this);
			}
			else
			{
				// マネージャ破棄後の zombie(GPU は破棄済み)。CPU 実体を自己破棄する。
				delete const_cast<Resource*>(this);
			}
		}
	}

	std::u8string ResourceManager::NextSyntheticKey()
	{
		// path を持たない procedural Resource の一意所有キー("@res/<n>")。
		std::u8string key{ u8"@res/" };
		char buf[24]{};
		const int len{ std::snprintf(buf, sizeof(buf), "%llu", static_cast<unsigned long long>(_nextSyntheticKey++)) };
		if (len > 0)
		{
			key.append(reinterpret_cast<const char8_t*>(buf), static_cast<size_t>(len));
		}
		return key;
	}

	Resource* ResourceManager::IndexResource(std::u8string key, std::unique_ptr<Resource> resource)
	{
		Resource* raw{ resource.get() };
		raw->_owner = this;      // 死亡通知先(参照ゼロ → dead row)
		raw->_canonical = true;  // 正本ピン(Invalidate まで参照ゼロでも生きる)
		_allLive.insert(raw);
		// 有効 Guid を持つなら Guid 索引にも載せる(material の albedo 参照解決等)。
		if (raw->SourceGuid().IsValid())
		{
			_resourcesByGuid[raw->SourceGuid()] = raw;
		}
		_resources[std::move(key)] = std::move(resource);
		return raw;
	}

	const Resource* ResourceManager::LoadResource(const char8_t* path)
	{
		std::u8string key{ path };
		if (const auto it{ _resources.find(key) }; it != _resources.end())
		{
			return it->second.get(); // キャッシュ命中=共有
		}

		const std::optional<AssetFileHeader> header{ ReadAssetFileHeader(path) };
		if (!header)
		{
			return nullptr;
		}
		const auto factory{ _factories.find(header->assetTypeId) };
		if (factory == _factories.end())
		{
			return nullptr; // 汎用 Load 未対応の型
		}
		std::unique_ptr<Resource> resource{ factory->second() };
		if (!resource)
		{
			return nullptr;
		}
		resource->SetSourceGuid(header->assetGuid);

		// ⓪ Imports(コンテナ宣言の被参照アセット)を先に自動ロードする。これによりブリッジ層の
		//    参照解決(material→texture の SRV 焼き込み等)がロード済み索引にヒットする。パス未登録の依存は
		//    失敗するだけで続行し、後着の RegisterAssetPath 時に参照元ごと再解決される(binder の detach 経路)。
		for (const Guid& importGuid : header->imports)
		{
			if (importGuid.IsValid() && importGuid != header->assetGuid)
			{
				(void)LoadResourceByGuid(importGuid);
			}
		}

		// ① Serialize: cooked payload → CPU データ復元(device 非依存)。payload は小さいメタ(bulk は各 Resource が読む)。
		std::vector<std::byte> payload{};
		(void)ReadAssetPayload(path, *header, payload);
		const ResourceLoadContext loadCtx{ Span<const std::byte>{ payload.data(), payload.size() }, *header, path };
		if (!resource->Serialize(loadCtx))
		{
			return nullptr; // 復号失敗(壊れ/非対応)
		}

		return IndexResource(std::move(key), std::move(resource));
	}

	ResourceManager::InvalidateResult ResourceManager::Invalidate(const Guid& guid)
	{
		_failedGuidLoads.erase(guid); // 未登録でも negative cache は解除(再試行を許す)
		const auto it{ _resourcesByGuid.find(guid) };
		if (it == _resourcesByGuid.end())
		{
			return {};
		}
		Resource* resource{ it->second };
		const uint32_t typeId{ resource->TypeId() };

		// 正本エントリの所有を手放して両索引から外す。旧世代は残った参照が生かす(detach)。
		for (auto entry{ _resources.begin() }; entry != _resources.end(); ++entry)
		{
			if (entry->second.get() == resource)
			{
				(void)entry->second.release();
				_resources.erase(entry);
				break;
			}
		}
		_resourcesByGuid.erase(it);
		resource->_canonical = false;
		if (resource->RefCount() == 0)
		{
			OnZeroRef(resource); // 誰も持っていなければ次の drain で回収
		}
		return InvalidateResult{ true, typeId };
	}

	std::vector<Guid> ResourceManager::DetachMaterialsReferencingTexture(const Guid& textureGuid)
	{
		if (!textureGuid.IsValid())
		{
			return {};
		}

		// detach は索引を書き換えるため、先に対象を集めてから外す。
		std::vector<Guid> detached{};
		for (const auto& [guid, resource] : _resourcesByGuid)
		{
			if (resource == nullptr || resource->TypeId() != ResMaterial::kTypeId)
			{
				continue;
			}
			for (const ResMaterial::TextureRef& ref : static_cast<const ResMaterial*>(resource)->Textures())
			{
				if (ref.guid == textureGuid)
				{
					detached.push_back(guid);
					break;
				}
			}
		}
		for (const Guid& guid : detached)
		{
			(void)Invalidate(guid);
		}
		return detached;
	}

	void ResourceManager::RegisterGuidPath(const Guid& guid, std::u8string absolutePath)
	{
		if (guid.IsValid() && !absolutePath.empty())
		{
			_guidPaths[guid] = std::move(absolutePath); // 後着優先(エディタが再送した場合は更新)
			_failedGuidLoads.erase(guid);               // パス更新でロード失敗の negative cache を解除
		}
	}

	const Resource* ResourceManager::LoadResourceByGuid(const Guid& guid)
	{
		// ① ロード済み(2段キャッシュの上段)。
		if (const auto it{ _resourcesByGuid.find(guid) }; it != _resourcesByGuid.end())
		{
			return it->second;
		}
		// ロード失敗の negative cache(毎フレーム収集からの再試行でディスクを叩き続けない)。
		if (_failedGuidLoads.contains(guid))
		{
			return nullptr;
		}
		// ② 登録済みパス → 通常ロード(path キャッシュ+Guid 索引に載る)。
		if (const auto it{ _guidPaths.find(guid) }; it != _guidPaths.end())
		{
			const Resource* resource{ LoadResource(it->second.c_str()) };
			if (resource == nullptr)
			{
				_failedGuidLoads.insert(guid); // 壊れ/型不一致。RegisterGuidPath の再登録で解除
			}
			return resource;
		}
		return nullptr;
	}

}
