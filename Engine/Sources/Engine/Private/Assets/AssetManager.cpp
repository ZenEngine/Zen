#include <ZnEngine/Assets/AssetManager.h>
#include <ZnEngine/Assets/StaticMeshAsset.h>
#include <ZnEngine/Assets/MaterialAsset.h>
#include <ZnEngine/Assets/TextureAsset.h>
#include <ZnRhi/Rhi.h>
#include <optional>
#include <utility>

namespace zen
{
	AssetManager::~AssetManager()
	{
		// 所有アセットの GPU リソースを破棄(device 破棄より前に本マネージャが破棄される前提)。
		for (auto& [key, asset] : _staticMeshes)
		{
			if (asset) { asset->Destroy(_device); }
		}
		for (auto& [key, texture] : _textures)
		{
			if (texture) { texture->Destroy(_device); }
		}
		// MaterialAsset は GPU を持たないため Destroy 不要(unique_ptr 破棄で解放)。
	}

	const StaticMeshAsset* AssetManager::LoadStaticMesh(const char8_t* path)
	{
		std::u8string key{ path };
		if (const auto it{ _staticMeshes.find(key) }; it != _staticMeshes.end())
		{
			return it->second.get(); // キャッシュ命中=共有
		}

		std::optional<StaticMeshAsset> loaded{ StaticMeshAsset::Load(_device, path) };
		if (!loaded)
		{
			return nullptr;
		}
		auto owned{ std::make_unique<StaticMeshAsset>(std::move(*loaded)) };
		const StaticMeshAsset* result{ owned.get() };
		_staticMeshes.emplace(std::move(key), std::move(owned));
		return result;
	}

	const StaticMeshAsset* AssetManager::AddStaticMesh(const char8_t* key, StaticMeshAsset&& asset)
	{
		auto owned{ std::make_unique<StaticMeshAsset>(std::move(asset)) };
		const StaticMeshAsset* result{ owned.get() };
		_staticMeshes[std::u8string{ key }] = std::move(owned);
		return result;
	}

	const MaterialAsset* AssetManager::AddMaterial(MaterialAsset&& asset)
	{
		auto owned{ std::make_unique<MaterialAsset>(std::move(asset)) };
		const MaterialAsset* result{ owned.get() };
		_materials.push_back(std::move(owned));
		return result;
	}

	const TextureAsset* AssetManager::LoadTexture(const char8_t* path)
	{
		std::u8string key{ path };
		if (const auto it{ _textures.find(key) }; it != _textures.end())
		{
			return it->second.get();
		}

		std::optional<TextureAsset> loaded{ TextureAsset::Load(_device, path) };
		if (!loaded)
		{
			return nullptr;
		}
		auto owned{ std::make_unique<TextureAsset>(std::move(*loaded)) };
		const TextureAsset* result{ owned.get() };
		_textures.emplace(std::move(key), std::move(owned));
		return result;
	}

	const TextureAsset* AssetManager::AddTexture(const char8_t* key, TextureAsset&& asset)
	{
		auto owned{ std::make_unique<TextureAsset>(std::move(asset)) };
		const TextureAsset* result{ owned.get() };
		_textures[std::u8string{ key }] = std::move(owned);
		return result;
	}
}
