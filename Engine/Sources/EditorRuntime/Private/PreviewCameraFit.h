#pragma once
#include <ZnEngine/CameraState.h>
#include <ZnCore/Math/Vector3.h>
#include <algorithm>
#include <cmath>

namespace zen
{
	/**
	* AABB を視錐台へ正確にフィットさせる FocusOn 距離(境界球フィットだと細長い形状で過大=小さく写る)。
	* カメラ姿勢は任意(サムネイルは 3/4 ビュー)前提で、AABB の半径ベクトルを各ビュー軸へ射影した半幅
	* (軸成分の絶対値和)を使う。カメラ既定姿勢(-Z を見る)では従来の AABB 軸=ビュー軸の式と一致する。
	* 縦横は half/tan(fovY/2)、奥行きは手前半分を足す。アスペクトは 1 とみなす(サムネイルは正方形・
	* 横長窓では横に余裕が出るだけ)。scale は正確フィットに対する余白倍率。縮退 bounds は既定距離 1。
	*/
	[[nodiscard]] inline float ComputePreviewFitDistance(
		const CameraState& camera, const Vector3f& boundsMin, const Vector3f& boundsMax, float scale)
	{
		const float halfX{ (boundsMax.GetX() - boundsMin.GetX()) * 0.5f };
		const float halfY{ (boundsMax.GetY() - boundsMin.GetY()) * 0.5f };
		const float halfZ{ (boundsMax.GetZ() - boundsMin.GetZ()) * 0.5f };
		const auto projectedHalf{ [&](const Vector3f& axis)
		{
			return std::abs(axis.GetX()) * halfX + std::abs(axis.GetY()) * halfY + std::abs(axis.GetZ()) * halfZ;
		} };
		const float tanHalfFov{ std::tan(camera.fovYRadians * 0.5f) };
		const float fitHalf{ (std::max)(projectedHalf(camera.Right()), projectedHalf(camera.Up())) };
		return (fitHalf > 1.0e-4f && tanHalfFov > 1.0e-4f)
			? scale * (fitHalf / tanHalfFov + projectedHalf(camera.Forward()))
			: 1.0f;
	}
}
