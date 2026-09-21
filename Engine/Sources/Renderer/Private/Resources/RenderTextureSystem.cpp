#include <ZnRenderer/RenderTextureSystem.h>
#include <ZnRenderer/RenderSceneWriteGate.h>
#include <ZnRenderer/TextureRenderResource.h>
#include <ZnRhi/Rhi.h>

namespace zen
{
	RenderTextureSystem::RenderTextureSystem(rhi::Device& device, GpuUploadManager& uploads)
		: _device{ device }
		, _uploads{ uploads }
	{
	}

	RenderTextureSystem::~RenderTextureSystem()
	{
		// 生存分も含めて解放(RenderSystem 破棄時=device より先)。
		DrainRetired();
		for (auto& [key, entry] : _textures)
		{
			if (entry.texture.IsValid())
			{
				_device.DestroyTexture(entry.texture);
			}
		}
		_textures.clear();
	}

	uint32_t RenderTextureSystem::Resolve(const RenderAssetKey& key, const Desc& desc)
	{
		if (const auto it{ _textures.find(key) }; it != _textures.end())
		{
			return it->second.srvIndex;
		}
		if (desc.pixels.empty())
		{
			return rhi::InvalidBindlessIndex; // CPU ピクセル無し(復号失敗/Evict 済み)= 未解決
		}
		const TextureRenderResource resource{ TextureRenderResource::Create(
			_device, _uploads, desc.width, desc.height, desc.format, desc.pixels, desc.srgb, u8"Texture",
			desc.mipCount) };
		if (!resource.IsValid())
		{
			return rhi::InvalidBindlessIndex; // GPU 生成失敗(登録しない=次回再試行)
		}
		RenderSceneWriteGate::NoteSharedServiceUse(u8"RenderTextureSystem::Resolve(create)"); // GPU 生成 + アップロード積み込み
		_textures.emplace(key, RenderTexture{ resource.Texture(), resource.SrvIndex() });
		return resource.SrvIndex();
	}

	uint32_t RenderTextureSystem::ResolveCube(const RenderAssetKey& key, const CubeDesc& desc)
	{
		if (const auto it{ _textures.find(key) }; it != _textures.end())
		{
			return it->second.srvIndex;
		}
		if (desc.pixels.empty() || desc.faceSize == 0)
		{
			return rhi::InvalidBindlessIndex;
		}
		const TextureRenderResource resource{ TextureRenderResource::CreateCube(
			_device, _uploads, desc.faceSize, desc.mipCount, desc.format, desc.pixels, u8"TextureCube") };
		if (!resource.IsValid())
		{
			return rhi::InvalidBindlessIndex;
		}
		RenderSceneWriteGate::NoteSharedServiceUse(u8"RenderTextureSystem::ResolveCube(create)");
		_textures.emplace(key, RenderTexture{ resource.Texture(), resource.SrvIndex() });
		return resource.SrvIndex();
	}

	void RenderTextureSystem::Invalidate(const Guid& id)
	{
		for (auto it{ _textures.begin() }; it != _textures.end();)
		{
			if (it->first.id == id)
			{
				_retired.push_back(it->second);
				it = _textures.erase(it);
			}
			else
			{
				++it;
			}
		}
	}

	void RenderTextureSystem::DrainRetired()
	{
		for (const RenderTexture& retired : _retired)
		{
			if (retired.texture.IsValid())
			{
				_device.DestroyTexture(retired.texture); // in-flight は RHI の遅延破棄が守る
			}
		}
		_retired.clear();
	}
}
