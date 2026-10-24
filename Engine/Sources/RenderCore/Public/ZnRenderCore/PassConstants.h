#pragma once
#include <ZnRhi/Rhi.h>
#include <ZnRenderCore/ShaderConstantSlot.h>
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
	* パスの execute ラムダ内で充填してから呼ぶ。RenderGraph::Execute は単一スレッド直列で
	* あり、AllocateTransient(非スレッドセーフ)をここから呼んでも安全。
	*/
	template<typename T>
	inline void UploadPassConstants(rhi::Device& device, rhi::CommandContext& commandContext, const T& constants)
	{
		static_assert(std::is_trivially_copyable_v<T>, "pass constants must be trivially copyable");
		const rhi::TransientAllocation allocation{ device.AllocateTransient(sizeof(T), 256) };
		std::memcpy(allocation.cpuAddress, &constants, sizeof(T));
		SetShaderConstants(commandContext, ShaderConstantSlot::Pass, allocation.gpuAddress);
	}
}
