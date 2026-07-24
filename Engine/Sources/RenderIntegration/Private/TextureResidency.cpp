#include "TextureResidency.h"
#include <ZnEngine/Assets/ResTexture.h>
#include <ZnRenderer/RenderAssetKey.h>
#include <ZnEngine/Assets/ResTextureCube.h>
#include <ZnRenderer/RenderTextureSystem.h>
#include <cstdint>

namespace zen
{
	TextureResidency::TextureResidency(RenderTextureSystem& textures)
		: _textures{ textures }
	{
	}

	uint32_t TextureResidency::Ensure(const ResTexture& texture)
	{
		const RenderAssetKey key{ texture.SourceGuid(), texture.Generation() };
		RenderTextureSystem::Desc desc{};
		desc.width = texture.Width();
		desc.height = texture.Height();
		desc.format = texture.Format();
		desc.srgb = texture.Srgb();
		desc.pixels = texture.Pixels();
		return _textures.Resolve(key, desc);
	}

	uint32_t TextureResidency::EnsureCube(const ResTextureCube& texture)
	{
		const RenderAssetKey key{ texture.SourceGuid(), texture.Generation() };
		RenderTextureSystem::CubeDesc desc{};
		desc.faceSize = texture.FaceSize();
		desc.mipCount = texture.MipCount();
		desc.format = texture.Format();
		desc.pixels = texture.Pixels();
		return _textures.ResolveCube(key, desc);
	}
}
