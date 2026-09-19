#pragma once
#include <cstdint>

namespace zen
{
	/**
	* GPU ライトレコード(bindless ByteAddressBuffer に詰める POD)。ライト種別ごとに専用レコード+専用バッファ
	* (PointLightFeature / DirectionalLightFeature が所有)で、旧 GpuLight(単一バッファ+type 分岐)は廃止。
	* シェーダ DeferredCommon.slang の同名 struct と **完全一致**させること(Directional 32B / Point 48B / Spot 64B)。
	*/
	struct GpuDirectionalLight final
	{
		float color[3]{ 1.0f, 1.0f, 1.0f };      // +0
		float intensity{ 1.0f };                 // +12
		float direction[3]{ 0.0f, -1.0f, 0.0f }; // +16(進行方向)
		float angularRadius{ 0.0f };             // +28(光源円盤の角半径 rad。0 = 点方向。実太陽 ≈ 0.00465 = 視直径 0.533°)
	};
	static_assert(sizeof(GpuDirectionalLight) == 32, "GpuDirectionalLight はシェーダと一致する 32B である必要がある");

	struct GpuPointLight final
	{
		float color[3]{ 1.0f, 1.0f, 1.0f };     // +0
		float intensity{ 1.0f };                // +12
		float position[3]{ 0.0f, 0.0f, 0.0f };  // +16
		float radius{ 10.0f };                  // +28(減衰半径)
		float sourceRadius{ 0.0f };             // +32(発光体の半径 m。0 = 点光源。球面積光源の GGX 代表点+正規化に使う)
		float _pad0{ 0.0f };                    // +36
		float _pad1{ 0.0f };                    // +40
		float _pad2{ 0.0f };                    // +44
	};
	static_assert(sizeof(GpuPointLight) == 48, "GpuPointLight はシェーダと一致する 48B である必要がある");

	// スポットライト(点光源 + 円錐の cos 内外角)。シェーダ DeferredCommon.slang の GpuSpotLight と一致(64B)。
	struct GpuSpotLight final
	{
		float color[3]{ 1.0f, 1.0f, 1.0f };      // +0
		float intensity{ 1.0f };                 // +12
		float position[3]{ 0.0f, 0.0f, 0.0f };   // +16
		float radius{ 10.0f };                   // +28(減衰半径)
		float direction[3]{ 0.0f, -1.0f, 0.0f }; // +32(円錐の進行方向)
		float cosInner{ 0.9659258f };            // +44(内角の cos。既定=cos(15°))
		float cosOuter{ 0.9063078f };            // +48(外角の cos。既定=cos(25°))
		float sourceRadius{ 0.0f };              // +52(発光体の半径 m。0 = 点光源)
		float _pad1{ 0.0f };                     // +56
		float _pad2{ 0.0f };                     // +60
	};
	static_assert(sizeof(GpuSpotLight) == 64, "GpuSpotLight はシェーダと一致する 64B である必要がある");
}
