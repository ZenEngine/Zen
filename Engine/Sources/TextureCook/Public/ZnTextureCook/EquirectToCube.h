#pragma once
#include <ZnCore/Containers/Span.h>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace zen
{
	/** BuildCubeFromEquirectRgba32f の結果(RGBA16F・face-major 連結 = TextureCubeProduct の bulk 形)。 */
	struct CubeBuildResult final
	{
		uint32_t faceSize{ 0 };
		uint32_t mipCount{ 0 };
		std::vector<std::byte> pixels{}; // face(+X,-X,+Y,-Y,+Z,-Z)外側 × mip 内側(D3D12 サブリソース順)
	};

	/**
	* equirect(パノラマ)RGBA32F → キューブ 6 面 RGBA16F(+ フル mip チェーン)への CPU 変換。
	* 方向→equirect UV の写像はランタイム(SkyLightCapture.slang の DirectionToEquirectUv /
	* EnvironmentBackground.slang)と同一であること — ずれると IBL と背景が回転する。
	* サンプリングはバイリニア(経度 U は wrap、緯度 V はクランプ)。mip は面ごとの 2x2 ボックス。
	* faceSize 0 = 自動(高さ/2 を 2 の冪へ丸め、[16, 2048] にクランプ)。
	*/
	[[nodiscard]] bool BuildCubeFromEquirectRgba32f(
		const float* rgba, uint32_t width, uint32_t height,
		uint32_t faceSize, bool generateMips, CubeBuildResult& out);
}
