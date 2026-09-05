#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/Vector3.h>
#include <cstdint>

namespace zen
{
	class RenderView;

	/**
	* カスケードシャドウのフィット計算(分割 + 安定化)。描画やグローバル状態から切り離した純関数群で、
	* CascadedShadowRenderer から使うと同時に単体テスト可能(RendererTests/ShadowCascadeFitTest)。
	*
	* - MakeLightView / MakeOrthoStandardZ / MakePerspectiveStandardZ はライト空間の行列ヘルパ
	*   (CSM の ortho・スポット/ポイント面の透視の両方で共有。シャドウマップは標準 Z: 近=0)。
	* - FitCascades が分割スキーム(log/uniform ブレンド)+ カスケードごとのスフィア・フィットと
	*   テクセルスナップ(カメラ移動・回転でシャドウ縁がちらつかない安定化)を行う。
	*/

	/** カスケードフィットの入力(ビュー独立の純データ)。 */
	struct CascadeFitParams final
	{
		Vector3f cameraPosition{};                    // カメラのワールド座標
		Vector3f cameraForward{};                     // 前方(単位)
		Vector3f cameraRight{};                       // 右(単位)
		Vector3f cameraUp{};                          // 上(単位)
		float tanHalfFovX{ 0.0f };                    // tan(水平 FoV/2)(透視のみ)
		float tanHalfFovY{ 0.0f };                    // tan(垂直 FoV/2)(透視のみ)
		float nearPlane{ 0.0f };                      // カメラ near(透視: 深度線形化 near/depth の near)
		Vector3f lightDirection{ 0.0f, -1.0f, 0.0f }; // 光の進行方向(正規化不要)
		// 正射影(OrthographicReverseRh)。スライスの断面は距離不変の矩形(halfWidth × halfHeight)で、
		// ビュー距離 = orthoFar - depth × (orthoFar - orthoNear)(orthoNear は負にもなる = カメラ平面の背後)。
		bool orthographic{ false };
		float orthoHalfWidth{ 0.0f };
		float orthoHalfHeight{ 0.0f };
		float orthoNear{ 0.0f };
		float orthoFar{ 0.0f };
	};

	struct ShadowCascadeFitSettings final
	{
		uint32_t resolution{ 2048 }; // カスケード 1 枚の解像度(テクセルサイズ算出用)
		float splitLambda{ 0.8f };   // 分割の log/uniform ブレンド(1=log 寄り)
		float casterMargin{ 30.0f }; // ライト後方へ near を引く距離(視錐台外キャスター)
	};

	struct CascadeFitOutput final
	{
		static constexpr uint32_t kMaxCascades{ 4 };
		Matrix44f viewProj[kMaxCascades]{};      // world→シャドウ clip(ortho・標準 Z)
		float texelWorldSize[kMaxCascades]{};    // ワールドテクセルサイズ(法線オフセットバイアス用)
		float splits[kMaxCascades]{};            // 各カスケードの far 分割距離(ビュー深度)
		float rangeNear{ 0.0f };                 // カスケード 0 の near 分割(= 使用した可視レンジの下端)
		uint32_t count{ 0 };                     // 0 = フィット不能(不正な入力)
	};

	/**
	* RenderView からカメラ基底・near・tanHalf(透視)または半幅/半高/near/far(正射影 = m[11]==0)を
	* 取り出して CascadeFitParams を作る。near は RenderView::NearPlane() を使う(行列からの近平面逆算に
	* 頼らない)。射影/ライトが不正なら false。
	*/
	[[nodiscard]] bool BuildCascadeFitParams(const RenderView& mainView, const Vector3f& lightDirection,
		CascadeFitParams& outParams);

	/**
	* 分割 + 安定化フィット。rangeNear/rangeFar は使用する可視深度レンジ(SDSM を使わないなら
	* near と shadow distance をそのまま渡す)。純関数。
	*/
	/**
	* guardFar > rangeFar のとき**ガードカスケード**: カスケード 0..N-2 を [rangeNear, rangeFar](SDSM の
	* タイトレンジ)に分割し、最終カスケードだけ [rangeFar, guardFar](全シャドウ距離)を受け持つ。
	* SDSM の readback は数フレーム遅れるため、可視レンジが急拡大した瞬間(カーテン通過等)の受光面は
	* タイトレンジの外に出る — 検知では原理的に防げない(急変自体が遅延の内側)。ガードがあれば
	* 範囲外の受光面も必ず最終カスケードに入る = 「一瞬影が消えて明るい」が構造的に起きない。
	* guardFar <= rangeFar(SDSM 無効/全レンジ)は従来どおり全段を [rangeNear, rangeFar] に分割。
	*/
	[[nodiscard]] ZNRENDERER_API CascadeFitOutput FitCascades(const CascadeFitParams& params,
		const ShadowCascadeFitSettings& settings, float rangeNear, float rangeFar, float guardFar = 0.0f);

	/** ライトの world→view(列優先・列ベクトル。行 = right/up/back、平行移動 = -dot(axis, eye))。 */
	[[nodiscard]] ZNRENDERER_API Matrix44f MakeLightView(const Vector3f& right, const Vector3f& up, const Vector3f& back,
		const Vector3f& eye);

	/** 透視投影(RH・標準 Z・正方形)。前方(-viewZ)∈[near,far] → z∈[0,1]。スポット/ポイント面用。 */
	[[nodiscard]] ZNRENDERER_API Matrix44f MakePerspectiveStandardZ(float fovYRadians, float nearZ, float farZ);

	/** 対称 ortho(RH・標準 Z)。view 空間 [-radius,+radius]²、前方(-viewZ)∈[0,farZ] → z∈[0,1]。 */
	[[nodiscard]] ZNRENDERER_API Matrix44f MakeOrthoStandardZ(float radius, float farZ);
}
