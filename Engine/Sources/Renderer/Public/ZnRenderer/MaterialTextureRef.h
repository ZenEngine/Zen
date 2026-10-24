#pragma once
#include <cstdint>

namespace zen
{
	/**
	* マテリアルのパラメータブロックに焼き込む**テクスチャ参照**のパック規約(u32 1 欄)。
	*
	*   bit  0..23 : bindless SRV index(最大 16M。ヒープ容量 64K を十分に覆う)
	*   bit 24..31 : bindless サンプラ index(BindlessSamplerCapacity=256 と一致)
	*
	* サンプラは SamplerCache が記述ごとに共有するスロットで、MaterialBindingCache が bind 時に
	* アドレスモード(override / テクスチャ既定)+ フィルタ(r.Material.MaxAnisotropy)から解決して詰める。
	* シェーダ側の対(ZnShaders/Scene/ZenMaterial.slang の sampleBindless2D 群、Passes/PathTracer.slang)と
	* 完全一致させること。素の SRV index(上位 8bit=0)はサンプラ 0 = SamplerCache の既定 LinearWrap へ復号される。
	* マテリアルのテクスチャ欄に 0xFFFFFFFF は流さない: 未指定・読み込み中・未解決は MaterialBindingCache が役割
	* (MaterialProductTexture::kind)に応じた既定テクスチャ(RenderTextureSystem::DefaultTexture)を結線する。
	*/
	inline constexpr uint32_t kMaterialTextureSrvBits{ 24 };
	inline constexpr uint32_t kMaterialTextureSrvMask{ (1u << kMaterialTextureSrvBits) - 1u };
	inline constexpr uint32_t kMaterialTextureSamplerMax{ 1u << (32 - kMaterialTextureSrvBits) }; // 256

	[[nodiscard]] constexpr uint32_t PackMaterialTextureRef(uint32_t srvIndex, uint32_t samplerIndex) noexcept
	{
		return (srvIndex & kMaterialTextureSrvMask) | (samplerIndex << kMaterialTextureSrvBits);
	}

	[[nodiscard]] constexpr uint32_t UnpackMaterialTextureSrv(uint32_t packed) noexcept
	{
		return packed & kMaterialTextureSrvMask;
	}

	[[nodiscard]] constexpr uint32_t UnpackMaterialTextureSampler(uint32_t packed) noexcept
	{
		return packed >> kMaterialTextureSrvBits;
	}
}
