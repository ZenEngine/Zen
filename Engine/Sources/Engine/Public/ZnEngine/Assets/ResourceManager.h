#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Assets/Resource.h>
#include <ZnRhi/RhiFwd.h>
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
	class GpuUploadManager; // ZnRenderCore/GpuUploadManager.h
	/** Guid を unordered_map のキーにするための軽量ハッシュ(std::hash<Guid> 未定義のため)。 */
	struct GuidHash final
	{
		[[nodiscard]] size_t operator()(const Guid& g) const noexcept
		{
			return static_cast<size_t>(g.low ^ (g.high * 0x9E3779B97F4A7C15ull));
		}
	};

	/**
	* runtime Resource の所有 + 解決(load/cache)を担う最小マネージャ。
	*
	* 責務: Resource の**寿命所有**・**キー(path)での解決とキャッシュ(=共有)**。アプリ/合成ルートは
	* ここ経由で Resource を得る(自前で所有しない)。GPU リソースを持つ Resource の破棄に device が要るため
	* device を ctor で受け取り、デストラクタで所有 Resource を破棄する(**device 破棄より前に本マネージャを破棄すること**)。
	*
	* **全 Resource を基底 `Resource` として一元所有**(`_resources`: path/synthetic key → `unique_ptr<Resource>`)。
	* API は型付きテンプレート一本: **`Load<T>(path)`**(assetTypeId → factory で `Resource` サブクラスを生成し
	* `Serialize`→`PostLoad` を駆動、`TypeId==T::kTypeId` を確かめて `TResourcePtr<T>` を返す)/ **`Add<T>(T&&)`**
	* (procedural/外部生成を所有)。`T` は `ResourceType` concept(Resource 派生 + `kTypeId`)で制約。有効 Guid を持つ
	* Resource は `_resourcesByGuid` にも索引(参照解決用)。async/参照カウント/handle/Guid→path の load-on-demand は follow-up。
	*/
	class ResourceManager final
	{
	public:
		ZNENGINE_API ResourceManager(rhi::Device& device, GpuUploadManager& uploads);
		ZNENGINE_API ~ResourceManager();

		ResourceManager(const ResourceManager&) = delete;
		ResourceManager& operator=(const ResourceManager&) = delete;

		/**
		* assetTypeId 駆動の汎用ロード(path キャッシュ=共有)。ヘッダ→factory→`Serialize`→`PostLoad`。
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

		/**
		* テクスチャ参照 Guid を bindless SRV index へ解決する(マテリアルの albedo 等が使う)。
		* ロード/登録済みで有効 Guid を持つテクスチャを索引済み。未登録(未ロード/未 cook)は `kInvalidBindlessIndex`。
		* 注: 現状は**ロード済み Resource の索引のみ**。Guid→path の load-on-demand(manifest/命名規約)は follow-up。
		*/
		[[nodiscard]] ZNENGINE_API uint32_t ResolveTextureSrv(const Guid& guid) const;

		/**
		* Guid のロード済み Resource をキャッシュから外す(ホットリロード用)。次の LoadByGuid が再ロードする。
		* typeId が一致する場合のみ evict する(mesh 等は描画側が生ポインタを保持しており安全に外せないため、
		* 呼び出し側が data-only の型に限定する。例: ResMaterial::kTypeId)。外したら true。
		*/
		ZNENGINE_API bool EvictByGuid(const Guid& guid, uint32_t typeId);

		/**
		* 指定テクスチャ Guid を参照している**ロード済み ResMaterial**をすべて evict し、その Guid 一覧を返す。
		* テクスチャの RegisterAssetPath がマテリアルのロードより後着した場合の再解決用
		* (マテリアルは PostLoad 時点で SRV を焼き込むため、後からテクスチャが来ても自動では直らない)。
		* 呼び出し側は返った Guid の結線を無効化(InvalidateMaterial)して再ロードを促すこと。
		*/
		ZNENGINE_API std::vector<Guid> EvictMaterialsReferencingTexture(const Guid& textureGuid);

	private:
		/** 汎用ロードの非 template 実体(ヘッダ→factory→Serialize→PostLoad→索引)。失敗/未対応で nullptr。 */
		[[nodiscard]] ZNENGINE_API const Resource* LoadResource(const char8_t* path);
		/** Guid 解決の非 template 実体(ロード済み→登録パス→LoadResource)。 */
		[[nodiscard]] ZNENGINE_API const Resource* LoadResourceByGuid(const Guid& guid);
		/** Resource を所有マップ + guid 索引(有効 Guid のみ)へ登録し、生ポインタを返す。 */
		ZNENGINE_API Resource* IndexResource(std::u8string key, std::unique_ptr<Resource> resource);
		/** path を持たない procedural Resource 用の一意な合成キーを採番する。 */
		[[nodiscard]] ZNENGINE_API std::u8string NextSyntheticKey();

		/** assetTypeId → 空の Resource サブクラスを生成する factory(ctor で登録)。 */
		using ResourceFactoryFn = std::unique_ptr<Resource>(*)();

		rhi::Device& _device;
		GpuUploadManager& _uploads;
		uint64_t _nextSyntheticKey{ 0 };
		std::unordered_map<uint32_t, ResourceFactoryFn> _factories{};
		// 全 Resource の一元所有(基底 Resource で多相所有・dtor で Destroy)。key = path / synthetic。
		std::unordered_map<std::u8string, std::unique_ptr<Resource>> _resources{};
		// 非所有(実体は _resources)。有効 Guid → Resource。参照(material albedo 等)の Guid 解決用。
		std::unordered_map<Guid, Resource*, GuidHash> _resourcesByGuid{};
		// Guid → アセットファイル絶対パス(エディタ供給の load-on-demand マッピング。実ロードは遅延)。
		std::unordered_map<Guid, std::u8string, GuidHash> _guidPaths{};
		// ロード失敗の negative cache(毎フレームの lazy 解決がディスクを叩き続けないため)。
		std::unordered_set<Guid, GuidHash> _failedGuidLoads{};
	};
}
