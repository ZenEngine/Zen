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
	class SubsurfaceProfileTable;
	struct MaterialProductTexture;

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
			MaterialCollectionResidency& collections, MaterialCollectionBuffer& collectionBuffer,
			SubsurfaceProfileTable& subsurfaceProfiles);

		MaterialBindingCache(const MaterialBindingCache&) = delete;
		MaterialBindingCache& operator=(const MaterialBindingCache&) = delete;

		/**
		* ResMaterial を共有マテリアルバッファへ登録して結線を得る(Guid でキャッシュ)。パラメータブロックの
		* コピーへテクスチャ SRV を焼き込んでから登録する(未解決 SRV は invalid のまま=定数のみで描き、
		* 後着の RegisterAssetPath 時に binder が本結線を Invalidate → 再解決する)。
		*/
		[[nodiscard]] MeshMaterialBinding Resolve(const Guid& guid, const ResMaterial& material);

		//--- PSO の準備を同期点の外へ出す(§7-6 の段 3a)---
		/** true = FindOrRequest が、まだ無い PSO を作らずに要求を積む(フレーム駆動)。false = その場で作る(プレビュー・テスト・ツール)。 */
		void SetDeferredPipelines(const bool deferred) noexcept { _deferPipelines = deferred; }
		/**
		* Resolve と同じだが、結線がまだ無く、このマテリアルが使う PSO が揃っていない時は**結線を作らない**: PSO の生成の要求を積み
		* (作るのは描画フレームの頭 = MaterialShaderCache::ProcessDeferredCreations)、outPending = true にして、旧い組(再読み込み中)か
		* 既定の結線を返す。呼び手は「未解決」として待つ(揃うと CollectPipelineReady が Guid を返し、結線層が結び直す)。
		* SetDeferredPipelines(false) の時は Resolve と同じ。
		*/
		[[nodiscard]] MeshMaterialBinding FindOrRequest(const Guid& guid, const ResMaterial& material, bool& outPending);
		/** PSO の生成が進んだら、待っていたマテリアルの Guid を out へ移す(同期点で呼ぶ。まだ揃っていない物は、結び直しでまた待ちに入る)。 */
		void CollectPipelineReady(std::vector<Guid>& out);
		/** PSO を待っているマテリアルの数(撮影・テスト・診断用)。 */
		[[nodiscard]] size_t WaitingOnPipelinesCount() const noexcept { return _waitingOnPipelines.size(); }

		/** 既定マテリアル結線(DefaultPipeline + MaterialSystem の fallback オフセット)。未割当/未解決 slot 用。 */
		[[nodiscard]] MeshMaterialBinding Fallback() const;

		/**
		* キャッシュエントリを破棄する。true = エントリがあった(呼び側が使用箇所を再同期する)。
		* 使える(完全な)結線は**旧い組として保持**し、次に作る結線が完全になるまで Resolve が代わりに返す(再ロード中に
		* 既定のマテリアル/既定値へ一時的に落とさない。旧い結線が焼き込んだテクスチャの世代も保持する)。
		*/
		bool Invalidate(const Guid& guid);
		/**
		* 資産が外れた(ResourceManager::UnloadUnreferenced)ときの破棄: 結線・旧い組(superseded)・動的の写しを全部捨て、
		* テクスチャの保持も返す(Invalidate と違い、次の結線を待つ旧い組を残さない = 解放を妨げない)。
		* 材質の定数ブロック(MaterialSystem)は追記のみで返せない(既知の残り。Docs/Design/WorldPartition.md §15)。
		*/
		void Evict(const Guid& guid);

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

		/**
		* サブサーフェスのプロファイル資産の変化をシーンの表へ写す(フレーム先頭に 1 回。SyncDynamicMaterials の前)。
		* - 登録済みのプロファイルが再ロードされた(世代が進んだ)= 表の中身を差し替える(枠番号は変わらない = 結線はそのまま)。
		* - 結線時に未ロードだったプロファイルが使えるようになった = 待っていた通常の材質の結線を捨てて outChanged へ足し
		*   (呼び側が entity を再同期 = 引き直しで枠番号が入る)、個体には焼き直しの印を立てる。
		*/
		void SyncSubsurfaceProfiles(std::vector<Guid>& outChanged);

		~MaterialBindingCache();

	private:
		/** パラメータブロックのコピーへテクスチャ SRV / コレクション参照を焼き込む(Resolve と SyncDynamicMaterials の共通部)。 */
		void PatchBlock(const Guid& guid, const ResMaterial& material, std::vector<std::byte>& block);
		/** 焼いたブロックから結線の派生値(RT のアルベド近似・ストリーミング要求先)を作る(BuildBinding と個体の再焼きで共通)。 */
		void ApplyBlockDerivedFields(MeshMaterialBinding& binding, const ResMaterial& material, Span<const std::byte> block);
		/**
		* 材質が使うプロファイルの枠番号(シーンの表)。未指定 = 枠 0(既定)。初めてのプロファイルは表へ登録する。
		* 枠は結線の寿命では手放さず、シーンの寿命の間持つ(cook がプロジェクトのプロファイル数を表の枠数以下に保つので
		* 枠は尽きない。尽きたら枠 0 で描いてエラーを出す)。
		*/
		[[nodiscard]] uint32_t ResolveSubsurfaceProfileSlot(const Guid& guid, const ResMaterial& material);
		/** 待ちの表へ登録する(通常の材質だけ。個体は走査で拾う)。 */
		void RegisterWaitingOnTexture(const Guid& texture, const Guid& material, const ResMaterial& resource);
		/** キューブ欄(TextureCube Sample)の結線 1 欄(PatchBlock の分岐。既定のキューブ・待ち・同期常駐)。 */
		void PatchCubeTexture(const Guid& materialGuid, const ResMaterial& material, const MaterialProductTexture& ref,
			const Guid& textureGuid, std::vector<std::byte>& block);
		/** 結線を作って _bindings へ登録する(旧 Resolve の本体)。 */
		MeshMaterialBinding BuildBinding(const Guid& guid, const ResMaterial& material);
		/**
		* マテリアルが使う PSO を選んで binding に入れる(BuildBinding の PSO の部分。ブロックの登録・キャッシュへの登録・bulk の解放はしない
		* = PSO が揃っているかを確かめるだけの呼び出しにも使える)。false = メッシュの通常の経路を作らない種類(デカール・水・半透明)。
		*/
		bool SelectPipelines(const Guid& guid, const ResMaterial& material, MeshMaterialBinding& binding);
		/** このマテリアル(と、まだ結線していない根)が使う PSO が揃っているか。無い物は生成の要求を積む。 */
		[[nodiscard]] bool RequestPipelines(const Guid& guid, const ResMaterial& material);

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
		/** 材質ごとに最後に登録した定数ブロック(Evict で MaterialSystem へ返す。ホットリロードの旧いブロックは返さない)。 */
		struct ParamBlock final
		{
			uint32_t offset{ 0 };
			uint32_t size{ 0 };
		};
		std::unordered_map<Guid, ParamBlock> _paramBlocks{};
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
		SubsurfaceProfileTable& _subsurfaceProfileTable; // 肌のプロファイルの枠の表(シーン所有・非所有参照)
		/** 結線が参照したプロファイル(登録済みか・最後に写した世代・使えるようになるのを待つ通常の材質)。 */
		struct SubsurfaceProfileEntry final
		{
			uint32_t generation{ 0 };
			bool registered{ false };
			std::vector<Guid> waitingMaterials{};
		};
		std::unordered_map<Guid, SubsurfaceProfileEntry> _subsurfaceProfiles{};
		std::unordered_map<Guid, MeshMaterialBinding> _bindings{}; // マテリアル Guid → 結線
		std::unordered_map<Guid, BindingState> _bindingStates{};    // _bindings と同じキー
		std::unordered_map<Guid, SupersededBinding> _superseded{};  // 旧い組(新しい結線が完全になるまで)
		std::unordered_map<Guid, std::vector<Guid>> _materialsWaitingOnTexture{}; // テクスチャ Guid → 表示待ちの材質
		std::unordered_map<Guid, DynamicEntry> _dynamic{};         // 動的インスタンス Guid → 登録位置/世代
		std::vector<std::byte> _dynamicBlockScratch{};             // SyncDynamicMaterials の作業領域
		std::vector<RenderAssetKey> _deferredHoldReleases{};       // 再焼きで外した保持(描画側の写しの再同期後 = 次の同期で手放す)
		uint32_t _samplerSettingsGeneration{ 0 }; // 最後に確認したサンプラ設定の世代(CVar 変更で進む)
		bool _deferPipelines{ false };            // SetDeferredPipelines
		std::vector<Guid> _waitingOnPipelines{};  // PSO の生成を待っているマテリアル(重複なし)
		uint64_t _pipelineSerialSeen{ 0 };        // 最後に見た MaterialShaderCache::DeferredCreationSerial
	};
}
