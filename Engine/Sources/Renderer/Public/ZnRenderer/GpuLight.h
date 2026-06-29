#pragma once
#include <cstdint>

namespace zen
{
	/**
	* GPU ライトレコード(bindless ByteAddressBuffer に詰める POD)。
	* シェーダ DeferredLighting.slang の GpuLight と **完全一致**させること(48B)。
	*/
	enum class GpuLightType : uint32_t
	{
		Directional = 0,
		Point = 1,
	};

	struct GpuLight final
	{
		float color[3]{ 1.0f, 1.0f, 1.0f }; // +0
		float intensity{ 1.0f };            // +12
		float direction[3]{ 0.0f, -1.0f, 0.0f }; // +16(進行方向)
		uint32_t type{ 0 };                 // +28(GpuLightType)
		float position[3]{ 0.0f, 0.0f, 0.0f }; // +32
		float radius{ 10.0f };              // +44
	};

	static_assert(sizeof(GpuLight) == 48, "GpuLight はシェーダと一致する 48B である必要がある");
}
