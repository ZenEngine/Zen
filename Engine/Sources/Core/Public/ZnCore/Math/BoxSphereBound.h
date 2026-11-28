#pragma once
#include <ZnCore/Math/MathUtility.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/Vector3.h>
#include <algorithm>

namespace zen
{
	/**
	* 境界ボリューム(軸平行の箱 + 球)。中心は箱と球で共通。用途で使い分ける:
	*  - 箱: 締まった判定(視錐台カリング・一番近い点までの距離)。細長い物(壁・床)で球よりずっと小さい。
	*  - 球: 回転で変わらない量(画面上の大きさ・粗いカリング)。
	* sphereRadius は箱を包む球(半対角線)以下であること。頂点から直接求めた締まった半径を入れてよい(FromMinMax は半対角線)。
	*/
	struct BoxSphereBounds final
	{
		Vector3f center{ Vector3f::Zero };
		Vector3f boxHalfExtent{ Vector3f::Zero };
		float sphereRadius{ 0.0f };

		/** 軸平行の箱(最小・最大)から作る。球は箱を包む球(半径 = 半対角線)。 */
		[[nodiscard]] static BoxSphereBounds FromMinMax(const Vector3f& boundsMin, const Vector3f& boundsMax) noexcept
		{
			BoxSphereBounds bounds{};
			bounds.center = (boundsMin + boundsMax) * 0.5f;
			bounds.boxHalfExtent = (boundsMax - boundsMin) * 0.5f;
			bounds.sphereRadius = bounds.boxHalfExtent.Length();
			return bounds;
		}

		[[nodiscard]] Vector3f Min() const noexcept { return center - boxHalfExtent; }
		[[nodiscard]] Vector3f Max() const noexcept { return center + boxHalfExtent; }
	};

	/**
	* ローカル空間の箱 localBounds を localToWorld で置いたとき、worldPoint から箱までの距離(ワールド単位。箱の内側・表面は 0)。
	* localToWorld は回転 + 軸ごとの拡大 + 平行移動(列 0..2 が直交。FromScaleRotationTranslation の形)を前提にする: ワールドでは
	* 向きのある箱になるので、点を箱の軸へ射影して軸ごとにはみ出しを取れば正確な距離になる(非一様な拡大でも正確。逆行列は要らない)。
	* せん断(列が直交しない)では近似。長さ 0 の列(その軸方向につぶれた箱)は、その軸のはみ出しを 0 とみなす(距離を短い側へ倒す)。
	* 球(中心までの距離 − 半径)と違い、細長い箱で「離れているのに内側」と判定しない。
	*/
	[[nodiscard]] inline float DistanceToOrientedBox(const BoxSphereBounds& localBounds, const Matrix44f& localToWorld,
		const Vector3f& worldPoint) noexcept
	{
		const Vector4f translation{ localToWorld.GetColumn(3) };
		const Vector3f offset{ worldPoint - Vector3f{ translation.GetX(), translation.GetY(), translation.GetZ() } };
		float distanceSquared{ 0.0f };
		for (int32_t axis{ 0 }; axis < 3; ++axis)
		{
			const Vector4f column4{ localToWorld.GetColumn(axis) };
			const Vector3f column{ column4.GetX(), column4.GetY(), column4.GetZ() };
			const float lengthSquared{ column.LengthSquared() };
			if (lengthSquared <= 1.0e-20f)
			{
				continue; // つぶれた軸
			}
			// ローカル座標(列の向きの成分 ÷ 列の長さ²)→ 箱からのはみ出し(ローカル単位)→ ワールドの長さ(× 列の長さ)。
			const float local{ Vector3f::Dot(column, offset) / lengthSquared };
			const float excess{ (std::max)(Math::Abs(local - localBounds.center[axis]) - localBounds.boxHalfExtent[axis], 0.0f) };
			distanceSquared += excess * excess * lengthSquared;
		}
		return Math::Sqrt(distanceSquared);
	}
}
