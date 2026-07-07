#pragma once
#include <cstdint>

namespace zen
{
	// SkyRayMarching.slang の gFlags ビット。シェーダ側 kSkyFlag* と一致させること。
	inline constexpr uint32_t kSkyFlagFastSky{ 1u << 0 };              // 遠景を SkyView LUT で描く
	inline constexpr uint32_t kSkyFlagFastAerialPerspective{ 1u << 1 }; // 手前の散乱を 3D LUT で描く
	inline constexpr uint32_t kSkyFlagRenderSunDisk{ 1u << 2 };         // 太陽ディスクを描く

	// GPU 定数(SkyAtmosphereConstants, 272B)の手書きミラーは廃止した。
	// ZenShaderCompiler 生成の .g.h(zen::generated::...::SkyAtmosphereConstants)を使うこと。

	/**
	* World 側(SkyAtmosphereComponent)から結線層経由で渡される CPU パラメータ。
	* 単位は 1/km・km。sunDirection は「太陽へ向かう」ワールド空間(Y-up)の正規化方向。
	*/
	struct SkyAtmosphereParams final
	{
		float bottomRadiusKm{ 6360.0f };
		float topRadiusKm{ 6460.0f };
		float rayleighScattering[3]{ 0.005802f, 0.013558f, 0.033100f };
		float rayleighScaleHeightKm{ 8.0f };
		float mieScattering[3]{ 0.003996f, 0.003996f, 0.003996f };
		float mieExtinction[3]{ 0.004440f, 0.004440f, 0.004440f };
		float mieScaleHeightKm{ 1.2f };
		float miePhaseG{ 0.8f };
		float absorptionExtinction[3]{ 0.000650f, 0.001881f, 0.000085f };
		// 0 だと地面→大気の多重散乱が消えて空が純青へ寄りすぎる(実地球の平均は 0.1〜0.3 程度)。
		float groundAlbedo[3]{ 0.25f, 0.22f, 0.18f };
		float sunDirection[3]{ 0.0f, 1.0f, 0.0f }; // world(Y-up)、太陽へ向かう方向
		float sunIlluminance[3]{ 1.0f, 1.0f, 1.0f };
		/** true なら sunDirection の代わりにシーン先頭の DirectionalLight の逆方向を太陽にする。 */
		bool useDirectionalLightAsSun{ true };
		float multipleScatteringFactor{ 1.0f };
		float kilometersPerWorldUnit{ 0.001f }; // 1 unit = 1 m
		float rayMarchMinSpp{ 4.0f };
		float rayMarchMaxSpp{ 14.0f };
		bool fastSky{ true };
		bool fastAerialPerspective{ true };
		bool renderSunDisk{ true };
	};
}
