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

	ResourceManager::ResourceManager(rhi::Device& device) : _device{ device }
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

		// ① Serialize: cooked payload → CPU データ復元(device 非依存)。payload は小さいメタ(bulk は各 Resource が読む)。
		std::vector<std::byte> payload{};
		(void)ReadAssetPayload(path, *header, payload);
		const ResourceLoadContext loadCtx{ Span<const std::byte>{ payload.data(), payload.size() }, *header, path };
		if (!resource->Serialize(loadCtx))
		{
			return nullptr; // 復号失敗(壊れ/非対応)
		}

		// ② PostLoad: GPU リソース等の初期化(参照解決に本マネージャを渡す)。
		const ResourceInitContext initCtx{ _device, *this };
		resource->PostLoad(initCtx);

		return IndexResource(std::move(key), std::move(resource));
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
