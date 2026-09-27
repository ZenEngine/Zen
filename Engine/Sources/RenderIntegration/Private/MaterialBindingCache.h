#pragma once
#include <ZnRenderer/MeshFeature.h> // MeshMaterialBinding
#include <ZnCore/Misc/Guid.h>
#include <unordered_map>
#include <vector>

namespace zen
{
	class MaterialSystem;
	class MaterialShaderCache;
	class ResMaterial;
	class ResourceManager;
	class SamplerCache;
	class TextureResidency;
	class MaterialCollectionResidency;
	class MaterialCollectionBuffer;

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
		MaterialBindingCache(ResourceManager& resources, TextureResidency& textures,
			MaterialSystem& materials, MaterialShaderCache& shaders, SamplerCache& samplers,
			MaterialCollectionResidency& collections, MaterialCollectionBuffer& collectionBuffer);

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

		/**
		* サンプラ設定(r.Material.MaxAnisotropy 等)が前回の呼び出し以降に変わっていたら、全結線を破棄して
		* 破棄した材質 Guid を outInvalidated へ追加する(呼び側 = RenderSceneBinder がそれらの使用箇所を再同期する)。
		* 変更が無ければ何もしない。フレーム先頭に 1 回呼ぶ。
		*/
		void CollectSamplerSettingsChanges(std::vector<Guid>& outInvalidated);

		/**
		* Dynamic Material Instance(DynamicMaterialInstance.md)の値の変化を GPU 側へ写す(フレーム先頭に 1 回)。
		* Resolve 済みの動的インスタンスごとに ResMaterial::DynamicGeneration を比べ、進んでいればテクスチャ/コレクション
		* 参照を焼き直したブロックで登録済みの位置を**その場で**更新する(MaterialSystem::UpdateBlock。PSO/結線は不変)。
		* 資産が消えていれば追跡から外す。
		*/
		void SyncDynamicMaterials();

	private:
		/** パラメータブロックのコピーへテクスチャ SRV / コレクション参照を焼き込む(Resolve と SyncDynamicMaterials の共通部)。 */
		void PatchBlock(const Guid& guid, const ResMaterial& material, std::vector<std::byte>& block);

		/** 追跡中の動的インスタンス(Guid → 登録位置と最後に写した世代)。 */
		struct DynamicEntry final
		{
			uint32_t paramOffset{ 0 };
			uint32_t generation{ 0 };
		};

		ResourceManager& _resources;     // テクスチャ参照 Guid の解決(非所有参照)
		TextureResidency& _textures;     // テクスチャ GPU 常駐化(実体はリソース自身が所有・非所有参照)
		MaterialSystem& _materials;      // 共有マテリアルパラメータバッファ(RenderSystem 所有・非所有参照)
		MaterialShaderCache& _shaders;   // マテリアルシェーダ PSO キャッシュ(RenderSystem 所有・非所有参照)
		SamplerCache& _samplers;         // 動的サンプラ(アドレスモード+フィルタ → bindless index。RenderSystem 所有・非所有参照)
		MaterialCollectionResidency& _collections; // Material Parameter Collection の値 → レジスタ範囲(bridge 所有・非所有参照)
		MaterialCollectionBuffer& _collectionBuffer; // 参照欄へ焼く SRV(RenderSystem 所有・非所有参照)
		std::unordered_map<Guid, MeshMaterialBinding> _bindings{}; // マテリアル Guid → 結線
		std::unordered_map<Guid, DynamicEntry> _dynamic{};         // 動的インスタンス Guid → 登録位置/世代
		std::vector<std::byte> _dynamicBlockScratch{};             // SyncDynamicMaterials の作業領域
		uint32_t _samplerSettingsGeneration{ 0 }; // 最後に確認したサンプラ設定の世代(CVar 変更で進む)
	};
}
