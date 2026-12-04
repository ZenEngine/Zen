#pragma once
#include <ZnRenderIntegration/RenderIntegrationApi.h>
#include <ZnAsset/AssetFile.h> // AssetRefUsage(参照の使われ方の宣言)
#include <ZnRenderer/MeshFeature.h> // MeshMaterialBinding(結線レコード)
#include <ZnRenderer/TerrainGenerationRef.h> // 地形世代の保持ハンドル(HoldTerrain)
#include <ZnRenderer/RenderAssetKey.h>        // 準備中の地形ジョブのキー
#include <ZnRenderer/RenderMeshSystem.h>      // PrepareRequest / PrepareResult(メッシュの準備の要求と結果)
#include <ZnEngine/Assets/Resource.h>         // TResourcePtr(準備中の資産のピン。ResStaticMesh は前方宣言のまま)
#include <ZnCore/Tasks/TaskSystem.h>          // TaskHandle(地形 bulk 読みのワーカージョブ)
#include <unordered_map>
#include <ZnRhi/RhiFwd.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Containers/Span.h>
#include <memory>
#include <vector>

namespace zen
{
	class TextureMipReader; // RenderIntegration/Private/TextureMipReader.h
	class MaterialBindingCache;
	class MaterialCollectionResidency;
	class RenderMeshSystem;
	class RenderScene;
	class RenderTextureSystem;
	class RenderTerrainSystem;
	class ResTerrain;
	class TerrainRenderResource;
	class ResMaterial;
	class ResSkinnedMesh;
	class ResStaticMesh;
	class ResTexture;
	class ResTextureCube;
	class ResourceManager;
	class SkinnedMeshRenderResource;
	class StaticMeshRenderResource;
	class TextureResidency;

	/**
	* **Guid→GPU 実体のブリッジ**(結線層の中核)。Engine の Res* は純 CPU データで Renderer を知らず、
	* GPU 化の解決(頂点/インデックスバッファ・テクスチャ+SRV・マテリアル結線)はここが窓口になる。
	* GPU 実体の所有者は renderer 側のグローバルシステム(RenderMeshSystem / RenderTextureSystem =
	* RenderSystem 配下・Guid+世代キー・**全シーン共有**)で、per-scene に持つのはマテリアル結線
	* (per-scene の MaterialSystem へレコードを焼くため)だけ。
	*
	* hot-reload: `Invalidate*` はエントリを retire 列へ移すだけ(即破棄しない)。呼び側(binder)が
	* 同一呼び出し内で使用箇所を再バインドし、旧実体は `EndFrame`(フレーム末)で Destroy される
	* (GPU 実体の解放はさらに RHI の遅延破棄がフェンスで守る=インフライト安全)。
	*
	* 所有は WorldRenderAttachment(device より先に破棄)。RenderSceneBinder(コンポーネント同期)と
	* DevContent(fallback 合成)が消費する。
	*/
	class ZNRENDERINTEGRATION_API RenderResourceBridge final
	{
	public:
		RenderResourceBridge(ResourceManager& resources, RenderScene& scene,
			RenderTextureSystem& renderTextures, RenderMeshSystem& renderMeshes, RenderTerrainSystem& renderTerrains);
		~RenderResourceBridge();

		RenderResourceBridge(const RenderResourceBridge&) = delete;
		RenderResourceBridge& operator=(const RenderResourceBridge&) = delete;

		/** メッシュ CPU データ → GPU 実体(Guid キャッシュ)。データ無し/生成失敗は nullptr。**その場で GPU 実体を作る**。 */
		[[nodiscard]] const StaticMeshRenderResource* ResolveMesh(const ResStaticMesh& mesh);

		//--- メッシュの GPU への準備(Docs/Design/RenderThread_WorldPartition_FastGeo_Review.md §7-6 の段 2)---
		/** 準備のしかた。Immediate = 要求した時点でその場で作る(テスト・ツール)。Deferred = 要求を積み、描画側の準備の段で作る。 */
		enum class MeshPreparation : uint8_t
		{
			Immediate,
			Deferred,
		};
		/** メッシュの GPU 実体と、マテリアルの PSO の両方の準備のしかたを決める(マテリアル = FindOrRequestMaterial)。 */
		void SetMeshPreparation(MeshPreparation mode) noexcept;
		[[nodiscard]] MeshPreparation GetMeshPreparation() const noexcept { return _meshPreparation; }
		/**
		* 準備済みの GPU 実体を返す。まだなら準備を要求して nullptr を返す(同じ資産の要求は 1 回だけ)。
		* nullptr を受けた結線は「未解決」のまま待つ: 準備が終わると、資産の Ready と同じ通知で結び直される
		* (RenderSceneBinder::OnMeshPreparationResults)。Immediate のときは ResolveMesh と同じ(その場で作る)。
		* 同期点の中で呼んでも、Deferred なら GPU の生成は走らない。
		*/
		[[nodiscard]] const StaticMeshRenderResource* FindOrRequestMesh(const ResStaticMesh& mesh);
		/** メッシュの GPU への準備の状態(待つ側が「待てば来るか」を見分ける)。 */
		enum class MeshReadiness : uint8_t
		{
			Ready,       // 準備済み(FindOrRequestMesh が実体を返す)
			Preparing,   // 要求済み・結果待ち(待てば Ready か Unavailable になる)
			Unavailable, // 準備できない(描画データなし・CPU の中身が無い・生成に失敗)。待っても来ない
		};
		/** FindOrRequestMesh と同じく、まだなら準備を要求する。返すのは状態(World Partition のセルの準備が、待つかどうかを決める)。 */
		[[nodiscard]] MeshReadiness RequestMesh(const ResStaticMesh& mesh);
		/** 積んだ準備の要求を out へ移す(フレーム駆動側がフレームパケットへ載せる)。true = 1 件以上移した。 */
		bool TakePendingMeshPreparations(std::vector<RenderMeshSystem::PrepareRequest>& out);
		/**
		* スキンメッシュ版(FindOrRequestMesh と同じ約束): 準備済みの GPU 実体を返す。まだなら準備を要求して nullptr。
		* Immediate のときは ResolveSkinnedMesh と同じ(その場で作る)。
		*/
		[[nodiscard]] const SkinnedMeshRenderResource* FindOrRequestSkinnedMesh(const ResSkinnedMesh& mesh);
		bool TakePendingSkinnedMeshPreparations(std::vector<RenderMeshSystem::SkinnedPrepareRequest>& out);
		/**
		* 準備を頼んで、まだ結果を受け取っていないメッシュ(静的 + スキン)の数。ゲーム側の表だけを数える(描画側は読まない)。
		* 撮影の待ち合わせ用(サムネイル: 0 になるまで、メッシュはまだ絵に出ていない)。
		*/
		[[nodiscard]] size_t PendingMeshPreparationCount() const noexcept
		{
			return _preparingMeshes.size() + _preparingSkinnedMeshes.size();
		}
		/**
		* 準備の結果を受け取る(フレーム駆動側 → 結線層。描画の走っていない時)。自分が要求したキーについて、資産のピンを外し、
		* できた物は CPU の bulk を捨てる。準備ができた資産の Guid を outReady へ足す(呼び手が結び直しの通知にする)。
		*/
		void CompleteMeshPreparations(Span<const RenderMeshSystem::PrepareResult> results, std::vector<Guid>& outReady,
			std::vector<Guid>& outSkinnedReady);
		/**
		* 静的メッシュの 1 世代の GPU 実体の退役を積む(その世代の資産がゲーム側で消えた。§7-6)。その場では退役させない:
		* その世代を使っていた描画物の差し替え / 取り外しが描画側へ適用された後に退役させる
		* (フレーム駆動 = TakePendingMeshRetires → MeshRetireFramePacket。その場の適用 = ApplyPendingMeshRetires)。
		*/
		void QueueMeshRetire(const RenderAssetKey& key);
		/** スキンメッシュ版(同じ約束)。 */
		void QueueSkinnedMeshRetire(const RenderAssetKey& key);
		/** 積んだ退役を out(静的)/ outSkinned へ移す(フレーム駆動側がフレームパケットへ載せる)。true = 1 件以上移した。 */
		bool TakePendingMeshRetires(std::vector<RenderAssetKey>& out, std::vector<RenderAssetKey>& outSkinned);
		/** 積んだ退役をその場で行う(テスト・ツール。scene の更新を適用した後に呼ぶ)。 */
		void ApplyPendingMeshRetires();
		/**
		* 資産の解決に使った時間の累計(秒)と回数。計測用(同期点の内訳 = stats.SyncPoint が、前後の差を取る)。
		* material = ResolveMaterial(PSO の生成・パラメータブロック・テクスチャの焼き込み)、mesh = ResolveMesh / FindOrRequestMesh /
		* ResolveSkinnedMesh、texture = ResolveTexture / ResolveTextureCube。
		*/
		struct ResolveCost final
		{
			double materialSeconds{ 0.0 };
			double meshSeconds{ 0.0 };
			double textureSeconds{ 0.0 };
			uint64_t materialCalls{ 0 };
			uint64_t meshCalls{ 0 };
			uint64_t textureCalls{ 0 };
		};
		[[nodiscard]] const ResolveCost& GetResolveCost() const noexcept { return _resolveCost; }
		/** 準備を要求して結果を待っている資産の数(静的 + スキン。テスト・診断用)。 */
		[[nodiscard]] size_t PreparingMeshCount() const noexcept { return _preparingMeshes.size() + _preparingSkinnedMeshes.size(); }

		/** スキンメッシュ CPU データ → GPU 実体(Guid キャッシュ)。データ無し/生成失敗は nullptr。 */
		[[nodiscard]] const SkinnedMeshRenderResource* ResolveSkinnedMesh(const ResSkinnedMesh& mesh);

		/**
		* テクスチャを GPU 常駐化して bindless SRV を返す(失敗は InvalidBindlessIndex)。
		* GPU 実体は RenderTextureSystem(RenderSystem 配下・Guid+世代キー)が所有=プロセス 1 個・
		* 全シーン共有(どのシーンの bridge から呼んでも同じ実体に常駐する)。
		*/
		[[nodiscard]] uint32_t ResolveTexture(const ResTexture& texture);
		/**
		* 使われ方の宣言(ResourceManager::GetDeclaredUsage)に従って、バインドを待たずに GPU 実体と常駐要求を用意する
		* (FullMipResidency = 全 mip の常駐要求を結び付ける)。宣言が無ければ何もしない。依存解決の直後(テクスチャが
		* Ready になった / ロード済みの資産へ宣言が来た)に RenderSceneBinder が呼ぶ。同期の読み込みはしない。
		*/
		void PrepareDeclaredTexture(const ResTexture& texture, AssetRefUsage usage);

		/** キューブテクスチャ(環境マップ)版(TextureCube ビュー SRV)。 */
		[[nodiscard]] uint32_t ResolveTextureCube(const ResTextureCube& texture);

		/**
		* 地形 CPU データ(product view + bulk)→ GPU 実体(Guid+世代キャッシュ。全シーン共有)。層テクスチャは
		* ここで bindless index へ解決する(未ロードの層は無効 index=シェーダが定数色)。データ無し/生成失敗は nullptr。
		*/
		[[nodiscard]] const TerrainRenderResource* ResolveTerrain(const ResTerrain& terrain);
		/**
		* 地形 GPU 実体の **非同期の準備**(ResourceGenerationSwap.md §2.2)。bulk 読み(全ノードの高さ/ID/WorldData)を
		* ワーカーで行い、完了後の呼び出しでメインスレッドが GPU 実体を作る(テクスチャ生成 + upload の enqueue = RHI は
		* メインスレッドから)。冪等(毎フレーム呼んでよい)。常駐済み = Ready。置き換え済みの世代 / 生成失敗 = Failed。
		* TaskSystem が無ければ同期(ResolveTerrain と同じ)。
		*/
		enum class TerrainPrepareResult : uint8_t { Preparing, Ready, Failed };
		[[nodiscard]] TerrainPrepareResult PrepareTerrain(const ResTerrain& terrain);
		/** 準備中/準備済みのジョブを捨てる(採用されなかった世代)。走っているワーカーは安全に終わる(ジョブが資産をピンする)。 */
		void DiscardTerrainPrepare(const ResTerrain& terrain);
		/** bulk 読みのワーカー(null = 同期)。EngineLoop が注入する。 */
		void SetTaskSystem(TaskSystem* tasks) noexcept { _tasks = tasks; }
		/**
		* 常駐中の地形 GPU 実体を **参照するだけ**(無ければ nullptr。生成も bulk 読みもしない)。世代の確認・状態の問い合わせ・
		* 「binder がもう解決したか」の判定はこちら。ResolveTerrain(生成)は資産を所有する binder の Sync だけが呼ぶ。
		*/
		[[nodiscard]] const TerrainRenderResource* FindTerrain(const ResTerrain& terrain) const noexcept;
		/**
		* 地形 GPU 実体を保持する(ResourceGenerationSwap.md §2.6)。resource は Resolve/Find の戻り値。保持している間
		* その世代は破棄されない。使う側(TerrainFeature インスタンス / 編集セッション / 植生の結線)は生ポインタでなく
		* これを持つ。所有外なら空。
		*/
		[[nodiscard]] TerrainGenerationRef HoldTerrain(const TerrainRenderResource& resource);
		/**
		* 常駐中の地形実体 1 ノードの WorldData u8 層(スロット 4..15)を上書きする(エディタの WorldData ペイント。
		* ProceduralLandscape.md §13.5)。resource = ResolveTerrain の戻り値。所有外は false。
		*/
		bool UploadTerrainWorldData(const TerrainRenderResource& resource, uint32_t nodeIndex, uint32_t slot, Span<const uint8_t> data);

		/**
		* マテリアル → 描画結線 {PSO, パラメータオフセット, RT 近似}(Guid キャッシュ・SRV 焼き込み込み)。
		* キーは material.SourceGuid()(他の Resolve* と同じ=Res から引く。ResourceManager が Serialize 前に設定済み)。
		*/
		[[nodiscard]] MeshMaterialBinding ResolveMaterial(const ResMaterial& material);

		/**
		* ResolveMaterial と同じだが、Deferred のとき、このマテリアルが使う PSO がまだ無ければ**結線を作らない**: PSO の生成の要求を積み
		* (作るのは描画フレームの頭)、outPending = true にして、前の結線(再読み込み中)か既定の結線を返す。呼び手は「未解決」として待つ:
		* 揃うと CollectPreparedMaterials が Guid を返し、結線層が資産の Ready と同じ通知で結び直す(§7-6 の段 3a)。
		* 待ちの通知を受けて結び直す結線(メッシュの slot = ResolveSlotMaterials、World Partition の受け手)だけが使う。
		*/
		[[nodiscard]] MeshMaterialBinding FindOrRequestMaterial(const ResMaterial& material, bool& outPending);
		/** PSO が揃って結び直せるマテリアルの Guid を out へ移す(同期点で呼ぶ)。 */
		void CollectPreparedMaterials(std::vector<Guid>& out);
		/** PSO を待っているマテリアルの数(撮影・テスト・診断用)。 */
		[[nodiscard]] size_t PreparingMaterialCount() const noexcept;

		/** 既定マテリアル結線(未割当/未解決 slot 用)。 */
		[[nodiscard]] MeshMaterialBinding FallbackMaterial() const;

		//--- hot-reload(retire へ移すのみ。true = エントリがあった=呼び側が使用箇所を再バインドする)。
		// メッシュ(静的・スキン)に reload の即時回収は無い: GPU 実体は世代ごとで、その世代の資産が消えた時に退役する
		// (QueueMeshRetire / QueueSkinnedMeshRetire → MeshRetireFramePacket → RenderMeshSystem::Retire / RetireSkinned。§7-6)。
		/**
		* 地形の reload: 常駐中の全世代を「置き換え予定」にする(RenderTerrainSystem::Supersede)。旧世代は保持者が
		* 新世代へ付け替えるまで描画・編集に使え、保持 0 になった世代から描画フレーム末尾(RenderSystem::EndRenderFrame)で
		* 退役 → 翌フレーム末に破棄。true = 常駐世代があった。
		*/
		bool SupersedeTerrain(const Guid& guid);
		/**
		* 地形の全世代を **強制** retire(保持数を見ない)。retire 直前に(全シーンの bridge が登録した)リスナーが保持者を
		* 手放す: TerrainFeature::ReleaseAllFor / 編集セッション・侵食ベイクの End。reload は SupersedeTerrain を使う。
		*/
		bool InvalidateTerrain(const Guid& guid);
		bool InvalidateMaterialBinding(const Guid& guid);
		/**
		* 資産が外れた(ResourceManager::UnloadUnreferenced)ときの退役: テクスチャ(全世代。置き換え待ちを作らない)・
		* 材質の結線(旧い組を残さない)。GPU 実体の破棄は既存の退役の順(RenderSystem::EndRenderFrame の DrainRetired → RHI のフェンス)。
		*/
		void EvictUnloaded(const Guid& guid);
		/**
		* サンプラ設定(r.Material.MaxAnisotropy)の変更を拾い、全材質結線を破棄して破棄した Guid を返す
		* (呼び側 = RenderSceneBinder::BeginFrame がそれらの使用箇所を再同期する)。変更が無ければ空。
		*/
		void CollectMaterialSamplerChanges(std::vector<Guid>& outInvalidated);
		/**
		* テクスチャ textureId の状態が変わった(表示できる / 全 mip が揃った / 新しい世代 / 失敗)= それを層に使う常駐中の地形の
		* 層テーブルを引き直す(準備状態を見るだけ。読み込みの要求は依存解決時 = 地形 product の ImportMap が済ませている)。
		*/
		void RefreshTerrainLayerTextures(const Guid& textureId);
		/** テクスチャの待ちで既定値のまま結線した通常の材質を outMaterials へ移す(MaterialBindingCache::TakeMaterialsWaitingOnTexture)。 */
		void TakeMaterialsWaitingOnTexture(const Guid& texture, std::vector<Guid>& outMaterials);
		/** テクスチャを使う動的インスタンスに焼き直しの印を立てる(MaterialBindingCache::MarkDynamicInstancesUsingTexture)。 */
		void MarkDynamicMaterialsUsingTexture(const Guid& texture);
		/** まだ表示できないテクスチャの数(撮影の待ち合わせ用。RenderTextureSystem::PendingTextureCount)。 */
		[[nodiscard]] uint32_t PendingTextureCount() const noexcept;
		/**
		* Material Parameter Collection の値(スクリプトが書き換えた世代)を GPU バッファ側へ写す(フレーム先頭に 1 回。
		* 呼び側 = RenderSceneBinder::BeginFrame)。GPU コピーは CollectNode::PrepareScene の Flush。
		*/
		void SyncMaterialParameterCollections();
		/**
		* Dynamic Material Instance(DynamicMaterialInstance.md)の値の変化(世代)を登録済みブロックへ写す
		* (フレーム先頭に 1 回。呼び側 = RenderSceneBinder::BeginFrame)。GPU コピーは CollectNode の Flush。
		* 描画側の写しが変わった材質を outChanged へ足す(呼び側が Reloaded として entity を再同期する)。
		*/
		void SyncDynamicMaterials(std::vector<Guid>& outChanged);
		/** 全世代 retire(reload の即時回収。新世代は次の Resolve で常駐する)。 */
		void InvalidateTexture(const Guid& guid);

		/**
		* sinceSequence より後に常駐要求の状態が変わった(Ready / Failed)テクスチャ(全 mip が要る利用の待ちが解けた =
		* 再解決すべき)の identity を outIds へ足し、最新の通し番号を返す。RenderSceneBinder が同期点で読み、参照する結線を引き直す。
		*/
		[[nodiscard]] uint64_t CollectTextureResidencyChangesSince(uint64_t sinceSequence, std::vector<Guid>& outIds) const;

		// retire 済み旧 GPU 実体の実破棄は描画側(RenderSystem::EndRenderFrame)が行う。実体の所有者は
		// RenderSystem 配下のグローバルなので、シーンごとの bridge が駆動する理由は無い。

	private:
		/** retire される地形実体をこのシーンの保持者から外す(RenderTerrainSystem のリスナー)。 */
		void ReleaseTerrainHolders(const TerrainRenderResource& terrain);
		struct TerrainPrepareJob;
		/** 読み終えたジョブから GPU 実体を作る(メインスレッド: 層テクスチャ解決 + Resolve)。 */
		[[nodiscard]] const TerrainRenderResource* CreateTerrainFromJob(TerrainPrepareJob& job);

		ResourceManager& _resources;          // メッシュ解決のキー/データ引き(Res* の identity+view)
		RenderScene& _scene;                  // 非所有(地形実体の保持者を retire 前に外すため)
		RenderTextureSystem& _renderTextures; // 非所有(RenderSystem が所有・全シーン共有)
		RenderMeshSystem& _renderMeshes;      // 非所有(RenderSystem が所有・全シーン共有)
		RenderTerrainSystem& _renderTerrains; // 非所有(同上。地形ノードのテクスチャ/トポロジ/param)
		std::unique_ptr<TextureResidency> _textures;
		std::shared_ptr<TextureMipReader> _meshPageReader{}; // ページ化メッシュのページの読み込みスレッド(最初のページ化メッシュで作る)
		std::unique_ptr<MaterialCollectionResidency> _collections; // _materials より先に宣言(結線キャッシュが参照する)
		std::unique_ptr<MaterialBindingCache> _materials;
		uint32_t _terrainRetireToken{ 0 };    // RenderTerrainSystem の retire リスナー(ctor 登録・dtor 解除)
		struct PendingTerrainPrepare final
		{
			std::shared_ptr<TerrainPrepareJob> job{};
			TaskHandle task{};
		};
		std::unordered_map<RenderAssetKey, PendingTerrainPrepare, RenderAssetKeyHash> _pendingTerrains{}; // key → 準備中
		/** 常駐中の地形世代の層 → テクスチャ(状態変化で層テーブルを引き直す)。 */
		struct TerrainLayerTextures final
		{
			Guid albedo{};
			Guid normal{};
			Guid arm{};
		};
		std::unordered_map<RenderAssetKey, std::vector<TerrainLayerTextures>, RenderAssetKeyHash> _terrainLayerTextures{};
		/** 層テクスチャ 1 枚の今の SRV(準備状態を見るだけ。使えなければ Invalid)。 */
		[[nodiscard]] uint32_t ResolveTerrainLayerTexture(const Guid& guid);
		TaskSystem* _tasks{ nullptr };        // 非所有(null = 同期)

		// メッシュの準備(§7-6)。
		MeshPreparation _meshPreparation{ MeshPreparation::Immediate };
		ResolveCost _resolveCost{}; // GetResolveCost
		std::vector<RenderMeshSystem::PrepareRequest> _pendingMeshRequests{}; // 積んだ要求(TakePendingMeshPreparations が引き取るまで)
		std::vector<RenderAssetKey> _pendingMeshRetires{};                    // 積んだ退役(TakePendingMeshRetires / ApplyPendingMeshRetires まで)
		std::vector<RenderAssetKey> _pendingSkinnedMeshRetires{};             // 同上(スキンメッシュ)
		std::vector<RenderMeshSystem::SkinnedPrepareRequest> _pendingSkinnedMeshRequests{};
		// スキンメッシュの準備待ちの表(結果が返るまで資産を生かす。静的メッシュの _preparingMeshes と同じ役目)。
		std::unordered_map<RenderAssetKey, TResourcePtr<ResSkinnedMesh>, RenderAssetKeyHash> _preparingSkinnedMeshes{};
		// 準備に失敗した世代(同じ世代は頼み直さない = 待つ側が毎 tick 要求を積まない。その世代の資産が消えたら忘れる)。
		std::unordered_map<RenderAssetKey, bool, RenderAssetKeyHash> _failedMeshPreparations{};
		/**
		* 準備を要求して結果を待っている資産のピン(準備待ちの表)。準備は CPU のデータを読むので、結果が返るまで資産を生かす
		* (結線が先に参照を放しても消えない)。外すのはゲーム側(CompleteMeshPreparations)= 参照 0 の処理をメインスレッドに保つ。
		*/
		std::unordered_map<RenderAssetKey, TResourcePtr<ResStaticMesh>, RenderAssetKeyHash> _preparingMeshes{};
	};
}
