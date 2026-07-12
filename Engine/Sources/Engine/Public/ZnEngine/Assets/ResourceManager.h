#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Assets/AssetCatalog.h>
#include <ZnEngine/Assets/Resource.h>
#include <ZnEngine/Assets/ResourceLoadRequest.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Misc/Guid.h>
#include <cstddef>
#include <cstdint>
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
	* runtime Resource の解決(load/cache)+ 正本ピン + 死亡回収を担うマネージャ(弱レジストリ+ピン)。
	* **device 非依存**(Resource は純 CPU データ。GPU 実体はブリッジ層のキャッシュ群が持つ)—
	* ヘッドレス(cook ツール/サーバ/GPU 無しテスト)でそのまま動く。
	*
	* 内部は3責務の合成: `AssetCatalog`(Guid→パス。純データ)/ ローダ(header→factory→`Serialize`)/
	* レジストリ(正本ピン+参照カウント寿命+imports 逆引き)。外面 API はこのファサード1本。
	*
	* **寿命モデル**: identity(Guid)は安定、メモリは世代ごとの別インスタンス。
	*  - 正本(`_resources`)は **Guid キーの所有ピン**: 参照ゼロでも勝手にアンロードしない(weak/LRU 化は
	*    エントリ単位のポリシーとして将来足す)。path はカタログ/索引の関心で、所有キーではない。
	*  - 消費側は `TResourcePtr`(侵入参照カウント)でピンする。`Invalidate(guid)` は正本を**外すだけ**
	*    (detach)で、旧世代は残った参照が生かし、最後の Release → dead row → フレーム末 `DrainDeadResources`
	*    で delete される。
	*  - 次の `LoadByGuid` は新インスタンスをロードして正本にする=ホットリロード。
	*  - 破棄順: 破棄時点で参照が残る Resource は手放し(owner=null の zombie)、CPU 実体は最後の Release が
	*    delete する(World のコンポーネントがマネージャより長生きしても安全)。
	*
	* 型 factory は **明示登録**(`RegisterResourceType<T>` / Engine 組み込み型は
	* `RegisterEngineResourceTypes`)。static 自己登録は使わない(初期化順・DLL 境界の罠回避)。
	* async/streaming は follow-up(カウントは atomic 済み)。
	*/
	class ResourceManager final
	{
	public:
		ZNENGINE_API ResourceManager();
		ZNENGINE_API ~ResourceManager();

		ResourceManager(const ResourceManager&) = delete;
		ResourceManager& operator=(const ResourceManager&) = delete;

		/**
		* Resource 型を登録する(assetTypeId → factory)。合成ルートが生成直後に明示的に呼ぶ。
		* Engine 組み込み型(Material/Texture/StaticMesh)は `RegisterEngineResourceTypes()`(EngineResourceTypes.h)。
		*/
		template<ResourceType T>
		void RegisterResourceType()
		{
			// ローダスレッドが decode 中に factory を引くため、登録/参照は _factoryMutex で守る。
			const std::scoped_lock lock{ _factoryMutex };
			_factories[T::kTypeId] = +[]() -> std::unique_ptr<Resource> { return std::make_unique<T>(); };
		}

		/**
		* assetTypeId 駆動の汎用ロード(Guid 正本キャッシュ=共有。path→Guid 索引で命中時は header 再読なし)。
		* ヘッダ→factory→`Serialize`。型不一致(assetTypeId != `T::kTypeId`)/読み込み失敗は空 `TResourcePtr<T>`。
		*/
		template<ResourceType T>
		[[nodiscard]] TResourcePtr<T> Load(const char8_t* path)
		{
			const Resource* r{ LoadResource(path) };
			return TResourcePtr<T>{ (r != nullptr && r->TypeId() == T::kTypeId) ? static_cast<const T*>(r) : nullptr };
		}

		/**
		* procedural/外部生成(fallback 等)の Resource を所有させ、typed ptr を返す。
		* Guid 未設定なら**合成 Guid を採番**する(正本キーと `TResourcePtr::AssetId()` の identity を揃える。
		* セッション内でのみ有効=直列化しても次セッションでは解決できない)。同一 Guid の再 Add は
		* 旧正本を detach して差し替える(Invalidate と同じ寿命規則)。
		*/
		template<ResourceType T>
		[[nodiscard]] TResourcePtr<T> Add(T&& resource)
		{
			auto owned{ std::make_unique<T>(std::move(resource)) };
			if (!owned->SourceGuid().IsValid())
			{
				owned->SetSourceGuid(Guid::Generate());
			}
			const T* raw{ owned.get() };
			IndexResource(std::move(owned));
			return TResourcePtr<T>{ raw };
		}

		/**
		* Guid → アセットファイル絶対パスの対応を登録する(ロードはしない=`AssetCatalog` への転送)。
		* 供給元はエディタの SceneSync `RegisterAssetPath`。ロード失敗の negative cache も解除する(再試行を許す)。
		*/
		ZNENGINE_API void RegisterGuidPath(const Guid& guid, std::u8string absolutePath);

		/**
		* Guid で Resource を解決する。①正本(ロード済み)→即返す ②カタログ登録済みパス→ロード。
		* 未登録/失敗は空(失敗は negative cache に載り、`RegisterGuidPath` 再送で解除)。
		*/
		template<ResourceType T>
		[[nodiscard]] TResourcePtr<T> LoadByGuid(const Guid& guid)
		{
			const Resource* r{ LoadResourceByGuid(guid) };
			return TResourcePtr<T>{ (r != nullptr && r->TypeId() == T::kTypeId) ? static_cast<const T*>(r) : nullptr };
		}

		/** `Invalidate` の結果(detach したか+その型。呼び側が型別の再バインドをルーティングする)。 */
		struct InvalidateResult final
		{
			bool detached{ false };
			uint32_t typeId{ 0 };
		};

		/**
		* Guid の正本 Resource をレジストリから外す(ホットリロード用の detach)。次の LoadByGuid が
		* **新インスタンス**をロードして正本になる。外した旧世代は残った `TResourcePtr` 参照が生かし、
		* 最後の Release で自然死する(型制限なし=mesh も安全)。
		* detach と同時にその Resource の imports を逆引き索引から外す(stale dependent は残らない)。
		* negative cache も解除する(未登録 guid では detach なしで解除のみ)。
		*/
		ZNENGINE_API InvalidateResult Invalidate(const Guid& guid);

		/** `DetachDependents` の1件(detach した Resource の identity と型。呼び側が型別ルーティングする)。 */
		struct DetachedDependent final
		{
			Guid guid{};
			uint32_t typeId{ 0 };
		};

		/**
		* 指定 Guid を imports に持つ**ロード済み Resource**をすべて detach し、その一覧を返す。
		* 逆引きは `.znasset` ヘッダの imports 宣言から**型不問**で構築される(material→texture 等の
		* 個別クエリの汎用化)。被参照側(guid)自体は未ロードでもよい=パス後着の再解決がこのケース。
		* 呼び出し側は返った各件の消費側結線を無効化して再ロードを促すこと。
		*/
		ZNENGINE_API std::vector<DetachedDependent> DetachDependents(const Guid& guid);

		/**
		* dead row(参照ゼロになった非正本 Resource)を回収する。フレーム末に 1 回呼ぶ(EngineLoop::Tick)。
		* 再取得で参照が復活したもの・正本(ピン中)はスキップ。回収 = delete(純 CPU データ)。
		*/
		ZNENGINE_API void DrainDeadResources();

		/**
		* 非同期ロードを発行する(プリロード/レベルロードの形)。ローダスレッドがファイル読み+decode を行い、
		* **完了適用(正本登録)はゲームスレッドの `DrainCompletedLoads`** で起きる。戻り値のハンドルで
		* 全件完了を Wait/コールバック監視でき、生存中は結果をピンする(詳細は ResourceLoadRequest.h)。
		* ロード済み Guid は即ピン・カタログ未登録/decode 失敗はその件だけ失敗として数える。
		* 同じ Guid の同時リクエストは in-flight を共有する(二重 decode しない)。ゲームスレッド専用。
		*/
		[[nodiscard]] ZNENGINE_API ResourceLoadRequestPtr RequestLoad(Span<const Guid> guids);

		/**
		* ローダスレッドが decode し終えた Resource を正本へ登録し、リクエスト完了を発火する。
		* ゲームスレッドで毎フレーム 1 回(EngineLoop::Tick 冒頭。FrameBegin より前=同フレームの解決が
		* 新正本を見られる)。`ResourceLoadRequest::Wait` もこれをポンプする。
		*/
		ZNENGINE_API void DrainCompletedLoads();

	private:
		friend class Resource;            // Release()→0 が OnZeroRef で死亡通知する
		friend class ResourceLoadRequest; // Wait がポンプ(WaitForRequest)を呼ぶ

		/** Release()→0 の通知(main thread 前提)。dead row へ積む(回収は DrainDeadResources)。 */
		ZNENGINE_API void OnZeroRef(const Resource* resource) noexcept;

		/** 汎用ロードの非 template 実体(ヘッダ→factory→Serialize→索引)。失敗/未対応で nullptr。 */
		[[nodiscard]] ZNENGINE_API const Resource* LoadResource(const char8_t* path);
		/** Guid 解決の非 template 実体(正本→カタログ→LoadResource)。 */
		[[nodiscard]] ZNENGINE_API const Resource* LoadResourceByGuid(const Guid& guid);
		/** Resource を正本(Guid キー)へ登録し、生ポインタを返す。同一 Guid の既存正本は detach して差し替え。 */
		ZNENGINE_API Resource* IndexResource(std::unique_ptr<Resource> resource);
		/** ロード成功した Resource の imports を記録し、逆引き索引(`_dependents`)へ張る。 */
		ZNENGINE_API void RegisterImports(const Guid& owner, const std::vector<Guid>& imports);
		/** detach する Resource の imports を逆引き索引から外す(Invalidate/差し替え時。stale dependent 防止)。 */
		ZNENGINE_API void RemoveImports(const Guid& owner);

		/** `ResourceLoadRequest::Wait` の実体(ゲームスレッド専用。完了適用をポンプしながら待つ)。 */
		ZNENGINE_API void WaitForRequest(const ResourceLoadRequest& request);
		/** guid をローダキューへ積む(内部・waiter なし=imports の後続ロード用)。発行済み/正本/失敗済みは no-op。 */
		ZNENGINE_API void QueueInternalLoad(const Guid& guid);

		/** assetTypeId → 空の Resource サブクラスを生成する factory(RegisterResourceType で登録)。 */
		using ResourceFactoryFn = std::unique_ptr<Resource>(*)();

		struct AsyncLoadState; // ローダスレッド一式(キュー/cv/in-flight。定義は cpp)

		AssetCatalog _catalog{};
		std::mutex _factoryMutex{}; // ローダスレッドの decode と登録/同期ロードの並行アクセスを守る
		std::unordered_map<uint32_t, ResourceFactoryFn> _factories{};
		std::unique_ptr<AsyncLoadState> _async{};
		// 正本(Guid キーの一元所有。基底 Resource で多相所有・dtor で解放)。identity=Guid と所有構造を一致させる。
		std::unordered_map<Guid, std::unique_ptr<Resource>> _resources{};
		// path → 正本 Guid(Load(path) のキャッシュ命中を header 再読なしにする副索引。エントリは path が
		// 同じファイルを指す限り有効=Invalidate では消さない)。
		std::unordered_map<std::u8string, Guid> _pathIndex{};
		// 正本 → header.imports(逆引きの巻き戻し用。detach 時に必ず外す)。
		std::unordered_map<Guid, std::vector<Guid>> _imports{};
		// 被参照 Guid → それを import する正本 Guid 群(DetachDependents の逆引き。被参照側は未ロードでもよい)。
		std::unordered_map<Guid, std::unordered_set<Guid>> _dependents{};
		// ロード失敗の negative cache(毎フレームの lazy 解決がディスクを叩き続けないため)。
		std::unordered_set<Guid> _failedGuidLoads{};
		// 生成済み全 Resource(非所有)。破棄時の owner null 化と、drain の削除追跡に使う。
		std::unordered_set<Resource*> _allLive{};
		// 参照ゼロ通知を受けた Resource(非正本のみ回収対象)。DrainDeadResources が再確認して破棄する。
		std::vector<const Resource*> _deadRow{};
	};
}
