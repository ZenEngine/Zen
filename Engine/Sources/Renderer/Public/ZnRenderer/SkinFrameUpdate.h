#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/RenderSceneUpdate.h> // RenderObjectId
#include <ZnRenderer/SkinningFeature.h>   // SkinningPaletteRecord
#include <ZnCore/Math/Vector3.h>
#include <cstdint>
#include <vector>

namespace zen
{
	class RenderScene;

	/**
	* スキンメッシュ 1 つの、描画フレーム 1 回ぶんの入力(Docs/Design/RenderThread_WorldPartition_FastGeo_Review.md §7-5 の段 4)。
	* 結線層が同期点で求めた値だけを持つ(ポーズ・境界・LOD の**計算は済んでいる**)。
	* **どの欄も今フレームの値そのもの**(前のフレームとの差ではない)。「前と違うか」は適用側(ApplySkinFrame)が描画側の今の状態と
	* 比べて決める = 1 フレーム届かなくても、次のフレームの入力だけで正しい状態になる。
	* パレットは SkinFrameUpdate::palettes の中の範囲で指す。
	*/
	struct SkinFrameEntry final
	{
		RenderObjectId object{};       // スキンメッシュの描画物(SkinnedMeshState で作った物。適用側がハンドルへ引く。無い ID は飛ばす)
		uint32_t lod{ 0 };             // 今フレームの離散 LOD(表示ジオメトリとスキニング)
		bool posed{ false };           // true = palettes[paletteOffset, +paletteCount) が今フレームのポーズ / false = ポーズの供給なし(変形なし)
		uint32_t paletteOffset{ 0 };
		uint32_t paletteCount{ 0 };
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

		/** 中身を空にする(確保済みの容量は残す)。 */
		void Clear() noexcept
		{
			valid = false;
			entries.clear();
			palettes.clear();
		}
	};

	/**
	* スキニングの入力を描画シーンへ書く(描画側の仕事): バッファの入れ替え → 各スキンメッシュについて、
	*  - LOD: 今の LOD と違えば表示ジオメトリとスキニングを切り替える(マテリアルの結線はメッシュのインスタンスが持つ物を使い回す)
	*  - パレット: posed なら設定、そうでなければ前のポーズを消す(既に変形なしなら何もしない)
	*  - 量子化窓 / 境界
	* 宛先の世代が違えば何もしない(破棄済み / 別の scene)。戻り値 = 適用したか。
	*/
	ZNRENDERER_API bool ApplySkinFrame(RenderScene& scene, const SkinFrameUpdate& update);
}
