#pragma once

#include <ZnEngine/Assets/Products/MaterialProduct.h>
#include <ZnRenderer/RenderTextureSystem.h>

namespace zen
{
	/**
	* マテリアルのテクスチャ欄が実テクスチャを持てないときに結線する既定テクスチャ(Docs/Design/MaterialDefaultTextures.md §3)。
	*  - 読み込み中 / 未指定: 役割の中立値(Color・Linear = Gray、Normal = FlatNormal)
	*  - 欠落(未解決・読み込み失敗): Color はマゼンタで目立たせる(Retail は Gray)。Normal は陰影を壊さないよう平ら
	* kind は MaterialProductTexture::kind(ResMaterial のロード時に範囲検証済み)。
	*/
	[[nodiscard]] constexpr RenderTextureSystem::DefaultTexture SelectMaterialDefaultTexture(
		const uint8_t kind, const bool missing, const bool retail,
		const uint8_t dimension = static_cast<uint8_t>(MaterialTextureDimension::Texture2D)) noexcept
	{
		// キューブ欄はキューブの既定(シェーダが TextureCube として引く = 2D の既定を渡すと型が合わない)。法線のキューブは無い。
		if (dimension == static_cast<uint8_t>(MaterialTextureDimension::Cube))
		{
			return missing && !retail && kind == static_cast<uint8_t>(MaterialTextureKind::Color)
				? RenderTextureSystem::DefaultTexture::MagentaCube
				: RenderTextureSystem::DefaultTexture::GrayCube;
		}
		if (kind == static_cast<uint8_t>(MaterialTextureKind::Normal))
		{
			return RenderTextureSystem::DefaultTexture::FlatNormal;
		}
		if (missing && !retail && kind == static_cast<uint8_t>(MaterialTextureKind::Color))
		{
			return RenderTextureSystem::DefaultTexture::Magenta;
		}
		return RenderTextureSystem::DefaultTexture::Gray;
	}
}
