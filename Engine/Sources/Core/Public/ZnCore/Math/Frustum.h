#pragma once

#include <ZnCore/CoreApi.h>
#include <ZnCore/Math/BoxSphereBound.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/Plane.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Math/Vector4.h>

#include <cstdint>

namespace zen
{
	/**
	* 深度の規約(クリップ空間の z'/w' が near→far でどちらへ動くか)。
	* **どちらの行列を渡されたかで、抽出した z の 2 枚のどちらが near かが入れ替わる**ので明示的に受け取る。
	*/
	enum class DepthConvention : uint8_t
	{
		Standard = 0, ///< near → 0, far → 1(D3D の既定)
		Reversed = 1, ///< near → 1, far → 0(**Zen の標準**。深度精度が近距離で効く)
	};

	/**
	* 視錐台(6 平面)。**法線は内向き**で、全平面について `SignedDistance >= 0` なら内側。
	*/
	struct Frustum final
	{
	public:
		/** 平面の並び(GPU 側の配列インデックスと一致。ただしシェーダは 6 枚をループするので順序自体に意味は無い)。 */
		enum PlaneIndex : int32_t
		{
			Left = 0,
			Right = 1,
			Bottom = 2,
			Top = 3,
			Near = 4,
			Far = 5,
			Count = 6,
		};

		/**
		* view-projection 行列から抽出する(Gribb-Hartmann)。
		*
		* <b>Matrix44f は列ベクトル規約</b>(`clip = M · v`)なので、x'/y'/z'/w' は**行**から取る
		* (行ベクトル規約 `v · M` の文献は同じものを**列**から取る。転置に注意 ── <see cref="Matrix44f::GetRow"/>)。
		*
		* <b>near/far は深度規約で入れ替わる</b>: クリップ空間の不等式は `0 <= z' <= w` で、
		* `z' >= 0` の平面は **標準 Z なら near / reverse-Z なら far**。したがって深度規約は
		* <b>テンプレート引数で明示する</b>(既定値は置かない ── メイン描画は reverse-Z、影は標準 Z と
		* 両方使うので、書き忘れて静かに near/far が入れ替わる方が高くつく)。
		*
		* <code>Frustum::FromViewProjection&lt;DepthConvention::Reversed&gt;(viewProjection)</code>
		*
		* 法線は単位化する(球/AABB の半径テストに符号付き距離が要るため)。**法線が退化する平面**
		* ── 無限遠 far(m22 = 0)── は「常に内側」に落とす: 無限遠にはクリップ面が無い、が正しい意味であり、
		* 正規化すると 0 除算で NaN になって全判定が壊れる。
		*/
		template<DepthConvention Depth>
		[[nodiscard]] static Frustum FromViewProjection(const Matrix44f& viewProjection) noexcept
		{
			const Vector4f row0{ viewProjection.GetRow(0) };
			const Vector4f row1{ viewProjection.GetRow(1) };
			const Vector4f row2{ viewProjection.GetRow(2) };
			const Vector4f row3{ viewProjection.GetRow(3) };

			Frustum frustum{};
			frustum._planes[Left] = Normalize(row3 + row0);   // x' >= -w
			frustum._planes[Right] = Normalize(row3 - row0);  // x' <=  w
			frustum._planes[Bottom] = Normalize(row3 + row1); // y' >= -w
			frustum._planes[Top] = Normalize(row3 - row1);    // y' <=  w

			// クリップ空間の z は `0 <= z' <= w`。どちらの端が near かだけが規約で変わる。
			if constexpr (Depth == DepthConvention::Reversed)
			{
				frustum._planes[Near] = Normalize(row3 - row2); // z' <= w(reverse-Z の near = 1)
				frustum._planes[Far] = Normalize(row2);         // z' >= 0(reverse-Z の far = 0)
			}
			else
			{
				frustum._planes[Near] = Normalize(row2);        // z' >= 0(標準 Z の near = 0)
				frustum._planes[Far] = Normalize(row3 - row2);  // z' <= w(標準 Z の far = 1)
			}
			return frustum;
		}

		[[nodiscard]] const Plane& GetPlane(const PlaneIndex index) const noexcept
		{
			return _planes[index];
		}

		[[nodiscard]] bool Contains(const Vector3f& point) const noexcept
		{
			for (const Plane& plane : _planes)
			{
				if (plane.SignedDistance(point) < 0.0f)
				{
					return false;
				}
			}
			return true;
		}

		/** 球と交差するか(接触も含む)。保守的な判定 = 偽陽性はあるが取りこぼしは無い。 */
		[[nodiscard]] bool Intersects(const Vector3f& center, const float radius) const noexcept
		{
			for (const Plane& plane : _planes)
			{
				if (plane.SignedDistance(center) < -radius)
				{
					return false; // どれか 1 枚の外側に完全に出ていれば不可視
				}
			}
			return true;
		}

		/**
		* AABB と交差するか(中心 + 半サイズ)。平面ごとに、法線方向の「投影半径」
		* `dot(|n|, halfExtent)` を使う ── 球より締まる(細長い箱で偽陽性が減る)。
		*/
		[[nodiscard]] bool Intersects(const Vector3f& center, const Vector3f& halfExtent) const noexcept
		{
			for (const Plane& plane : _planes)
			{
				const Vector3f normal{ plane.GetNormal() };
				const float projectedRadius{
					Math::Abs(normal.GetX()) * halfExtent.GetX()
					+ Math::Abs(normal.GetY()) * halfExtent.GetY()
					+ Math::Abs(normal.GetZ()) * halfExtent.GetZ() };
				if (plane.SignedDistance(center) < -projectedRadius)
				{
					return false;
				}
			}
			return true;
		}

		/** ボリューム(箱 + 球)との交差。箱で判定する(球より締まるため)。 */
		[[nodiscard]] bool Intersects(const BoxSphereBounds& bounds) const noexcept
		{
			return Intersects(bounds.center, bounds.boxHalfExtent);
		}

	private:
		/** 退化(法線長 0)は「常に内側」の平面へ落とす(無限遠 far にはクリップ面が無い)。 */
		[[nodiscard]] static Plane Normalize(const Vector4f& coefficients) noexcept
		{
			Plane plane{ coefficients };
			if (!plane.TryNormalize())
			{
				return Plane{ 0.0f, 0.0f, 0.0f, 1.0f }; // SignedDistance = 1 > 0
			}
			return plane;
		}

		Plane _planes[Count]{};
	};
}
