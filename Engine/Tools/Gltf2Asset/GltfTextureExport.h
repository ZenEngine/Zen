#pragma once
#include <string>
#include <unordered_map>
#include <unordered_set>

struct tg3_model;

namespace zen
{
	/**
	* glTF image → C# TextureImporter(.tga/.png のみ)が読める **絶対 .png パス** への解決。
	* - 外部 .png ファイル参照 → ソース隣の絶対パスをそのまま返す(コピーなし)
	* - GLB 埋め込み(bufferView)/ data-URI / .jpg 等 → エンコード済み bytes を取り出して
	*   stb でデコードし、<outputDir>/textures/<stem>.png へ書き出してその絶対パスを返す
	*   (tinygltf v3 は画像をデコードしない設計 — bytes 取り出しは利用側の責務)。
	* 解決不能は空文字(呼び出し側がマテリアルをテクスチャ無しへフォールバック)。
	* 同じ image は 1 回だけ書く(image index キャッシュ)。
	*
	* 絶対パスが有効な根拠: C# 側は SceneImportOutcome が一時出力 dir を Compose 完了まで保持し、
	* ResolveTextureAsync の候補に絶対パスがある(SceneAssetPipeline)。
	*/
	class GltfTextureExporter final
	{
	public:
		GltfTextureExporter(const tg3_model& model, std::string sourceDir, std::string outputDir);

		/** image index → 絶対 .png パス(不可なら空)。 */
		[[nodiscard]] std::string ResolvePng(int32_t imageIndex);

	private:
		const tg3_model& _model;
		std::string _sourceDir{};
		std::string _outputDir{};
		std::unordered_map<int32_t, std::string> _cache{};
		std::unordered_set<std::string> _usedStems{};
	};
}
