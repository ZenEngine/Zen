#pragma once
#include <ZnCore/Console/Console.h>
#include <cstdint>

namespace zen
{
	// モジュール内共有の CVar(実体は XessUpscalerModule.cpp)。
	extern CVarInt GCVarXess;        // r.XeSS: 0=Off 1=On(既定 Off)
	extern CVarInt GCVarXessQuality; // r.XeSS.Quality: 品質段階(下の表)。-1 = 内部解像度は r.RenderScale に従う

	/**
	* 品質段階(r.XeSS.Quality)→ XeSS 1.3+ の固定スケール比(出力/内部)。
	*  0 = Native AA(1.0x) 1 = Ultra Quality Plus(1.3x) 2 = Ultra Quality(1.5x) 3 = Quality(1.7x)
	*  4 = Balanced(2.0x) 5 = Performance(2.3x) 6 = Ultra Performance(3.0x)
	*/
	[[nodiscard]] inline float XessQualityUpscaleRatio(const int32_t quality) noexcept
	{
		switch (quality)
		{
		case 0: return 1.0f;
		case 1: return 1.3f;
		case 2: return 1.5f;
		case 3: return 1.7f;
		case 4: return 2.0f;
		case 5: return 2.3f;
		case 6: return 3.0f;
		default: return 0.0f; // 希望なし(r.RenderScale に従う)
		}
	}
}
