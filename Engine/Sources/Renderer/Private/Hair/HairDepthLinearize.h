#pragma once
#include <ZnRenderCore/RenderView.h>
#include <ZnCore/Math/Matrix44.h>

namespace zen
{
	/**
	* 深度の線形化(無限遠 reverse-Z: viewZ = mul / (add − depth)、逆は depth = add − mul / viewZ。SSAO・SSS と同じ規約)。
	* 髪のラスタ・合成・太い毛の経路が同じ値を使う(深度の往復がずれないように 1 か所で作る)。
	*/
	struct HairDepthLinearize final
	{
		float mul{ 0.0f };
		float add{ 0.0f };
	};

	[[nodiscard]] inline HairDepthLinearize MakeHairDepthLinearize(const RenderView& view) noexcept
	{
		const Matrix44f& proj{ view.GetViewToClip() };
		HairDepthLinearize result{};
		result.mul = -proj.GetColumn(3).GetZ();
		result.add = proj.GetColumn(2).GetZ();
		if (result.mul * result.add < 0.0f)
		{
			result.add = -result.add;
		}
		return result;
	}
}
