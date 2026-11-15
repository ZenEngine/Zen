#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/MeshFeature.h>
#include <ZnRenderer/SkinningFeature.h>
#include <ZnCore/Math/Vector3.h>
#include <cstdint>
#include <vector>

namespace zen
{
	class RenderScene;

	/**
	* スキンメッシュ 1 つの、描画フレーム 1 回ぶんの入力(Docs/Design/RenderThread_WorldPartition_FastGeo_Review.md §7-5 の段 4)。
	* 結線層が同期点で求めた値だけを持つ(ポーズ・境界・LOD の**計算は済んでいる**)。適用側(ApplySkinFrame)は書くだけ。
	* 配列(パレット・LOD 切替時のマテリアル)は SkinFrameUpdate の配列の中の範囲で指す。
	*/
	struct SkinFrameEntry final
	{
		SkinningHandle skinning{};
		MeshHandle mesh{};
		uint32_t lod{ 0 };
		bool lodChanged{ false };      // true = 表示ジオメトリとスキニングをこの LOD へ切り替える
		bool setPalette{ false };      // true = palettes[paletteOffset, +paletteCount) を設定する(false = 前の値のまま)
		uint32_t paletteOffset{ 0 };
		uint32_t paletteCount{ 0 };
		uint32_t materialOffset{ 0 };  // lodChanged のときだけ: materials[materialOffset, +materialCount)
		uint32_t materialCount{ 0 };
		Vector3f windowCenter{};       // dst 量子化窓(ローカル球)
		float windowRadius{ 0.0f };
		Vector3f boundsCenter{};       // メッシュの境界(ローカル球。カリング用)
		float boundsRadius{ 0.0f };
	};

	/**
	* scene 1 つぶんの、描画フレーム 1 回ぶんのスキニングの入力。**所有データだけ**を持つ(World / Component / アニメーションへの
	* ポインタは載せない)= そのままフレームパケットへ載せて、別の位相で適用できる。
	* スキンメッシュが 1 つも無いフレームでも、frameIndex は適用する(スキニングのバッファの入れ替えは毎フレーム要る)。
	*/
	struct SkinFrameUpdate final
	{
		uint64_t frameIndex{ 0 };  // 描画フレーム番号(SkinningFeature::BeginFrame へ渡す)
		uint64_t sceneEpoch{ 0 };  // 宛先 RenderScene の世代
		bool valid{ false };       // このフレームの入力が入っているか(BeginFrame を通ったか)
		std::vector<SkinFrameEntry> entries{};
		std::vector<SkinningPaletteRecord> palettes{};
		std::vector<MeshMaterialBinding> materials{};

		/** 中身を空にする(確保済みの容量は残す)。 */
		void Clear() noexcept
		{
			valid = false;
			entries.clear();
			palettes.clear();
			materials.clear();
		}
	};

	/**
	* スキニングの入力を描画シーンへ書く(描画側の仕事): バッファの入れ替え → 各スキンメッシュの LOD 切替 / パレット /
	* 量子化窓 / 境界。宛先の世代が違えば何もしない(破棄済み / 別の scene)。戻り値 = 適用したか。
	*/
	ZNRENDERER_API bool ApplySkinFrame(RenderScene& scene, const SkinFrameUpdate& update);
}
