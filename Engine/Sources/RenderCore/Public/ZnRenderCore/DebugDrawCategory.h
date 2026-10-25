#pragma once
#include <cstdint>

namespace zen
{
	/**
	* デバッグ線分の用途分類。**ビューポートのショーフラグと 1 対 1 で対応する**(写像は
	* RenderViewSettings.h の <see cref="ShowFlagForDebugCategory"/>)。
	*
	* キューの持ち主(RenderScene)が「どのビューに届くか」を決めるのに対し、こちらは
	* 「そのビューでその**種類**を出すか」を決める。Default は分類なし = ショーフラグで消えない
	* (gameplay の一時的な線など、出したい人が明示的に積んだもの)。
	*/
	enum class DebugDrawCategory : uint8_t
	{
		Default = 0,
		/** コライダー形状(ボックス/球/カプセル/メッシュコリジョン)。 */
		Collision,
		/** ライトの影響範囲(点光源の減衰球・スポットの外角コーン)。 */
		LightGizmo,
		/** リフレクションプローブの影響境界・遷移内枠・キャプチャ点。 */
		ReflectionProbeGizmo,
		/** デカールの投影ボックス。 */
		DecalGizmo,
		/** プレイヤー開始地点のカプセルと向き矢印。 */
		PlayerStartGizmo,
		/** スプラインの曲線と制御点・接線のハンドル。 */
		SplineGizmo,
		/** 地形ボリューム(TerrainPatchComponent)の足跡の輪郭。 */
		TerrainVolumeGizmo,
	};

	/** 分類の数(列挙の走査用。分類を足したら末尾の要素へ合わせる)。 */
	inline constexpr uint32_t kDebugDrawCategoryCount{ static_cast<uint32_t>(DebugDrawCategory::TerrainVolumeGizmo) + 1 };
}
