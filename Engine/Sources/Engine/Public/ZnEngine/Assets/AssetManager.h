#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnRhi/RhiFwd.h>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace zen
{
	class StaticMeshAsset;
	class MaterialAsset;
	class TextureAsset;

	/**
	* runtime アセットの所有 + 解決(load/cache)を担う最小マネージャ。
	*
	* 責務: アセットの**寿命所有**・**キー(path)での解決とキャッシュ(=共有)**。アプリ/合成ルートは
	* ここ経由でアセットを得る(自前で所有しない)。GPU リソースを持つアセットの破棄に device が要るため
	* device を ctor で受け取り、デストラクタで所有アセットを破棄する(**device 破棄より前に本マネージャを破棄すること**)。
	*
	* 注: 今回は作り込まない。型ごとの concrete API(LoadStaticMesh)で十分。AssetTypeId 駆動の汎用
	* レジストリ/Guid 解決/非同期/参照カウントは次段。シングルトンにせず Engine/RuntimeContext が所有し参照を渡す。
	*/
	class AssetManager final
	{
	public:
		explicit AssetManager(rhi::Device& device) : _device{ device } {}
		ZNENGINE_API ~AssetManager();

		AssetManager(const AssetManager&) = delete;
		AssetManager& operator=(const AssetManager&) = delete;

		/** path をキーにロードする。既ロードならキャッシュ(同一アセット=共有)を返す。失敗で nullptr。 */
		[[nodiscard]] ZNENGINE_API const StaticMeshAsset* LoadStaticMesh(const char8_t* path);

		/** 外部生成(procedural/fallback 等)の StaticMeshAsset を所有させ、安定参照を返す。 */
		[[nodiscard]] ZNENGINE_API const StaticMeshAsset* AddStaticMesh(const char8_t* key, StaticMeshAsset&& asset);

		/** MaterialAsset を所有させ、安定参照を返す(GPU を持たない=破棄に device 不要)。 */
		[[nodiscard]] ZNENGINE_API const MaterialAsset* AddMaterial(MaterialAsset&& asset);

		/** cooked テクスチャ .znasset を path をキーにロードする(キャッシュ=共有)。失敗で nullptr。 */
		[[nodiscard]] ZNENGINE_API const TextureAsset* LoadTexture(const char8_t* path);

		/** 外部生成(procedural 等)の TextureAsset を所有させ、安定参照を返す(GPU 所有=dtor で Destroy)。 */
		[[nodiscard]] ZNENGINE_API const TextureAsset* AddTexture(const char8_t* key, TextureAsset&& asset);

	private:
		rhi::Device& _device;
		// key(path / synthetic)→ アセット所有。unique_ptr でポインタ安定(参照は再ロードで無効化しない)。
		std::unordered_map<std::u8string, std::unique_ptr<StaticMeshAsset>> _staticMeshes{};
		std::unordered_map<std::u8string, std::unique_ptr<TextureAsset>> _textures{}; // GPU 所有(dtor で Destroy)
		std::vector<std::unique_ptr<MaterialAsset>> _materials{}; // 識別/所有のみ(path 解決はまだ)
	};
}
