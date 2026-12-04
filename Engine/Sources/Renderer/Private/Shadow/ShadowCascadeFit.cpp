#include "ShadowCascadeFit.h"
#include <ZnRenderCore/RenderView.h>
#include <cmath>
#include <cstring>

namespace zen
{
	namespace
	{
		float Dot3(const Vector3f& a, const Vector3f& b)
		{
			return a.GetX() * b.GetX() + a.GetY() * b.GetY() + a.GetZ() * b.GetZ();
		}
	}

	Matrix44f MakeLightView(const Vector3f& right, const Vector3f& up, const Vector3f& back, const Vector3f& eye)
	{
		float m[16]{};
		m[0] = right.GetX(); m[4] = right.GetY(); m[8] = right.GetZ();  m[12] = -Dot3(right, eye);
		m[1] = up.GetX();    m[5] = up.GetY();    m[9] = up.GetZ();     m[13] = -Dot3(up, eye);
		m[2] = back.GetX();  m[6] = back.GetY();  m[10] = back.GetZ();  m[14] = -Dot3(back, eye);
		m[15] = 1.0f;
		Matrix44f result{};
		std::memcpy(&result, m, sizeof(m));
		return result;
	}

	Matrix44f MakePerspectiveStandardZ(float fovYRadians, float nearZ, float farZ)
	{
		const float cot{ 1.0f / std::tan(0.5f * fovYRadians) };
		float m[16]{};
		m[0] = cot;
		m[5] = cot;
		m[10] = -farZ / (farZ - nearZ);          // z' = (-viewZ - near) * far / ((far-near) * -viewZ)
		m[11] = -1.0f;                            // w = -viewZ
		m[14] = -farZ * nearZ / (farZ - nearZ);
		Matrix44f result{};
		std::memcpy(&result, m, sizeof(m));
		return result;
	}

	Matrix44f MakeOrthoStandardZ(float radius, float farZ)
	{
		float m[16]{};
		m[0] = 1.0f / radius;
		m[5] = 1.0f / radius;
		m[10] = -1.0f / farZ; // viewZ は前方が負 → z' = -viewZ/farZ
		m[15] = 1.0f;
		Matrix44f result{};
		std::memcpy(&result, m, sizeof(m));
		return result;
	}

	bool BuildCascadeFitParams(const RenderView& mainView, const Vector3f& lightDirection, CascadeFitParams& outParams)
	{
		// ---- カメラの基底(world→view から right/up/forward と位置を取り出す)。 ----
		outParams.cameraPosition = mainView.GetCameraPosition();
		outParams.cameraRight = mainView.GetCameraRight();
		outParams.cameraUp = mainView.GetCameraUp();
		outParams.cameraForward = mainView.GetCameraForward();

		// ---- 射影パラメータ(tanHalf は view→clip の対角から)。near は RenderView のアクセサを優先。 ----
		const Matrix44f& p{ mainView.GetViewToClip() };
		const float scaleX{ ProjectionScaleX(p) };
		const float scaleY{ ProjectionScaleY(p) };
		if (scaleX == 0.0f || scaleY == 0.0f)
		{
			return false; // 射影未設定
		}
		outParams.lightDirection = lightDirection;
		if (IsOrthographicProjection(p))
		{
			// 正射影(OrthographicReverseRh): 列2.z = 1/(far-near)、列3.z = far/(far-near)。
			const float invRange{ p.GetColumn(2).GetZ() };
			if (invRange == 0.0f)
			{
				return false;
			}
			const float range{ 1.0f / invRange };
			outParams.orthographic = true;
			outParams.orthoHalfWidth = 1.0f / scaleX;
			outParams.orthoHalfHeight = 1.0f / scaleY;
			outParams.orthoFar = p.GetColumn(3).GetZ() * range;
			outParams.orthoNear = outParams.orthoFar - range;
			outParams.nearPlane = 1.0f; // 未使用(FitCascades の入力検証を通すためのダミー)
			return range > 0.0f;
		}
		outParams.tanHalfFovX = 1.0f / scaleX;
		outParams.tanHalfFovY = 1.0f / scaleY;
		// PerspectiveInfiniteReverseRh では列3 の z 成分 = near。アクセサ値が未設定(<=0)ならこれへフォールバック。
		const float accessorNear{ mainView.GetNearPlane() };
		outParams.nearPlane = (accessorNear > 0.0f) ? accessorNear : p.GetColumn(3).GetZ();
		return outParams.nearPlane > 0.0f;
	}

	CascadeFitOutput FitCascades(const CascadeFitParams& params, const ShadowCascadeFitSettings& settings,
		float rangeNear, float rangeFar, float guardFar)
	{
		CascadeFitOutput output{};

		if (params.nearPlane <= 0.0f || rangeFar <= rangeNear)
		{
			return output; // count 0
		}

		// ---- ライトの正規直交基底。 ----
		const float lightLen{ params.lightDirection.Length() };
		if (lightLen <= 1.0e-6f)
		{
			return output;
		}
		const Vector3f lightForward{ params.lightDirection * (1.0f / lightLen) };
		const Vector3f seed{ (std::abs(lightForward.GetY()) > 0.99f) ? Vector3f{ 1.0f, 0.0f, 0.0f } : Vector3f{ 0.0f, 1.0f, 0.0f } };
		const Vector3f lightRight{ Vector3f::Cross(lightForward, seed).NormalizedUnsafe() }; // right × up = back(右手系)
		const Vector3f lightUp{ Vector3f::Cross(lightRight, lightForward) };
		const Vector3f lightBack{ -lightForward.GetX(), -lightForward.GetY(), -lightForward.GetZ() };

		// ---- practical split scheme(log/uniform を splitLambda でブレンド)。 ----
		// ガードカスケード(ヘッダ doc 参照): guardFar > rangeFar なら最終段を [rangeFar, guardFar] の
		// ガードにし、タイトな分割は残りの段で行う(SDSM の readback 遅延中の範囲外受光面を救う)。
		constexpr uint32_t kCount{ CascadeFitOutput::kMaxCascades };
		const bool useGuard{ guardFar > rangeFar * 1.001f };
		const uint32_t fittedCount{ useGuard ? kCount - 1 : kCount };
		float splits[kCount + 1]{};
		splits[0] = rangeNear;
		// 正射影は距離でスライス断面が変わらない(log 分割の根拠が無い)うえ rangeNear が負になり得る
		// (カメラ平面の背後も描く)ので、一様分割に固定する。
		const float lambda{ (params.orthographic || rangeNear <= 0.0f) ? 0.0f : settings.splitLambda };
		for (uint32_t i{ 1 }; i <= fittedCount; ++i)
		{
			const float t{ static_cast<float>(i) / static_cast<float>(fittedCount) };
			const float uniformSplit{ rangeNear + (rangeFar - rangeNear) * t };
			const float logSplit{ lambda > 0.0f ? rangeNear * std::pow(rangeFar / rangeNear, t) : uniformSplit };
			splits[i] = lambda * logSplit + (1.0f - lambda) * uniformSplit;
		}
		if (useGuard)
		{
			splits[kCount] = guardFar; // 最終段 = ガード([rangeFar, 全シャドウ距離])
		}
		for (uint32_t i{ 0 }; i < kCount; ++i)
		{
			output.splits[i] = splits[i + 1]; // シェーダのカスケード選択(ビュー深度 vs 分割距離)用
		}
		output.rangeNear = splits[0]; // カスケード 0 のスライス下端(ディザ帯域 = スライス末尾 20% の基準)

		const float tanHalfX{ params.tanHalfFovX };
		const float tanHalfY{ params.tanHalfFovY };
		const float k2{ tanHalfX * tanHalfX + tanHalfY * tanHalfY };

		for (uint32_t cascade{ 0 }; cascade < kCount; ++cascade)
		{
			const float sliceNear{ splits[cascade] };
			const float sliceFar{ splits[cascade + 1] };

			// ---- スライスのバウンディングスフィア(安定化フィットの核)。 ----
			// 透視: 中心はビュー中心レイ上: 8 隅への距離が釣り合う深度は z* = (n+f)/2 × (1+k²)(k²=tan²x+tan²y)。
			// 正射影: スライスは矩形柱なので中心は距離の中点、隅は距離に依らない半幅/半高。
			const float centerZ{ params.orthographic
				? 0.5f * (sliceNear + sliceFar)
				: std::fmin(std::fmax(0.5f * (sliceNear + sliceFar) * (1.0f + k2), sliceNear), sliceFar) };
			const Vector3f sphereCenterRaw{ params.cameraPosition + params.cameraForward * centerZ };
			float radius{ 0.0f };
			for (uint32_t corner{ 0 }; corner < 8; ++corner)
			{
				const float d{ (corner & 4u) ? sliceFar : sliceNear };
				const float sx{ (corner & 1u) ? 1.0f : -1.0f };
				const float sy{ (corner & 2u) ? 1.0f : -1.0f };
				const float halfX{ params.orthographic ? params.orthoHalfWidth : d * tanHalfX };
				const float halfY{ params.orthographic ? params.orthoHalfHeight : d * tanHalfY };
				const Vector3f pointWorld{ params.cameraPosition + params.cameraForward * d
					+ params.cameraRight * (sx * halfX) + params.cameraUp * (sy * halfY) };
				const float dist{ (pointWorld - sphereCenterRaw).Length() };
				radius = (dist > radius) ? dist : radius;
			}
			radius = std::ceil(radius * 16.0f) / 16.0f;

			// ---- テクセルスナップ(ライト基底の XY をテクセルグリッドへ丸める)→ ちらつき防止。 ----
			const float texelWorldSize{ (2.0f * radius) / static_cast<float>(settings.resolution) };
			Vector3f sphereCenter{ sphereCenterRaw };
			{
				const float cx{ Dot3(lightRight, sphereCenter) };
				const float cy{ Dot3(lightUp, sphereCenter) };
				const float snappedX{ std::floor(cx / texelWorldSize) * texelWorldSize };
				const float snappedY{ std::floor(cy / texelWorldSize) * texelWorldSize };
				sphereCenter += lightRight * (snappedX - cx) + lightUp * (snappedY - cy);
			}

			// ---- ライト view + ortho(標準 Z)。near はライト後方へ casterMargin ぶん引く。 ----
			const Vector3f eye{ sphereCenter - lightForward * (radius + settings.casterMargin) };
			const float farZ{ 2.0f * radius + settings.casterMargin };
			const Matrix44f lightView{ MakeLightView(lightRight, lightUp, lightBack, eye) };
			const Matrix44f lightProj{ MakeOrthoStandardZ(radius, farZ) };

			output.viewProj[cascade] = lightProj * lightView;
			output.texelWorldSize[cascade] = texelWorldSize;
		}

		output.count = kCount;
		return output;
	}

	FarShadowFitOutput FitFarShadow(const FarShadowFitParams& params)
	{
		FarShadowFitOutput output{};
		const float lightLen{ params.lightDirection.Length() };
		if (params.farDistance <= 0.0f || lightLen <= 1e-6f || params.resolution == 0)
		{
			return output;
		}
		const Vector3f lightForward{ params.lightDirection * (1.0f / lightLen) };
		// 太陽が地平線以下(光が上向き・水平)では遠景影を作らない(CSM と同じく呼び手が 1.0 へ落とす)。
		if (lightForward.GetY() >= -1e-3f)
		{
			return output;
		}
		// ライト基底(FitCascades と同じ作り方 = 同じ太陽方向なら同じ基底)。
		const Vector3f seed{ (std::abs(lightForward.GetY()) > 0.99f) ? Vector3f{ 1.0f, 0.0f, 0.0f } : Vector3f{ 0.0f, 1.0f, 0.0f } };
		const Vector3f lightRight{ Vector3f::Cross(lightForward, seed).NormalizedUnsafe() }; // right × up = back(右手系)
		const Vector3f lightUp{ Vector3f::Cross(lightRight, lightForward) };
		const Vector3f lightBack{ -lightForward.GetX(), -lightForward.GetY(), -lightForward.GetZ() };

		// ---- 受光箱: XZ はカメラ中心 ± farDistance、Y は地形 min .. 地形 max + 受光余白。 ----
		const float minY{ std::fmin(params.terrainMinY, params.terrainMaxY) };
		const float maxYTerrain{ std::fmax(params.terrainMinY, params.terrainMaxY) };
		const float maxY{ maxYTerrain + std::fmax(params.receiverHeightMargin, 0.0f) };
		const float cx{ params.cameraPosition.GetX() };
		const float cz{ params.cameraPosition.GetZ() };
		const float r{ params.farDistance };
		const Vector3f center{ cx, 0.5f * (minY + maxY), cz };

		// ---- ライト空間 XY の半径 = 受光箱 8 隅のライト基底への射影の最大(正方形)。 ----
		float radius{ 0.0f };
		float receiverDepthMax{ -1e30f };
		float receiverDepthMin{ 1e30f };
		for (uint32_t corner{ 0 }; corner < 8; ++corner)
		{
			const Vector3f p{ (corner & 1u) ? cx + r : cx - r, (corner & 2u) ? maxY : minY, (corner & 4u) ? cz + r : cz - r };
			const Vector3f d{ p - center };
			radius = std::fmax(radius, std::fmax(std::abs(Dot3(lightRight, d)), std::abs(Dot3(lightUp, d))));
			const float depth{ Dot3(lightForward, d) }; // 光の進行方向が正(= 光源から遠い)
			receiverDepthMax = std::fmax(receiverDepthMax, depth);
			receiverDepthMin = std::fmin(receiverDepthMin, depth);
		}
		// スナップで中心が最大 1 テクセル動くので、2 テクセルぶんの余白を足してから量子化(隅が clip の外へ出ない)。
		radius += 2.0f * (2.0f * radius) / static_cast<float>(params.resolution);
		radius = std::ceil(radius * 16.0f) / 16.0f;
		const float texelWorldSize{ (2.0f * radius) / static_cast<float>(params.resolution) };

		// ---- キャスタ箱: 受光箱を太陽の水平方向(光が来る側)へ延ばす。延長 = 高さ幅 / tan(太陽高度)、上限 casterReach。 ----
		const float horizontalLen{ std::sqrt(lightForward.GetX() * lightForward.GetX() + lightForward.GetZ() * lightForward.GetZ()) };
		const float heightRange{ std::fmax(maxYTerrain - minY, 0.0f) };
		float reach{ 0.0f };
		Vector3f reachDir{ 0.0f, 0.0f, 0.0f };
		if (horizontalLen > 1e-4f)
		{
			// 光は lightForward の向きに進む = 光源は -lightForward 側。水平成分の逆向きが「太陽側」。
			reachDir = Vector3f{ -lightForward.GetX() / horizontalLen, 0.0f, -lightForward.GetZ() / horizontalLen };
			const float tanElevation{ -lightForward.GetY() / horizontalLen }; // 高度角の tan(> 0)
			reach = std::fmin(heightRange / std::fmax(tanElevation, 1e-4f), std::fmax(params.casterReach, 0.0f));
		}
		float casterDepthMin{ receiverDepthMin };
		for (uint32_t corner{ 0 }; corner < 8; ++corner)
		{
			const Vector3f base{ (corner & 1u) ? cx + r : cx - r, (corner & 2u) ? maxYTerrain : minY, (corner & 4u) ? cz + r : cz - r };
			const Vector3f p{ base + reachDir * reach };
			casterDepthMin = std::fmin(casterDepthMin, Dot3(lightForward, p - center));
		}

		// ---- 深度幅の下限(平坦地 × 真上の太陽で幅ゼロにしない)。両側へ均等に広げる。 ----
		float depthNear{ casterDepthMin };
		float depthFar{ receiverDepthMax };
		const float minRange{ std::fmax(params.minDepthRange, 1.0f) };
		if (depthFar - depthNear < minRange)
		{
			const float pad{ 0.5f * (minRange - (depthFar - depthNear)) };
			depthNear -= pad;
			depthFar += pad;
		}
		// 法線オフセット・ラスタのバイアス分の余白(テクセル数個分)。
		const float depthMargin{ 4.0f * texelWorldSize };
		depthNear -= depthMargin;
		depthFar += depthMargin;

		// ---- テクセルスナップ(ライト基底の XY で中心を丸める)。 ----
		Vector3f snappedCenter{ center };
		{
			const float px{ Dot3(lightRight, center) };
			const float py{ Dot3(lightUp, center) };
			const float sx{ std::floor(px / texelWorldSize) * texelWorldSize };
			const float sy{ std::floor(py / texelWorldSize) * texelWorldSize };
			snappedCenter += lightRight * (sx - px) + lightUp * (sy - py);
		}

		// ---- ライト view + ortho(標準 Z)。eye = 中心から光源側へ -depthNear 戻した点(depthNear は負)。 ----
		const Vector3f eye{ snappedCenter + lightForward * depthNear };
		const float farZ{ depthFar - depthNear };
		output.viewProj = MakeOrthoStandardZ(radius, farZ) * MakeLightView(lightRight, lightUp, lightBack, eye);
		output.texelWorldSize = texelWorldSize;
		output.casterReachXZ = reach;
		output.casterReachDirXZ = reachDir;
		output.valid = true;
		return output;
	}
}
