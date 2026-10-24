#include "ShadowClipmap.h"
#include "ShadowCascadeFit.h" // MakeOrthoStandardZ
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>

namespace zen
{
	namespace
	{
		[[nodiscard]] double ClipmapDot3(const Vector3f& a, const Vector3f& b)
		{
			return static_cast<double>(a.GetX()) * b.GetX() + static_cast<double>(a.GetY()) * b.GetY()
				+ static_cast<double>(a.GetZ()) * b.GetZ();
		}

		[[nodiscard]] double ClipmapAbsDot3(const Vector3f& axis, const double extent[3])
		{
			return std::fabs(static_cast<double>(axis.GetX())) * extent[0] + std::fabs(static_cast<double>(axis.GetY())) * extent[1]
				+ std::fabs(static_cast<double>(axis.GetZ())) * extent[2];
		}

		// 世界テクセル g の窓のタイル番号(窓の外は範囲外の値のまま返し、呼び出し側が切る)。
		[[nodiscard]] int64_t ClipmapTileOf(const double g, const int32_t origin, const uint32_t tileTexels)
		{
			return static_cast<int64_t>(std::floor((g - static_cast<double>(origin)) / static_cast<double>(tileTexels)));
		}
	}

	ShadowLightBasis MakeShadowLightBasis(const Vector3f& lightDirection)
	{
		ShadowLightBasis basis{};
		const float length{ lightDirection.Length() };
		if (!(length > 1.0e-6f))
		{
			return basis;
		}
		// FitCascades / FitFarShadow と同じ規則(同じ太陽方向なら同じ基底 = 片面の巻き順の契約も同じ)。
		basis.forward = lightDirection * (1.0f / length);
		const Vector3f seed{ (std::abs(basis.forward.GetY()) > 0.99f) ? Vector3f{ 1.0f, 0.0f, 0.0f } : Vector3f{ 0.0f, 1.0f, 0.0f } };
		basis.right = Vector3f::Cross(basis.forward, seed).NormalizedUnsafe();
		basis.up = Vector3f::Cross(basis.right, basis.forward);
		basis.valid = true;
		return basis;
	}

	float ShadowClipmapOuterHalfWidth(const ShadowClipmapSettings& settings)
	{
		// G_3 = R_3 − 余白(テクセル)− 1 タイル(カメラと中心のずれ)≥ distance(Docs/Design/ShadowCache.md §3.1)。
		const float resolution{ static_cast<float>((std::max)(settings.resolution, kShadowClipmapTilesPerSide)) };
		const float keep{ 1.0f - 2.0f * settings.selectMarginTexels / resolution - 2.0f / static_cast<float>(kShadowClipmapTilesPerSide) };
		return (std::max)(settings.distance, 1.0f) / (std::max)(keep, 0.05f);
	}

	bool ShadowClipmapNeedsDepthRecenter(const bool hasCenter, const float depthCenter, const float cameraDepth,
		const ShadowClipmapSettings& settings)
	{
		return !hasCenter || !(std::fabs(cameraDepth - depthCenter) <= settings.depthRecenter);
	}

	ShadowClipmapLayout FitShadowClipmap(const ShadowLightBasis& basis, const Vector3f& cameraPosition, const float depthCenter,
		const ShadowClipmapSettings& settings)
	{
		ShadowClipmapLayout layout{};
		if (!basis.valid || settings.resolution < kShadowClipmapTilesPerSide || !std::has_single_bit(settings.resolution))
		{
			return layout;
		}
		layout.basis = basis;
		layout.resolution = settings.resolution;
		layout.tileTexels = settings.resolution / kShadowClipmapTilesPerSide;
		layout.depthNear = depthCenter - settings.depthBack;
		layout.depthFar = depthCenter + settings.depthFront;
		const float depthRange{ layout.depthFar - layout.depthNear };
		const float outerHalfWidth{ ShadowClipmapOuterHalfWidth(settings) };
		const double halfResolution{ static_cast<double>(settings.resolution) * 0.5 };
		const float selectLimit{ 1.0f - settings.selectMarginTexels / static_cast<float>(halfResolution) };
		const int64_t tilesBeforeCamera{ static_cast<int64_t>(kShadowClipmapTilesPerSide / 2 - 1) };

		for (uint32_t level{ 0 }; level < kShadowClipmapLevels; ++level)
		{
			ShadowClipmapLevel& out{ layout.levels[level] };
			const float halfWidth{ outerHalfWidth / static_cast<float>(1u << (kShadowClipmapLevels - 1 - level)) };
			const double texel{ 2.0 * static_cast<double>(halfWidth) / static_cast<double>(settings.resolution) };
			out.halfWidth = halfWidth;
			out.texelWorldSize = static_cast<float>(texel);
			out.selectLimit = selectLimit;

			// カメラのタイル(切り捨て)をタイル 7 に置く = 窓の中心(タイル 8 の左端)からのずれは (−1, 0] タイル。
			const double cameraGx{ ClipmapDot3(basis.right, cameraPosition) / texel };
			const double cameraGy{ -ClipmapDot3(basis.up, cameraPosition) / texel };
			const int64_t tile{ static_cast<int64_t>(layout.tileTexels) };
			const int64_t originX{ (static_cast<int64_t>(std::floor(cameraGx / static_cast<double>(tile))) - tilesBeforeCamera) * tile };
			const int64_t originY{ (static_cast<int64_t>(std::floor(cameraGy / static_cast<double>(tile))) - tilesBeforeCamera) * tile };
			constexpr int64_t kLimit{ int64_t{ 1 } << 30 }; // 世界テクセルが int32 に収まる範囲(段 0 で約 9000 km)
			out.originX = static_cast<int32_t>(std::clamp(originX, -kLimit, kLimit));
			out.originY = static_cast<int32_t>(std::clamp(originY, -kLimit, kLimit));

			// view: 行 = right / up / back(= −forward)。平行移動は窓の中心(世界テクセルの整数から作る = 同じ窓なら毎フレーム同じ行列)。
			const double centerX{ (static_cast<double>(out.originX) + halfResolution) * texel };
			const double centerY{ -(static_cast<double>(out.originY) + halfResolution) * texel };
			float m[16]{};
			m[0] = basis.right.GetX();    m[4] = basis.right.GetY();    m[8] = basis.right.GetZ();    m[12] = static_cast<float>(-centerX);
			m[1] = basis.up.GetX();       m[5] = basis.up.GetY();       m[9] = basis.up.GetZ();       m[13] = static_cast<float>(-centerY);
			m[2] = -basis.forward.GetX(); m[6] = -basis.forward.GetY(); m[10] = -basis.forward.GetZ(); m[14] = layout.depthNear;
			m[15] = 1.0f;
			Matrix44f view{};
			std::memcpy(&view, m, sizeof(m));
			out.viewProj = MakeOrthoStandardZ(halfWidth, depthRange) * view;
		}
		layout.valid = true;
		return layout;
	}

	void MarkShadowClipmapAabb(ShadowClipmapTileMask& mask, const ShadowClipmapLayout& layout, const uint32_t level,
		const float aabbMin[3], const float aabbMax[3], const float marginTexels)
	{
		if (!layout.valid || level >= kShadowClipmapLevels)
		{
			return;
		}
		const ShadowClipmapLevel& window{ layout.levels[level] };
		const double texel{ static_cast<double>(window.texelWorldSize) };
		const Vector3f center{ 0.5f * (aabbMin[0] + aabbMax[0]), 0.5f * (aabbMin[1] + aabbMax[1]), 0.5f * (aabbMin[2] + aabbMax[2]) };
		const double extent[3]{ 0.5 * (static_cast<double>(aabbMax[0]) - aabbMin[0]), 0.5 * (static_cast<double>(aabbMax[1]) - aabbMin[1]),
			0.5 * (static_cast<double>(aabbMax[2]) - aabbMin[2]) };
		const double px{ ClipmapDot3(layout.basis.right, center) };
		const double py{ ClipmapDot3(layout.basis.up, center) };
		const double ex{ ClipmapAbsDot3(layout.basis.right, extent) };
		const double ey{ ClipmapAbsDot3(layout.basis.up, extent) };
		const double margin{ static_cast<double>(marginTexels) };
		const double gxMin{ (px - ex) / texel - margin };
		const double gxMax{ (px + ex) / texel + margin };
		const double gyMin{ -(py + ey) / texel - margin };
		const double gyMax{ -(py - ey) / texel + margin };
		const int64_t last{ static_cast<int64_t>(kShadowClipmapTilesPerSide) - 1 };
		const int64_t tx0{ ClipmapTileOf(gxMin, window.originX, layout.tileTexels) };
		const int64_t tx1{ ClipmapTileOf(gxMax, window.originX, layout.tileTexels) };
		const int64_t ty0{ ClipmapTileOf(gyMin, window.originY, layout.tileTexels) };
		const int64_t ty1{ ClipmapTileOf(gyMax, window.originY, layout.tileTexels) };
		if (tx1 < 0 || ty1 < 0 || tx0 > last || ty0 > last)
		{
			return; // 窓の外(入ってきたときにスクロールで汚れる)
		}
		for (int64_t ty{ (std::max)(ty0, int64_t{ 0 }) }; ty <= (std::min)(ty1, last); ++ty)
		{
			for (int64_t tx{ (std::max)(tx0, int64_t{ 0 }) }; tx <= (std::min)(tx1, last); ++tx)
			{
				mask.Set(static_cast<uint32_t>(ty * static_cast<int64_t>(kShadowClipmapTilesPerSide) + tx));
			}
		}
	}

	void MarkShadowClipmapScroll(ShadowClipmapTileMask& mask, const ShadowClipmapLevel& previous, const ShadowClipmapLevel& current,
		const uint32_t tileTexels)
	{
		if (previous.texelWorldSize != current.texelWorldSize || tileTexels == 0)
		{
			mask.SetAll();
			return;
		}
		const int64_t tile{ static_cast<int64_t>(tileTexels) };
		const int64_t tiles{ static_cast<int64_t>(kShadowClipmapTilesPerSide) };
		const int64_t shiftX{ (static_cast<int64_t>(current.originX) - previous.originX) / tile };
		const int64_t shiftY{ (static_cast<int64_t>(current.originY) - previous.originY) / tile };
		for (int64_t ty{ 0 }; ty < tiles; ++ty)
		{
			for (int64_t tx{ 0 }; tx < tiles; ++tx)
			{
				// 新しい窓のタイル (tx, ty) は古い窓では (tx + shiftX, ty + shiftY)。
				const int64_t oldX{ tx + shiftX };
				const int64_t oldY{ ty + shiftY };
				if (oldX < 0 || oldY < 0 || oldX >= tiles || oldY >= tiles)
				{
					mask.Set(static_cast<uint32_t>(ty * tiles + tx));
				}
			}
		}
	}

	uint32_t ShadowClipmapPhysicalOffset(const int32_t origin, const uint32_t resolution) noexcept
	{
		if (resolution == 0)
		{
			return 0;
		}
		const int64_t r{ static_cast<int64_t>(resolution) };
		return static_cast<uint32_t>(((static_cast<int64_t>(origin) % r) + r) % r);
	}
}
