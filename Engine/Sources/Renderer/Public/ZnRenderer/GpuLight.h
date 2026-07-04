#pragma once
#include <cstdint>

namespace zen
{
	/**
	* GPU ライトレコード(bindless ByteAddressBuffer に詰める POD)。ライト種別ごとに専用レコード+専用バッファ
	* (PointLightFeature / DirectionalLightFeature が所有)で、旧 GpuLight(単一バッファ+type 分岐)は廃止。
	* シェーダ DeferredLighting.slang の同名 struct と **完全一致**させること(各 32B)。
	*/
	struct GpuDirectionalLight final
	{
		float color[3]{ 1.0f, 1.0f, 1.0f };      // +0
		float intensity{ 1.0f };                 // +12
		float direction[3]{ 0.0f, -1.0f, 0.0f }; // +16(進行方向)
		float _pad0{ 0.0f };                     // +28
	};
	static_assert(sizeof(GpuDirectionalLight) == 32, "GpuDirectionalLight はシェーダと一致する 32B である必要がある");

	struct GpuPointLight final
	{
		float color[3]{ 1.0f, 1.0f, 1.0f };     // +0
		float intensity{ 1.0f };                // +12
		float position[3]{ 0.0f, 0.0f, 0.0f };  // +16
		float radius{ 10.0f };                  // +28(減衰半径)
	};
	static_assert(sizeof(GpuPointLight) == 32, "GpuPointLight はシェーダと一致する 32B である必要がある");
}
