#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Assets/Resource.h>
#include <ZnCore/Misc/Guid.h>
#include <cstddef>
#include <cstdint>
#include <memory>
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
	* **寿命モデル**: identity(Guid)は安定、メモリは世代ごとの別インスタンス。
	*  - 登録(正本)エントリ(`_resources`)は**所有ピン**: 参照ゼロでも勝手にアンロードしない(今日の挙動を維持。
	*    weak/LRU 化はエントリ単位のポリシーとして将来足す)。
	*  - 消費側は `TResourcePtr`(侵入参照カウント)でピンする。`Invalidate(guid)` は正本を**外すだけ**
	*    (detach)で、旧世代は残った参照が生かし、最後の Release → dead row → フレーム末 `DrainDeadResources`
	*    で delete される。
	*  - 次の `LoadByGuid` は新インスタンスをロードして正本にする=ホットリロード。
	*  - 破棄順: 破棄時点で参照が残る Resource は手放し(owner=null の zombie)、CPU 実体は最後の Release が
	*    delete する(World のコンポーネントがマネージャより長生きしても安全)。
	*
	* API は型付きテンプレート一本: **`Load<T>(path)`**(assetTypeId → factory で `Resource` サブクラスを生成し
	* `Serialize` を駆動、`TypeId==T::kTypeId` を確かめて `TResourcePtr<T>` を返す)/ **`Add<T>(T&&)`**
	* (procedural/外部生成を所有)。`T` は `ResourceType` concept(Resource 派生 + `kTypeId`)で制約。有効 Guid を持つ
	* Resource は `_resourcesByGuid` にも索引(参照解決用)。async/streaming は follow-up(カウントは atomic 済み)。
	*/
	class ResourceManager final
	{
	public:
		ZNENGINE_API ResourceManager();
		ZNENGINE_API ~ResourceManager();

		ResourceManager(const ResourceManager&) = delete;
		ResourceManager& operator=(const ResourceManager&) = delete;

		/**
		* assetTypeId 駆動の汎用ロード(path キャッシュ=共有)。ヘッダ→factory→`Serialize`。
		* 型不一致(assetTypeId != `T::kTypeId`)/読み込み失敗は空 `TResourcePtr<T>`。
		*/
		template<ResourceType T>
		[[nodiscard]] TResourcePtr<T> Load(const char8_t* path)
		{
			const Resource* r{ LoadResource(path) };
			return TResourcePtr<T>{ (r != nullptr && r->TypeId() == T::kTypeId) ? static_cast<const T*>(r) : nullptr };
		}

		/** procedural/外部生成(fallback 等)の Resource を所有させ、typed ptr を返す(合成キーで所有)。 */
		template<ResourceType T>
		[[nodiscard]] TResourcePtr<T> Add(T&& resource)
		{
			auto owned{ std::make_unique<T>(std::move(resource)) };
			const T* raw{ owned.get() };
			IndexResource(NextSyntheticKey(), std::move(owned));
			return TResourcePtr<T>{ raw };
		}

		/**
		* Guid → アセットファイル絶対パスの対応を登録する(ロードはしない=マッピングのキャッシュ)。
		* 供給元はエディタの SceneSync `RegisterAssetPath`(エディタが IAssetRegistry で解決したパスを送る)。
		* 将来 manifest/cook ディレクトリ規約に差し替え可能な seam。
		*/
		ZNENGINE_API void RegisterGuidPath(const Guid& guid, std::u8string absolutePath);

		/**
		* Guid で Resource を解決する。①ロード済み(`_resourcesByGuid`)→即返す ②登録済みパス→`Load<T>`
		* (path キャッシュに載る=2段キャッシュ)。未登録/失敗は空。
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
		* 最後の Release で自然死する(型制限なし=mesh も安全。旧「EvictByGuid」の置き換え)。
		* negative cache も解除する(未登録 guid では detach なしで解除のみ)。
		*/
		ZNENGINE_API InvalidateResult Invalidate(const Guid& guid);

		/**
		* 指定テクスチャ Guid を参照している**ロード済み ResMaterial**をすべて detach し、その Guid 一覧を返す。
		* テクスチャの RegisterAssetPath がマテリアルのロードより後着した場合の再解決用
		* (結線時に SRV をパラメータブロックへ焼き込むため、後からテクスチャが来ても自動では直らない)。
		* 呼び出し側は返った Guid の結線を無効化(InvalidateMaterial)して再ロードを促すこと。
		*/
		ZNENGINE_API std::vector<Guid> DetachMaterialsReferencingTexture(const Guid& textureGuid);

		/**
		* dead row(参照ゼロになった非正本 Resource)を回収する。フレーム末に 1 回呼ぶ(EngineLoop::Tick)。
		* 再取得で参照が復活したもの・正本(ピン中)はスキップ。回収 = delete(純 CPU データ)。
		*/
		ZNENGINE_API void DrainDeadResources();

	private:
		friend class Resource; // Release()→0 が OnZeroRef で死亡通知する

		/** Release()→0 の通知(main thread 前提)。dead row へ積む(回収は DrainDeadResources)。 */
		ZNENGINE_API void OnZeroRef(const Resource* resource) noexcept;

		/** 汎用ロードの非 template 実体(ヘッダ→factory→Serialize→索引)。失敗/未対応で nullptr。 */
		[[nodiscard]] ZNENGINE_API const Resource* LoadResource(const char8_t* path);
		/** Guid 解決の非 template 実体(ロード済み→登録パス→LoadResource)。 */
		[[nodiscard]] ZNENGINE_API const Resource* LoadResourceByGuid(const Guid& guid);
		/** Resource を所有マップ + guid 索引(有効 Guid のみ)へ登録し、生ポインタを返す。 */
		ZNENGINE_API Resource* IndexResource(std::u8string key, std::unique_ptr<Resource> resource);
		/** path を持たない procedural Resource 用の一意な合成キーを採番する。 */
		[[nodiscard]] ZNENGINE_API std::u8string NextSyntheticKey();

		/** assetTypeId → 空の Resource サブクラスを生成する factory(ctor で登録)。 */
		using ResourceFactoryFn = std::unique_ptr<Resource>(*)();

		uint64_t _nextSyntheticKey{ 0 };
		std::unordered_map<uint32_t, ResourceFactoryFn> _factories{};
		// 全 Resource の一元所有(基底 Resource で多相所有・dtor で Destroy)。key = path / synthetic。
		std::unordered_map<std::u8string, std::unique_ptr<Resource>> _resources{};
		// 非所有(実体は _resources)。有効 Guid → Resource。参照(material albedo 等)の Guid 解決用。
		std::unordered_map<Guid, Resource*> _resourcesByGuid{};
		// Guid → アセットファイル絶対パス(エディタ供給の load-on-demand マッピング。実ロードは遅延)。
		std::unordered_map<Guid, std::u8string> _guidPaths{};
		// ロード失敗の negative cache(毎フレームの lazy 解決がディスクを叩き続けないため)。
		std::unordered_set<Guid> _failedGuidLoads{};
		// 生成済み全 Resource(非所有)。破棄時の GPU 解放+owner null 化と、drain の削除追跡に使う。
		std::unordered_set<Resource*> _allLive{};
		// 参照ゼロ通知を受けた Resource(非正本のみ回収対象)。DrainDeadResources が再確認して破棄する。
		std::vector<const Resource*> _deadRow{};
	};
}
