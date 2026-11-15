#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Assets/AssetCatalog.h>
#include <ZnEngine/Assets/ResourceId.h>
#include <ZnEngine/Assets/Resource.h>
#include <ZnEngine/Assets/ResourceLoadRequest.h>
#include <ZnAsset/AssetFile.h> // AssetRefUsage
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Misc/Guid.h>
#include <cstddef>
#include <cstdint>
#include <ZnCore/Functional/InplaceFunction.h>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace zen
{
	/**
	* runtime Resource の解決(load/cache)+ 正本ピン + 死亡回収を担うマネージャ
	* (AssetSystemV2 RuntimeAPI §3。v1 から持ち越すのは検証済みの意味論のみ:
	* Guid 正本ピン / 侵入参照カウント / 世代 detach / dead row / zombie 耐性 /
	* 完了適用はゲームスレッドのみ / ローダ専用スレッド)。
	* **device 非依存**(Resource は純 CPU データ。GPU 実体はブリッジ層のキャッシュ群が持つ)—
	* ヘッドレス(cook ツール/サーバ/GPU 無しテスト)でそのまま動く。
	*
	* **状態は行(id ごと)が持つ**(§2 の状態機械)。decode はローダスレッド 1 本のみで行われ、
	* 正本登録・状態遷移・依存合流・リクエスト発火は全て `PumpLoads`(ゲームスレッド)で起きる。
	* 依存合流は行グラフ(pendingHardDeps counter+親逆辺)— リクエスト側の再帰ではないので
	* 同じ依存を複数リクエストが二重に数えない。
	*
	* **寿命モデル**: identity(Guid)は安定、メモリは世代ごとの別インスタンス。
	*  - 正本(`_resources`)は Guid キーの所有ピン: 参照ゼロでも勝手にアンロードしない。
	*  - 消費側は `TResourcePtr`(侵入参照カウント)でピンする。`Reload` は正本を外すだけ(detach)で、
	*    旧世代は残った参照が生かし、最後の Release → dead row → フレーム末 `CollectGarbage` で delete。
	*  - 破棄順: 破棄時点で参照が残る Resource は zombie(owner=null)化し、最後の Release が delete する。
	*
	* 型 factory は**明示登録**(`RegisterResourceType<T>` / Engine 組み込み型は
	* `RegisterEngineResourceTypes`)。static 自己登録は使わない(初期化順・DLL 境界の罠回避)。
	*
	* v1 から消えた API(復活させない): `Load(path)` / `LoadByGuid`(同期 lazy が一次経路)/
	* `Invalidate`+`DetachDependents` の 2 段公開(→ `Reload` 1 本)/ `RequestLoad` の Self 既定。
	*/
	class ResourceManager final
	{
	public:
		ZNENGINE_API ResourceManager();
		ZNENGINE_API ~ResourceManager();

		ResourceManager(const ResourceManager&) = delete;
		ResourceManager& operator=(const ResourceManager&) = delete;

		//--- 構成(合成ルートのみ)------------------------------------------------------------

		/** Resource 型を登録する(assetTypeId → factory)。Engine 組み込み型は `RegisterEngineResourceTypes()`。 */
		template<ResourceType T>
		void RegisterResourceType()
		{
			// ローダスレッドが decode 中に factory を引くため、登録/参照は _factoryMutex で守る。
			const std::scoped_lock lock{ _factoryMutex };
			_factories[T::kTypeId] = +[]() -> std::unique_ptr<Resource> { return std::make_unique<T>(); };
		}

		/**
		* id → アセットファイル絶対パスの対応を登録する(ロードはしない)。供給元はエディタ IPC/カタログ。
		* FailedSelf/FailedDependency の negative cache 解除を兼ねる(再試行が透過的に成功し得る)。
		*/
		ZNENGINE_API void RegisterAssetPath(const ResourceId& id, std::u8string absolutePath);

		/**
		* ファイルの envelope から identity を読んで `RegisterAssetPath` する(起動引数/ツールの
		* 「path しか無い」供給用。path→ResourceId の解決はランタイム API の表面から消す方針の唯一の裏口)。
		* 失敗(非 ZNAS/読めない)は無効 Guid。
		*/
		[[nodiscard]] ZNENGINE_API ResourceId RegisterAssetFile(const char8_t* absolutePath);

		//--- ロード(一次経路は非同期のみ)----------------------------------------------------

		/**
		* 非同期ロードを発行する。完了 = 各 id が policy の終端(既定: Hard 閉包が全部 Ready)に達すること。
		* ロード済みは即ピン・未登録/失敗はその件だけ失敗として数える。同じ id の同時リクエストは
		* 行を共有する(二重 decode しない)。ゲームスレッド専用。
		*/
		[[nodiscard]] ZNENGINE_API ResourceLoadRequestPtr Load(
			Span<const ResourceId> ids, LoadPolicy policy = LoadPolicy::WithHardDependencies);

		/**
		* ルート要求(ハンドル不要の fire-and-forget Load・行ベースで冪等)。依存閉包は product header の
		* Hard ImportMap を fan-out が自動ロードするため、**依存側へ発行してはならない**(ImportMap
		* 欠落の cook バグを偶然補って隠す)。発行点は利用開始のオーケストレーション境界のみ
		* (プレビュー open/D&D 開始/ライブ World の参照代入/C# の明示要求)。消費側(binder 等)は
		* TryGet+fallback+Ready 通知の再バインドに徹する。失敗行の再試行は登録後着の自動再キューと
		* Ready 昇格の連鎖回復がインフラ側で行う。
		*/
		ZNENGINE_API void RequestRoots(Span<const ResourceId> ids);

		/**
		* ロード済みなら typed ピンを返す。**ロードは起こさない**(状態観測と分離した純参照)。
		* policy は `Load` と同じ意味論の観測版:
		*  - WithHardDependencies(既定): Hard 閉包込みで Ready のときだけ返す。PayloadReady
		*    (自分は decode 済みだが依存が未合流)の部分状態は**返さない** — 部分状態のまま
		*    消費(結線/キャッシュ)すると未解決参照が焼き込まれるため。
		*  - SelfOnly: 正本(payload)があれば返す(FailedDependency でも自分の decode 成功なら返る)。
		*    ジオメトリ先行表示など、依存を参照しないことが意図の消費側だけが明示して使う。
		* **再ロード中**(Reload 〜 新しい世代が Hard 閉包ごと Ready)は、Reload 直前に Ready だった**旧世代**を返す
		* (新しい世代の読み込みが失敗したらそのまま旧世代を返し続ける)。消費側が既定値へ一時的に落ちない。
		*/
		template<ResourceType T>
		[[nodiscard]] TResourcePtr<T> TryGet(
			const ResourceId& id, LoadPolicy policy = LoadPolicy::WithHardDependencies) const
		{
			const Resource* r{ nullptr };
			const auto row{ _rows.find(id.value) };
			const bool ready{ row != _rows.end() && row->second.state == ResourceState::ReadyWithHardDeps };
			// 結び付けが済んでいない正本は SelfOnly でも返さない(半完成を見せない。MaterialInstance.md §2-2)。
			const bool selfVisible{ row == _rows.end() || !row->second.linkPending };
			if (ready || (policy == LoadPolicy::SelfOnly && selfVisible))
			{
				const auto it{ _resources.find(id.value) };
				r = it != _resources.end() ? it->second.get() : nullptr;
			}
			if (!ready && (r == nullptr || policy != LoadPolicy::SelfOnly))
			{
				// 新しい世代が(Hard 閉包ごと)使えるまでは旧世代を返す。
				if (const auto previous{ _previousGenerations.find(id.value) }; previous != _previousGenerations.end())
				{
					r = previous->second.Get();
				}
			}
			return TResourcePtr<T>{ (r != nullptr && r->TypeId() == T::kTypeId) ? static_cast<const T*>(r) : nullptr };
		}

		/** 再ロード中で、旧世代を代わりに返している(新しい世代がまだ使えない / 読み込みに失敗した)か。 */
		[[nodiscard]] bool IsServingPreviousGeneration(const ResourceId& id) const noexcept
		{
			return _previousGenerations.contains(id.value);
		}

		/** Load+Wait+TryGet の糖衣。**ツール/テスト/エディタ専用**(フレーム中の呼び出しはヒッチする)。 */
		template<ResourceType T>
		[[nodiscard]] TResourcePtr<T> LoadSync(const ResourceId& id)
		{
			Load(Span<const ResourceId>{ &id, 1 })->Wait();
			return TryGet<T>(id);
		}

		/**
		* procedural/外部生成(fallback 等)の Resource を所有登録し、typed ピンを返す。
		* Guid 未設定なら**合成 Guid を採番**する(セッション内でのみ有効)。同一 Guid の再登録は
		* 旧正本を detach して差し替える(Reload と同じ寿命規則)。行は依存なしの Ready になる。
		*/
		template<ResourceType T>
		[[nodiscard]] TResourcePtr<T> AddProcedural(T&& resource)
		{
			auto owned{ std::make_unique<T>(std::move(resource)) };
			if (!owned->SourceGuid().IsValid())
			{
				owned->SetSourceGuid(Guid::Generate());
			}
			const T* raw{ owned.get() };
			IndexProcedural(std::move(owned));
			return TResourcePtr<T>{ raw };
		}

		//--- 観測 ------------------------------------------------------------------------------

		[[nodiscard]] ZNENGINE_API ResourceState GetState(const ResourceId& id) const;

		/**
		* この資産の場所(RegisterAssetPath / RegisterAssetFile)が登録済みならそのパス、未登録は nullptr(ゲームスレッド)。
		* 失敗の行が「場所の未着」(エディタの cook-on-resolve が後から登録する = 待てば来る)か「読めなかった」かの区別に使う
		* (Play 前の閉包の待ち。Docs/Design/PlayPathUnificationPlan.md D2)。
		*/
		[[nodiscard]] const std::u8string* FindAssetPath(const ResourceId& id) const { return _catalog.FindPath(id.value); }

		/**
		* 行が ReadyWithHardDeps へ昇格した時に呼ばれるリスナー(ゲームスレッド・PumpLoads 内)。
		* binder が「fallback で描き始めた消費側の再解決」に使う。戻り値のトークンで解除。
		*/
		using ResourceReadyFn = InplaceFunction<void(const ResourceId& id, AssetTypeId typeId)>;
		[[nodiscard]] ZNENGINE_API uint32_t AddReadyListener(ResourceReadyFn listener);
		ZNENGINE_API void RemoveReadyListener(uint32_t token);

		/**
		* 行が失敗(FailedSelf / FailedDependency)で確定した時に呼ばれるリスナー(ゲームスレッド。PumpLoads 内、または
		* RequestRoots の中でカタログ未登録が即確定したとき)。binder が「読み込み中の既定値 → 欠落の既定値」の引き直しに使う。
		* 失敗後のパス登録で再試行が成功すれば Ready リスナーが呼ばれる。戻り値のトークンで解除(Ready と同じトークン空間)。
		*/
		[[nodiscard]] ZNENGINE_API uint32_t AddFailedListener(ResourceReadyFn listener);
		ZNENGINE_API void RemoveFailedListener(uint32_t token);

		//--- 使われていない資産の解放(World Partition のセル単位の解放。Docs/Design/WorldPartition.md §15)--------------

		/**
		* candidates のうち、使われていない正本を外す(正本の所有を手放し、行を未ロードへ戻す)。外したものを外した順に返す。
		* 外す条件(全部):
		*  - 正本がある・行が終端(Ready / 失敗)= 読み込みの途中ではない・行を待っているリクエストが無い
		*  - 参照 0(TResourcePtr / リクエストのピンが 1 つも無い)
		*  - 依存元が無い(この資産を Hard import する正本・結び付いた正本が残っていない)・再ロード中の旧世代でない
		* 外した資産の Hard import(依存先)も候補に足して評価し直す = 閉包を上から順に外す(マテリアル → テクスチャ)。
		* 依存元が残る資産(常時常駐の資産が使うテクスチャ等)は外さない。外した後の Load は普通に読み直す。
		* 外したことは Unload リスナーへ通知する(描画の結線が GPU 実体を退役させる)。ゲームスレッド専用。
		*/
		struct UnloadedEntry final
		{
			ResourceId id{};
			AssetTypeId typeId{};
		};
		[[nodiscard]] ZNENGINE_API std::vector<UnloadedEntry> UnloadUnreferenced(Span<const Guid> candidates);
		/** ロード済みの正本の Hard import を推移的に集める(自分は含めない。未ロードの先は辿らない)。 */
		ZNENGINE_API void CollectHardClosure(const Guid& id, std::vector<Guid>& outClosure) const;
		/** UnloadUnreferenced が資産を外した時に呼ばれる(ゲームスレッド。外した後 = TryGet はもう返さない)。 */
		[[nodiscard]] ZNENGINE_API uint32_t AddUnloadListener(ResourceReadyFn listener);
		ZNENGINE_API void RemoveUnloadListener(uint32_t token);

		/**
		* 資産のインスタンス(1 世代)が破棄される直前に呼ばれる(ゲームスレッド。CollectGarbage の中 = 参照 0 の非正本)。
		* generation = そのインスタンスの世代(Guid + 世代 = 描画側の GPU 実体のキー)。描画の結線が、その世代の GPU 実体を
		* 退役させるのに使う(GPU 実体の寿命 = その世代の資産の寿命。Docs/Design/RenderThread_WorldPartition_FastGeo_Review.md §7-6)。
		* リスナーの中で資産を取得 / 解放しない(積むだけにする)。マネージャの破棄後に消えるインスタンスでは呼ばれない。
		*/
		using ResourceDestroyedFn = InplaceFunction<void(const ResourceId& id, AssetTypeId typeId, uint32_t generation)>;
		[[nodiscard]] ZNENGINE_API uint32_t AddDestroyedListener(ResourceDestroyedFn listener);
		ZNENGINE_API void RemoveDestroyedListener(uint32_t token);

		//--- 参照の使われ方の宣言(依存解決時)-----------------------------------------------

		/**
		* 参照の使われ方(AssetRefUsage。例: テクスチャの全 mip を GPU で読む)を宣言する。宣言は資産ごとに OR で累積し、
		* 以後消えない(同じ資産を別の場所で使っても安全側)。cooked の ImportMap 行に書かれた使われ方は、参照元を
		* デコードした時点(依存の fan-out = 参照先のロードより前)で自動で宣言される。ライブ World の参照代入
		* (ReadComponentValues)はフィールドの宣言から呼ぶ。ゲームスレッド専用。
		*/
		ZNENGINE_API void DeclareUsage(const ResourceId& id, AssetRefUsage usage);
		/** 宣言済みの使われ方(無ければ None)。 */
		[[nodiscard]] ZNENGINE_API AssetRefUsage GetDeclaredUsage(const ResourceId& id) const;
		/**
		* sinceSequence より後に使われ方が新しく宣言された(ビットが増えた)資産を outIds へ足し、最新の通し番号を返す
		* (描画の結線層が「既にロード済みの資産へ後から宣言が来た」ときに要求を出すのに使う)。
		*/
		[[nodiscard]] ZNENGINE_API uint64_t CollectUsageDeclarationsSince(uint64_t sinceSequence, std::vector<Guid>& outIds) const;

		//--- ホットリロード(1 トランザクション)----------------------------------------------

		struct ReloadedEntry final
		{
			ResourceId id{};
			AssetTypeId typeId{};
		};

		/**
		* 指定アセットと、それを import する全ロード済みアセットを detach し、新世代の再ロードを
		* キューへ積む。返り値は detach された一覧(呼び出し側 = binder が型別に再結線する)。
		* v1 の Invalidate + DetachDependents + 再ロード誘発を 1 呼び出しへ統合。
		* 未ロード id でも negative cache 解除+再ロード投入は行う(パス後着の再試行)。
		*/
		[[nodiscard]] ZNENGINE_API std::vector<ReloadedEntry> Reload(const ResourceId& id);

		//--- residency(CPU bulk)--------------------------------------------------------------

		/**
		* CPU bulk を落とす(GPU upload 済みが前提=呼ぶのは bridge の fence 完了点)。
		* identity/ヘッダ/メタは常駐のまま(正本・ピンは不変)。非対応型/未ロードは no-op。
		*/
		ZNENGINE_API void EvictCpuBulk(const ResourceId& id);
		/**
		* **そのインスタンス**の CPU bulk を落とす(id で引かない)。再読み込みの間は、同じ id に「前の世代」と「読み込み中の新しい世代」が
		* 同時にいる。GPU へ載せ終えた世代だけを落としたい呼び手(描画の結線)は、id ではなく自分が持っているインスタンスを渡す
		* (id で引くと、まだ GPU へ載せていない新しい世代の bulk を落としうる)。非対応型は no-op。
		*/
		ZNENGINE_API void EvictCpuBulk(const Resource& instance);

		/**
		* 落とした bulk の非同期再取得(policy=SelfOnly 相当)。ローダが同 id を decode し直し、
		* ゲームスレッド(PumpLoads)で正本へ `AdoptBulk`(ピクセル等の引き取り)を適用する。
		* 正本が不変のまま bulk だけ戻る(消費側のピン/GPU キャッシュはそのまま)。
		* bulk 常駐済み/未ロード id はその場で成功/失敗として数える。
		*/
		[[nodiscard]] ZNENGINE_API ResourceLoadRequestPtr EnsureCpuBulk(Span<const ResourceId> ids);

		//--- フレームポンプ(EngineLoop 専用)-------------------------------------------------

		/** Tick 冒頭: 正本登録+状態遷移+依存合流+リクエスト発火(FrameBegin より前)。 */
		ZNENGINE_API void PumpLoads();

		/** フレーム末: 参照ゼロ非正本の回収。 */
		ZNENGINE_API void CollectGarbage();

		/**
		* 読み込みが終わっていない行の数(Queued / Loading / PayloadReady = Hard 依存の合流待ち)+ CPU bulk の読み直し中の数。終端(Ready / 失敗)は数えない。
		* 自動検証が「読み込みが落ち着いてから撮る」ための観測(ゲームスレッド専用。状態遷移と同じスレッド)。
		*/
		[[nodiscard]] ZNENGINE_API uint32_t CountInFlightLoads() const noexcept;

	private:
		friend class Resource;            // Release()→0 が OnZeroRef で死亡通知する
		friend class ResourceLoadRequest; // Wait がポンプ(WaitForRequest)を呼ぶ

		/** レジストリ行(状態の唯一の真実)。遷移は全てゲームスレッド(PumpLoads)。 */
		struct Row final
		{
			ResourceState state{ ResourceState::Unknown };
			AssetTypeId typeId{};
			uint32_t generation{ 0 };        // Reload/リセットで進む(古い逆辺の誤減算防止)
			uint32_t pendingHardDeps{ 0 };   // まだ Ready でない Hard 依存数(PayloadReady 時に確定)
			std::vector<Guid> hardDeps{};    // fan-out 先(header の Hard ImportMap)
			struct BackEdge final { Guid parent{}; uint32_t parentGeneration{ 0 }; };
			std::vector<BackEdge> dependentRows{}; // 親側逆辺(自分が Ready/失敗した時に通知)
			struct Waiter final { ResourceLoadRequestPtr request{}; };
			std::vector<Waiter> waiters{};   // この行の終端を待つリクエスト
			// 正本が結び付けを要し(Resource::RequiresLink)、まだ成功していない。この間は公開しない(SelfOnly でも返さない)。
			bool linkPending{ false };
		};

		/** Release()→0 の通知(main thread 前提)。dead row へ積む(回収は CollectGarbage)。 */
		ZNENGINE_API void OnZeroRef(const Resource* resource) noexcept;

		/** Resource を正本(Guid キー)へ登録し、生ポインタを返す。既存正本は detach して差し替え。 */
		ZNENGINE_API Resource* IndexResource(std::unique_ptr<Resource> resource);
		/** AddProcedural の登録実体(行を Ready にする)。 */
		ZNENGINE_API void IndexProcedural(std::unique_ptr<Resource> resource);
		/** ロード成功した Resource の Hard imports を逆引き索引(`_dependents`)へ張る。 */
		ZNENGINE_API void RegisterImports(const Guid& owner, const std::vector<Guid>& imports);
		/** detach する Resource の imports を逆引き索引から外す(Reload/差し替え時。stale dependent 防止)。 */
		ZNENGINE_API void RemoveImports(const Guid& owner);
		/** 行の正本の `Resource::Link` を呼び、引いた相手を結び付けの逆引きへ記録する(Hard 依存が揃った時点)。 */
		[[nodiscard]] ZNENGINE_API bool LinkRow(const Guid& id, const Row& row);
		/** detach する Resource の結び付けを逆引きから外す。 */
		ZNENGINE_API void RemoveLinks(const Guid& owner);
		/** 正本 detach の内部実体(所有を手放す。行は触らない)。detach したら typeId を返す。 */
		[[nodiscard]] ZNENGINE_API std::pair<bool, AssetTypeId> DetachCanonical(const Guid& id);

		/** 行を取得(無ければ Unknown で作成)。 */
		[[nodiscard]] ZNENGINE_API Row& GetOrCreateRow(const Guid& id);
		/** Reload 直前に Ready だった正本を旧世代として保持する(TryGet が新しい世代の Ready まで返す)。 */
		ZNENGINE_API void KeepPreviousGeneration(const Guid& id);
		/** 行を新世代へリセットして再ロードを積む(Reload/パス後着再試行/依存失敗の連鎖回復)。 */
		ZNENGINE_API void ResetRowAndQueue(const Guid& id);
		/** id をローダキューへ積む(冪等)。カタログ未登録は即 FailedSelf。 */
		ZNENGINE_API void QueueLoad(const Guid& id);
		/** PayloadReady → 依存 fan-out(Hard 閉包の get-or-create+counter 初期化+循環検出)。 */
		ZNENGINE_API void FanOutHardDeps(const Guid& id, Row& row);
		/** 行の終端遷移(Ready/Failed*)。waiters・親逆辺・ready listener へ伝播する。 */
		ZNENGINE_API void SettleRow(const Guid& id, Row& row, ResourceState terminal);
		/** waiter の終端処理(pin or 失敗計上+完了発火)。 */
		ZNENGINE_API void SettleWaiter(const Guid& id, const ResourceLoadRequestPtr& request, bool succeeded, ResourceState state);
		/** PayloadReady の行から Hard 辺だけを辿って自分へ戻る閉路があるか(データ破損の検出)。 */
		[[nodiscard]] ZNENGINE_API bool WouldFormCycle(const Guid& from, const Guid& target) const;

		/** `ResourceLoadRequest::Wait` の実体(ゲームスレッド専用。ポンプしながら待つ)。 */
		ZNENGINE_API void WaitForRequest(const ResourceLoadRequest& request);

		/** assetTypeId → 空の Resource サブクラスを生成する factory(RegisterResourceType で登録)。 */
		using ResourceFactoryFn = std::unique_ptr<Resource>(*)();

		struct AsyncLoadState; // ローダスレッド一式(キュー/cv。定義は cpp)

		AssetCatalog _catalog{};
		std::mutex _factoryMutex{}; // ローダスレッドの decode と登録の並行アクセスを守る
		std::unordered_map<AssetTypeId, ResourceFactoryFn> _factories{};
		std::unique_ptr<AsyncLoadState> _async{};
		// 行レジストリ(状態機械)。ゲームスレッド専用。
		std::unordered_map<Guid, Row> _rows{};
		// 正本(Guid キーの一元所有。基底 Resource で多相所有・dtor で解放)。
		std::unordered_map<Guid, std::unique_ptr<Resource>> _resources{};
		// 正本 → Hard imports(逆引きの巻き戻し用。detach 時に必ず外す)。
		std::unordered_map<Guid, std::vector<Guid>> _imports{};
		// 被参照 Guid → それを import する正本 Guid 群(Reload の逆引き。被参照側は未ロードでもよい)。
		std::unordered_map<Guid, std::unordered_set<Guid>> _dependents{};
		// 結び付け(Resource::Link が引いた相手)。正本 → 相手 / 相手 → 結び付いた正本。Reload はこの逆引きを**推移的に**たどる
		// (Hard import だけの依存元は直接の 1 段だけ。MaterialInstance.md §2-3)。
		std::unordered_map<Guid, std::vector<Guid>> _linkTargets{};
		std::unordered_map<Guid, std::unordered_set<Guid>> _linkDependents{};
		// ReadyWithHardDeps 昇格リスナー(binder の再解決トリガ)。
		std::vector<std::pair<uint32_t, ResourceReadyFn>> _readyListeners{};
		// 失敗確定リスナー(binder の欠落表示への引き直しトリガ)。
		std::vector<std::pair<uint32_t, ResourceReadyFn>> _failedListeners{};
		// 解放リスナー(描画の結線が GPU 実体を退役させる)。
		std::vector<std::pair<uint32_t, ResourceReadyFn>> _unloadListeners{};
		std::vector<std::pair<uint32_t, ResourceDestroyedFn>> _destroyedListeners{};
		std::unordered_map<Guid, AssetRefUsage> _declaredUsage{};
		// 再ロード中の旧世代(Reload 直前に Ready だった正本)。新しい世代が ReadyWithHardDeps で手放す。失敗なら保持を続ける。
		std::unordered_map<Guid, TResourcePtr<Resource>> _previousGenerations{}; // 型を問わないピン
		std::vector<std::pair<uint64_t, Guid>> _usageDeclarationLog{}; // (通し番号, 資産)。古いものから捨てる
		uint64_t _usageDeclarationSequence{ 0 };
		uint32_t _nextListenerToken{ 1 };
		// 生成済み全 Resource(非所有)。破棄時の owner null 化と、drain の削除追跡に使う。
		std::unordered_set<Resource*> _allLive{};
		// 参照ゼロ通知を受けた Resource(非正本のみ回収対象)。CollectGarbage が再確認して破棄する。
		std::vector<const Resource*> _deadRow{};
	};

	/**
	* リソースを**指定するだけ**の型付き identity(中身 = ResourceId のみ)。
	*
	* `TResourcePtr<T>` との分担(真実 = `Docs/Design/AssetSystemV2_RuntimeAPI.md` §1):
	*
	*                      cook の依存   自動ロード/Ready 閉包   参照カウント
	*   TResourcePtr<T>         ○                ○                  ○
	*   TResourceId<T>          ○                ✕                  ✕
	*
	* 保持(= 使っている間これを生かす)は `TResourcePtr` の仕事で、本型は一切関与しない。
	* 型パラメータ T が運ぶのは「どのリソース型か」だけ — エディタのピッカー型制約と
	* ImportMap の kind がここから決まる(型 = RefKind。アノテーション別指定はしない)。
	*
	* **未配線(2026-09)**: 上の 2 つとも、まだ実装が追いついていない。
	*  - ZnCore の TypeInfo は TResourcePtr 側しかダックタイプ検出しないため、
	*    本型のフィールドはアセット参照として分類されない。
	*  - cook の依存導出(AssetCookDriver)は ImportMap の Hard だけを拾うため、本型で指した先が
	*    cook・同梱される保証が無い。
	*/
	template<ResourceType T>
	class TResourceId final
	{
	public:
		/**
		* reflection 分類 signal。**`TResourcePtr` と同じ名前**(= 指している資産の型)で、
		* 「これはリソース参照である」をダックタイプ検出の 1 本の分岐で拾えるようにする。
		* 型 ID は本型が持たない(リフレクションが `ResourceClass::kTypeId` を読む)。
		* 所有するか否かは別の signal で表す(参照であることと所有することは別の性質)。
		*/
		using ResourceClass = T;

		/**
		* 本型は参照先を**所有しない**(ピンせず、cook の ImportMap では kind=Soft = 親の Ready 閉包に
		* 入らない)。ただし cook の依存には載る(指した先は cook・同梱され、参照索引にも出る)。
		*/
		static constexpr bool kOwnsResource{ false };

		TResourceId() = default;
		explicit TResourceId(const ResourceId& id) noexcept : _id{ id } {}

		[[nodiscard]] const ResourceId& GetResourceId() const noexcept { return _id; }
		void SetResourceId(const ResourceId& id) noexcept { _id = id; }

		/**
		* **リフレクション専用**(`TypeInfo` の `resourceAssignFn` が呼ぶ経路)。ZnCore は
		* `ResourceId` を知らず `Guid` しか扱えないため、生 Guid を受ける口がここに要る。
		* 通常のコードは `SetResourceId(const ResourceId&)` を使うこと。
		*/
		void SetResourceIdInternal(const Guid& id) noexcept { _id = ResourceId{ id }; }
		[[nodiscard]] bool IsValid() const noexcept { return _id.IsValid(); }

		/**
		* 型を落とした identity へ暗黙変換する(`Load` / `TryGet` 等、型なし `ResourceId` を取る API へ
		* そのまま渡せる)。継承ではなく変換にしているのは、リフレクションが基底を知らずに済む
		* ダックタイプ検出(ZnCore の TypeInfo)を維持するため — 基底を導入すると ZnCore が本型を
		* 知る必要が出てレイヤリングが壊れる。
		*/
		[[nodiscard]] operator const ResourceId&() const noexcept { return _id; }

		// 解決/ロードの口は**置かない** — 「参照」と「操作」を混ぜない(§1)。消費側は
		// `resources.TryGet<T>(ref)` / `resources.Load({ ref })` を使う(上の暗黙変換でそのまま渡せる)。
		// 特に LoadAsync を本型に生やすと、依存側でのロード発行(RequestRoots の項が禁じている
		// 「ImportMap 欠落の cook バグを偶然補って隠す」経路)を最も書きやすい場所に置くことになる。

	private:
		ResourceId _id{}; // 参照アセットの identity のみ(直列化面。解決済みポインタは持たない=ピンしない)
	};
}
