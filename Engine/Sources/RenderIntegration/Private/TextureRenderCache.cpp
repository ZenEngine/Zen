#include "TextureRenderCache.h"
#include <ZnRhi/Rhi.h>
#include <utility>

namespace zen
{
	TextureRenderCache::TextureRenderCache(rhi::Device& device, GpuUploadManager& uploads)
		: _device{ device }
		, _uploads{ uploads }
	{
	}

	TextureRenderCache::~TextureRenderCache()
	{
		DrainRetired();
		for (auto& [guid, entry] : _entries)
		{
			entry.Destroy(_device);
		}
	}

	const TextureRenderResource* TextureRenderCache::Resolve(const ResTexture& texture)
	{
		if (const auto it{ _entries.find(texture.SourceGuid()) }; it != _entries.end())
		{
			return &it->second;
		}
		const Span<const std::byte> pixels{ texture.Pixels() };
		if (pixels.empty())
		{
			return nullptr; // CPU ピクセル無し(復号失敗)= 未解決
		}
		TextureRenderResource resource{ TextureRenderResource::Create(
			_device, _uploads, texture.Width(), texture.Height(), texture.Format(), pixels,
			texture.Srgb(), u8"Texture") };
		if (!resource.IsValid())
		{
			return nullptr; // GPU 生成失敗(キャッシュしない=次回再試行)
		}
		const auto [it, inserted]{ _entries.emplace(texture.SourceGuid(), std::move(resource)) };
		return &it->second;
	}

	bool TextureRenderCache::Invalidate(const Guid& guid)
	{
		const auto it{ _entries.find(guid) };
		if (it == _entries.end())
		{
			return false;
		}
		// 即破棄しない: 参照マテリアルの SRV 再焼き込みが同一呼び出し内で完了し、実破棄はフレーム末の
		// DrainRetired に遅延する(旧 SRV を読むインフライトフレームは RHI の遅延破棄が守る)。
		_retired.push_back(std::move(it->second));
		_entries.erase(it);
		return true;
	}

	void TextureRenderCache::DrainRetired()
	{
		for (TextureRenderResource& retired : _retired)
		{
			retired.Destroy(_device);
		}
		_retired.clear();
	}
}
