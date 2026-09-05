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
		// ---- カメラの基底(world→view の逆行列から right/up/forward と位置を取り出す)。 ----
		float v[16];
		const Matrix44f viewToWorld{ mainView.WorldToView().InverseFast() };
		std::memcpy(v, &viewToWorld, sizeof(v));
		outParams.cameraPosition = Vector3f{ v[12], v[13], v[14] };
		outParams.cameraRight = Vector3f{ v[0], v[1], v[2] };
		outParams.cameraUp = Vector3f{ v[4], v[5], v[6] };
		outParams.cameraForward = Vector3f{ -v[8], -v[9], -v[10] };

		// ---- 射影パラメータ(tanHalf は view→clip の対角から)。near は RenderView のアクセサを優先。 ----
		float p[16];
		std::memcpy(p, &mainView.ViewToClip(), sizeof(p));
		if (p[0] == 0.0f || p[5] == 0.0f)
		{
			return false; // 射影未設定
		}
		outParams.lightDirection = lightDirection;
		if (p[11] == 0.0f)
		{
			// 正射影(OrthographicReverseRh): m[0]=1/halfW, m[5]=1/halfH, m[10]=1/(far-near), m[14]=far/(far-near)。
			if (p[10] == 0.0f)
			{
				return false;
			}
			const float range{ 1.0f / p[10] };
			outParams.orthographic = true;
			outParams.orthoHalfWidth = 1.0f / p[0];
			outParams.orthoHalfHeight = 1.0f / p[5];
			outParams.orthoFar = p[14] * range;
			outParams.orthoNear = outParams.orthoFar - range;
			outParams.nearPlane = 1.0f; // 未使用(FitCascades の入力検証を通すためのダミー)
			return range > 0.0f;
		}
		outParams.tanHalfFovX = 1.0f / p[0];
		outParams.tanHalfFovY = 1.0f / p[5];
		// PerspectiveInfiniteReverseRh では列3 の z 成分 = near。アクセサ値が未設定(<=0)ならこれへフォールバック。
		const float accessorNear{ mainView.NearPlane() };
		outParams.nearPlane = (accessorNear > 0.0f) ? accessorNear : p[14];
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
		const Vector3f lightRight{ Vector3f::Cross(seed, lightForward).NormalizedUnsafe() };
		const Vector3f lightUp{ Vector3f::Cross(lightForward, lightRight) };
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
}
