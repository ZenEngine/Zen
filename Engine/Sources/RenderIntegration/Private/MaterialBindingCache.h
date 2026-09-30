#pragma once
#include <ZnRenderer/MeshFeature.h> // MeshMaterialBinding
#include <ZnRenderer/RenderAssetKey.h>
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

		/**
		* キャッシュエントリを破棄する。true = エントリがあった(呼び側が使用箇所を再同期する)。
		* 使える(完全な)結線は**旧い組として保持**し、次に作る結線が完全になるまで Resolve が代わりに返す(再ロード中に
		* 既定のマテリアル/既定値へ一時的に落とさない。旧い結線が焼き込んだテクスチャの世代も保持する)。
		*/
		bool Invalidate(const Guid& guid);

		/**
		* サンプラ設定(r.Material.MaxAnisotropy 等)が前回の呼び出し以降に変わっていたら、全結線を破棄して
		* 破棄した材質 Guid を outInvalidated へ追加する(呼び側 = RenderSceneBinder がそれらの使用箇所を再同期する)。
		* 変更が無ければ何もしない。フレーム先頭に 1 回呼ぶ。
		*/
		void CollectSamplerSettingsChanges(std::vector<Guid>& outInvalidated);

		/**
		* テクスチャ texture の待ち(資源の未ロード・GPU の表示待ち・再ロード中の旧世代の代用)で既定値のまま結線した
		* **通常の**材質を outMaterials へ移す(呼び側 = RenderSceneBinder がテクスチャの Ready・失敗・常駐状態の変化で
		* 結線を捨てて引き直す)。動的インスタンスは載らない(MarkDynamicInstancesUsingTexture)。
		*/
		void TakeMaterialsWaitingOnTexture(const Guid& texture, std::vector<Guid>& outMaterials);

		/**
		* テクスチャ texture を実効テクスチャに持つ追跡中の動的インスタンスに「焼き直し」の印を立てる(次の SyncDynamicMaterials で
		* 世代に依らず焼き直す = 結線は捨てない)。契機はテクスチャの Ready(再ロードを含む)・失敗・GPU 常駐状態の変化
		* (DynamicMaterialInstance.md §5)。
		*/
		void MarkDynamicInstancesUsingTexture(const Guid& texture);

		/**
		* Dynamic Material Instance(DynamicMaterialInstance.md)の値の変化を GPU 側へ写す(フレーム先頭に 1 回)。
		* Resolve 済みの動的インスタンスごとに ResMaterial::DynamicGeneration を比べ、進んでいればテクスチャ/コレクション
		* 参照を焼き直したブロックで登録済みの位置を**その場で**更新する(MaterialSystem::UpdateBlock。PSO/結線は不変)。
		* 資産が消えていれば追跡から外す。MarkDynamicInstancesUsingTexture の印が立った個体も世代に依らず焼き直す。
		* 描画側の写し(結線の派生値 = RT のアルベド近似・ストリーミング要求先、または旧い組 → 新しい結線への切り替え)が
		* 変わった材質の Guid を outChanged へ足す(呼び側が Reloaded として entity を再同期する。結線は捨てない)。
		*/
		void SyncDynamicMaterials(std::vector<Guid>& outChanged);

		~MaterialBindingCache();

	private:
		/** パラメータブロックのコピーへテクスチャ SRV / コレクション参照を焼き込む(Resolve と SyncDynamicMaterials の共通部)。 */
		void PatchBlock(const Guid& guid, const ResMaterial& material, std::vector<std::byte>& block);
		/** 焼いたブロックから結線の派生値(RT のアルベド近似・ストリーミング要求先)を作る(BuildBinding と個体の再焼きで共通)。 */
		void ApplyBlockDerivedFields(MeshMaterialBinding& binding, const ResMaterial& material, Span<const std::byte> block);
		/** 待ちの表へ登録する(通常の材質だけ。個体は走査で拾う)。 */
		void RegisterWaitingOnTexture(const Guid& texture, const Guid& material, const ResMaterial& resource);
		/** 結線を作って _bindings へ登録する(旧 Resolve の本体)。 */
		MeshMaterialBinding BuildBinding(const Guid& guid, const ResMaterial& material);

		/**
		* 結線の状態: 作った材質の世代、完全か(焼き込んだテクスチャが全て新しい世代で表示できる = 表示待ち・旧世代の代用・
		* 読み込み失敗が無い)、焼き込んだテクスチャの世代(保持している)。
		*/
		struct BindingState final
		{
			uint32_t generation{ 0 };
			bool complete{ true };
			std::vector<RenderAssetKey> heldTextures{};
		};
		/** 旧い組(Invalidate 時点で完全だった結線)。新しい結線が完全になるまで代わりに返す。 */
		struct SupersededBinding final
		{
			MeshMaterialBinding binding{};
			std::vector<RenderAssetKey> heldTextures{};
		};
		void ReleaseHolds(std::vector<RenderAssetKey>& held);

		// PatchBlock の出力(作成中の結線の完全性と、焼き込んだテクスチャの世代)。
		bool _patchIncomplete{ false };
		std::vector<RenderAssetKey> _patchHeld{};

		/** 追跡中の動的インスタンス(Guid → 登録位置と最後に写した世代)。 */
		struct DynamicEntry final
		{
			uint32_t paramOffset{ 0 };
			uint32_t generation{ 0 };
			bool repatchPending{ false }; // 使っているテクスチャが使えるようになった(世代に依らず次の同期で焼き直す)
		};

		ResourceManager& _resources;     // テクスチャ参照 Guid の解決(非所有参照)
		TextureResidency& _textures;     // テクスチャ GPU 常駐化(実体はリソース自身が所有・非所有参照)
		MaterialSystem& _materials;      // 共有マテリアルパラメータバッファ(RenderSystem 所有・非所有参照)
		MaterialShaderCache& _shaders;   // マテリアルシェーダ PSO キャッシュ(RenderSystem 所有・非所有参照)
		SamplerCache& _samplers;         // 動的サンプラ(アドレスモード+フィルタ → bindless index。RenderSystem 所有・非所有参照)
		MaterialCollectionResidency& _collections; // Material Parameter Collection の値 → レジスタ範囲(bridge 所有・非所有参照)
		MaterialCollectionBuffer& _collectionBuffer; // 参照欄へ焼く SRV(RenderSystem 所有・非所有参照)
		std::unordered_map<Guid, MeshMaterialBinding> _bindings{}; // マテリアル Guid → 結線
		std::unordered_map<Guid, BindingState> _bindingStates{};    // _bindings と同じキー
		std::unordered_map<Guid, SupersededBinding> _superseded{};  // 旧い組(新しい結線が完全になるまで)
		std::unordered_map<Guid, std::vector<Guid>> _materialsWaitingOnTexture{}; // テクスチャ Guid → 表示待ちの材質
		std::unordered_map<Guid, DynamicEntry> _dynamic{};         // 動的インスタンス Guid → 登録位置/世代
		std::vector<std::byte> _dynamicBlockScratch{};             // SyncDynamicMaterials の作業領域
		std::vector<RenderAssetKey> _deferredHoldReleases{};       // 再焼きで外した保持(描画側の写しの再同期後 = 次の同期で手放す)
		uint32_t _samplerSettingsGeneration{ 0 }; // 最後に確認したサンプラ設定の世代(CVar 変更で進む)
	};
}
