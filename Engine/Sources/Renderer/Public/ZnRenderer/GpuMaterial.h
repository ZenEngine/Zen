#pragma once
#include <cstdint>

namespace zen
{
	/** bindless テクスチャ index の無効値(テクスチャ未割当=ファクタ値のみ使用)。 */
	inline constexpr uint32_t kInvalidBindlessIndex{ 0xFFFFFFFFu };

	/**
	* GPU 上のマテリアルレコード(bindless・ID 引き)。
	*
	* ランタイムは `StructuredBuffer<GpuMaterial>` 相当(現状は ByteAddressBuffer として pull)を
	* bindless ヒープに置き、submesh の materialSlot を materialId として index 引きする。
	* シェーダは `GpuMaterial m = materials[materialId]` を読み、テクスチャは m の bindless index で引く。
	* これは UE(Substrate)/Unity(SRP Batcher・DOTS)双方が収束した「マテリアル=GPUレコード」の形で、
	* 将来 Substrate 的に拡張する場合もレコード中身が変わるだけで materialId→buffer→bindless の継ぎ目は不変。
	*
	* レイアウトは ZnShaders/Scene/DefaultMaterial.slang の DefaultMaterialParams と **完全一致**させること(32B)。
	*/
	struct GpuMaterial final
	{
		float baseColor[4]{ 0.8f, 0.8f, 0.8f, 1.0f }; // 線形 RGBA(albedo ファクタ)            +0
		float roughness{ 0.5f };                      //                                        +16
		float metallic{ 0.0f };                       //                                        +20
		uint32_t albedoTextureIndex{ kInvalidBindlessIndex }; // bindless SRV index(無効=未割当) +24
		uint32_t normalTextureIndex{ kInvalidBindlessIndex }; // 予約(法線。現状未使用)          +28
	};
	static_assert(sizeof(GpuMaterial) == 32, "GpuMaterial は DefaultMaterialParams と一致する 32B である前提");
}
