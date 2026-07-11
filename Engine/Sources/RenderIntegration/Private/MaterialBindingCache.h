#pragma once
#include <ZnRenderer/MeshFeature.h> // MeshMaterialBinding
#include <ZnCore/Misc/Guid.h>
#include <unordered_map>

namespace zen
{
	class MaterialSystem;
	class MaterialShaderCache;
	class ResMaterial;
	class ResourceManager;
	class TextureRenderCache;

	/**
	* マテリアル(Guid)→ 描画結線 {PSO, パラメータオフセット, RT 近似} の解決キャッシュ。
	* 同じマテリアルは 1 レコード/1 PSO を共有(パラメータブロック登録 + 生成 PS の hash 解決 +
	* **テクスチャ SRV の焼き込み**をここに集約する。ResMaterial は未焼き込みの生ブロックを持つだけ=
	* Engine は Renderer を知らない)。
	* Invalidate はエントリ破棄のみ(使用箇所の再同期は呼び側 = RenderSceneBinder の責務)。
	* メッシュレット等でパス permutation が増える場合も、結線の追加はこのクラスに閉じる。
	*/
	class MaterialBindingCache final
	{
	public:
		MaterialBindingCache(ResourceManager& resources, TextureRenderCache& textures,
			MaterialSystem& materials, MaterialShaderCache& shaders);

		MaterialBindingCache(const MaterialBindingCache&) = delete;
		MaterialBindingCache& operator=(const MaterialBindingCache&) = delete;

		/**
		* ResMaterial を共有マテリアルバッファへ登録して結線を得る(Guid でキャッシュ)。パラメータブロックの
		* コピーへテクスチャ SRV を焼き込んでから登録する(未解決 SRV は invalid のまま=定数のみで描き、
		* 後着の RegisterAssetPath 時に binder が本結線を Invalidate → 再解決する)。
		*/
		[[nodiscard]] MeshMaterialBinding Resolve(const Guid& guid, const ResMaterial& material);

		/** 既定マテリアル結線(DefaultPipeline + MaterialSystem の fallback オフセット)。未割当/未解決 slot 用。 */
		[[nodiscard]] MeshMaterialBinding Fallback() const;

		/** キャッシュエントリを破棄する。true = エントリがあった(呼び側が使用箇所を再同期する)。 */
		bool Invalidate(const Guid& guid);

	private:
		ResourceManager& _resources;     // テクスチャ参照 Guid の解決(非所有参照)
		TextureRenderCache& _textures;   // Guid→GPU テクスチャ(SRV)のブリッジキャッシュ(非所有参照)
		MaterialSystem& _materials;      // 共有マテリアルパラメータバッファ(RenderSystem 所有・非所有参照)
		MaterialShaderCache& _shaders;   // マテリアルシェーダ PSO キャッシュ(RenderSystem 所有・非所有参照)
		std::unordered_map<Guid, MeshMaterialBinding> _bindings{}; // マテリアル Guid → 結線
	};
}
