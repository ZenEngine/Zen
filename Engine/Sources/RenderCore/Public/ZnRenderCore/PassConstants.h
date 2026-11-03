#pragma once
#include <ZnRhi/Rhi.h>
#include <ZnRenderCore/ShaderConstantSlot.h>
#include <ZnRenderCore/PassConstantsCapture.h>
#include <cstring>
#include <type_traits>

namespace zen
{
	/**
	* パス定数(b2 ルート CBV = ShaderConstantSlot::Pass)を transient リングへ upload して
	* commandContext に設定する。T は ZenShaderCompiler 生成の .g.h ミラー構造体であること
	* (手書きミラーは禁止。レイアウトずれは .g.h の static_assert が検出する)。
	*
	* リソースの bindless インデックスは RenderGraph の execute 時にしか確定しないため、
	* パスの execute ラムダ内で充填してから呼ぶ。並列記録では複数の記録スレッドから呼ばれる
	* (AllocateTransient はチャンクの CAS で並列に確保する = DeviceD3D12.cpp)。
	*/
	template<typename T>
	inline void UploadPassConstants(rhi::Device& device, rhi::CommandContext& commandContext, const T& constants)
	{
		static_assert(std::is_trivially_copyable_v<T>, "pass constants must be trivially copyable");
		const rhi::TransientAllocation allocation{ device.AllocateTransient(sizeof(T), 256) };
		std::memcpy(allocation.cpuAddress, &constants, sizeof(T));
		if (PassConstantsCapture::IsActive())
		{
			PassConstantsCapture::Record(u8"pass", &constants, sizeof(T)); // 切り分け用の書き出し(r.Debug.DumpPassConstants)
		}
		SetShaderConstants(commandContext, ShaderConstantSlot::Pass, allocation.gpuAddress);
	}
}
