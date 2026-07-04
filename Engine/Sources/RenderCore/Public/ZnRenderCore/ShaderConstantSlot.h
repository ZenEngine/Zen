#pragma once
#include <cstdint>

namespace zen
{
	/**
	* GlobalRootSignature のルート CBV スロット(更新頻度の階層)。
	* シェーダー側 register と C++ 側 API の対応は以下で固定:
	*   - b0: ルート32bit定数(per-draw/dispatch 専用。パスパラメータには使わない)
	*   - b1: View — per-view 定数(PerView.slang)。CommandContext::SetViewConstants で供給
	*   - b2: Pass — per-pass 定数(XxxPassConstants)。CommandContext::SetPassConstants で供給
	*
	* ZenShaderCompiler が生成する .g.h は、シェーダーが宣言した register と
	* この対応がずれていないかを static_assert で検証する(GetShaderConstantRegister 参照)。
	*/
	enum class ShaderConstantSlot : uint32_t
	{
		View = 0,
		Pass,
	};

	[[nodiscard]] constexpr uint32_t GetShaderConstantRegister(ShaderConstantSlot slot)
	{
		switch (slot)
		{
		case ShaderConstantSlot::View: return 1; // b1
		case ShaderConstantSlot::Pass: return 2; // b2
		}
		return 0xFFFFFFFFu;
	}
}
