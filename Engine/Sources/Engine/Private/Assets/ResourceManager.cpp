#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Assets/ResStaticMesh.h>
#include <ZnEngine/Assets/ResMaterial.h>
#include <ZnEngine/Assets/ResTexture.h>
#include <ZnAsset/AssetFile.h>
#include <ZnRhi/Rhi.h>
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

	ResourceManager::ResourceManager(rhi::Device& device, GpuUploadManager& uploads) : _device{ device }, _uploads{ uploads }
	{
		// 汎用 Load の型 factory(assetTypeId → 空サブクラス生成)。Load が Serialize→PostLoad を駆動する。
		_factories[ResMaterial::kTypeId] = &MakeResource<ResMaterial>;
		_factories[ResTexture::kTypeId] = &MakeResource<ResTexture>;
		_factories[ResStaticMesh::kTypeId] = &MakeResource<ResStaticMesh>;
	}

	ResourceManager::~ResourceManager()
	{
		// 所有 Resource の GPU リソースを破棄(device 破棄より前に本マネージャが破棄される前提)。
		for (auto& [key, resource] : _resources)
		{
			if (resource) { resource->Destroy(_device); }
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

		// ⓪ Imports(コンテナ宣言の被参照アセット)を先に自動ロードする。これにより PostLoad の
		//    参照解決(ResolveTextureSrv 等)がロード済み索引にヒットする。パス未登録の依存は失敗する
		//    だけで続行し、後着の RegisterAssetPath 時に参照元ごと再解決される(applier の evict 経路)。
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

		// ② PostLoad: GPU リソース等の初期化(参照解決に本マネージャを渡す)。
		const ResourceInitContext initCtx{ _device, _uploads, *this };
		resource->PostLoad(initCtx);

		return IndexResource(std::move(key), std::move(resource));
	}

	bool ResourceManager::EvictByGuid(const Guid& guid, uint32_t typeId)
	{
		const auto it{ _resourcesByGuid.find(guid) };
		if (it == _resourcesByGuid.end() || it->second->TypeId() != typeId)
		{
			return false;
		}

		// 実体(_resources)を key で探して両索引から外す(所有は _resources 側)。
		for (auto res{ _resources.begin() }; res != _resources.end(); ++res)
		{
			if (res->second.get() == it->second)
			{
				_resources.erase(res);
				break;
			}
		}
		_resourcesByGuid.erase(it);
		_failedGuidLoads.erase(guid);
		return true;
	}

	std::vector<Guid> ResourceManager::EvictMaterialsReferencingTexture(const Guid& textureGuid)
	{
		if (!textureGuid.IsValid())
		{
			return {};
		}

		// evict は索引を書き換えるため、先に対象を集めてから外す。
		std::vector<Guid> evicted{};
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
					evicted.push_back(guid);
					break;
				}
			}
		}
		for (const Guid& guid : evicted)
		{
			(void)EvictByGuid(guid, ResMaterial::kTypeId);
		}
		return evicted;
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

	uint32_t ResourceManager::ResolveTextureSrv(const Guid& guid) const
	{
		if (const auto it{ _resourcesByGuid.find(guid) }; it != _resourcesByGuid.end()
			&& it->second != nullptr && it->second->TypeId() == ResTexture::kTypeId)
		{
			return static_cast<const ResTexture*>(it->second)->SrvIndex();
		}
		return kInvalidBindlessIndex;
	}
}
