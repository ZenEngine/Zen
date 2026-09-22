#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/PostProcess/PostProcessSnapshot.h>
#include <ZnRenderer/PostProcess/PostProcessVolumeFeature.h>
#include <ZnCore/Math/Vector3.h>
#include <cstdint>

/**
* view 1 つぶんのポストプロセスの解決(Docs/Design/PostProcessRegistry.md §6 / PostProcessVolume.md §6)。
* 同期点(ViewportRenderer)で毎フレーム呼ぶ。World / Component / CVar の生状態はここでは読まず、入力は全て値で受ける
* (開発用 CVar だけは ApplyDevelopmentOverrides が Renderer 内で 1 回読む)。
*
* 合成順(後が勝つ):
*   登録既定値 → view 基底 → Scene の Volume 群(Priority 昇順、alpha = Weight × 空間重み)→ カメラ層(alpha = カメラの Weight)
*   → 開発用の強制値(r.DOF 2 等)
*/
namespace zen
{
	struct PostProcessResolveInputs final
	{
		const PostProcessSnapshot* base{ nullptr };            // view 基底(Override 付き)。null = なし
		const PostProcessVolumeFeature* scene{ nullptr };      // Volume / カメラのレコード。null = シーンなし
		bool hasPosition{ false };                             // false = Local Volume は評価しない(Global と基底だけ)
		Vector3f position{ 0.0f, 0.0f, 0.0f };                 // Volume の判定位置(カメラ位置)
		uint64_t cameraEntityRaw{ 0 };                         // view の出どころ Entity(0 = カメラ層なし)
	};

	/** 上の順で out を組み立てる(out は Reset される)。 */
	ZNRENDERER_API void ResolvePostProcess(const PostProcessResolveInputs& inputs, PostProcessSnapshot& out);

	/**
	* 開発用 CVar の強制値を解決結果へ適用する(r.DOF 2 / r.MotionBlur 2 の強制 On と光学値、r.AutoExposure.Compensation の EV 差分)。
	* キルスイッチ(r.Bloom 0 等)はここでは扱わない(実行許可は各ノードの gate)。同期点で 1 回だけ読む =
	* 同じフレームの全 view が同じ値を見る。
	*/
	ZNRENDERER_API void ApplyDevelopmentPostProcessOverrides(PostProcessSnapshot& resolved);
}
