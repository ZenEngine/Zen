#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnAsset/ProductBlob.h> // ProductStorage / ProductView
#include <ZnAsset/AssetTypeNames.h> // HashAssetTypeName(型 ID の導出)
#include <ZnEngine/Assets/ResourceId.h> // ResourceId(TResourcePtr::SetResourceId)
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Containers/Span.h>
#include <atomic>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <utility>

namespace zen
{
	class ResourceManager;
	struct AssetFileHeader;

	/**
	* `LoadProduct` に渡す文脈。cooked payload の**所有バイト列** + header(bulk 索引/schemaVersion)+ path を持つ。
	* **device 非依存**(GPU に触れない=将来 worker スレッドで decode 可能)。bulk は `ReadAssetBulkChunk(path, header.bulkChunks[i])`
	* で読む。payload は全型 **ZPRB product blob**(ZNSTRUCT(Product) 宣言=レイアウトの単一真実。
	* `ProductView<T>::Open` が version 照合 → 不一致は fail-loud=再 cook 対象)。大物は bulk チャンク参照。
	*
	* `payload` は**借用ではなく所有**で、`LoadProduct` の実装が `std::move` で奪ってよい
	* (奪った先が生きている限り view が有効。奪わなければ呼び出し側が解放する)。
	*/
	struct ResourceLoadContext final
	{
		ProductStorage payload;
		const AssetFileHeader& header;
		const char8_t* path;
	};

	/**
	* アセット型の wire identity を宣言する(`Resource` 派生の具象型に**必須**)。
	*
	* 引数は**正典型名**の文字列リテラル(`u8"Zen.StaticMesh"` 等)。wire 型 ID はここから
	* FNV-1a 32bit で導出されるので、数値を人間が選ぶ場所は存在しない。C# 側の対応する
	* ソース型には同じ名前で `[AssetType("Zen.StaticMesh")]` を書く(両言語の単一真実=この文字列)。
	*
	* **名前のリネームは wire 互換を壊す**(既存 .znasset が別型に見える)。クラス名を変えても
	* ここは追従させないこと。どうしても変える場合は全アセット resave が要る。
	*
	* 重複(別の型に同じ名前)は HeaderTool が C++/C# 双方の宣言を集めてビルドエラーにする。
	*/
#define ZN_ASSET_TYPE(canonicalName)                                                      \
	static constexpr const char8_t* kTypeName{ canonicalName };                             \
	static constexpr ::zen::AssetTypeId kTypeId{ ::zen::HashAssetTypeName(canonicalName) }; \
	[[nodiscard]] ::zen::AssetTypeId TypeId() const noexcept override { return kTypeId; }

	/**
	* ランタイム資産(runtime object)の多相基底(**純 CPU データ**)。ロードは `Serialize`
	* (cooked payload/bulk → 自身の CPU データフィールドを復元)の 1 段のみ。
	* GPU 実体はここでは持たない — Guid→GPU 実体の対応はブリッジ層(RenderIntegration のキャッシュ群)が
	* 持つ(Engine は Renderer を知らず、device 無しで動く=ヘッドレス/cook ツールで再利用可能)。
	*
	* **寿命モデル(O3DE 型の identity/インスタンス分離)**: identity は Guid で安定、メモリは世代ごとの
	* 別インスタンス。ResourceManager の登録(正本)エントリが所有ピンを持ち、消費側は `TResourcePtr` の
	* 侵入参照カウントでピンする。ホットリロードは「新インスタンスをロード → 消費側が再バインド →
	* 旧世代は最後の Release で自然死」(in-place 書き換えはしない)。カウントが 0 になった非正本は
	* owner(ResourceManager)の dead row に積まれ、フレーム末に delete される。
	* owner が既に無い(マネージャ破棄後の zombie)場合は自己 delete。
	*
	* `TypeId()` は非 RTTI 環境での安全な down-cast 用(ResourceManager が `TypeId()==T::kTypeId` を確かめて static_cast)。
	* 仮想 dispatch は ResourceManager と同じ ZnEngine 内で起きるため DLL 越境の vtable 問題は無い。
	*/
	class Resource
	{
	public:
		virtual ~Resource() = default;

		/** wire 型 ID(.znasset ヘッダ assetTypeId と一致)。安全 cast/factory 照合に使う。 */
		[[nodiscard]] virtual AssetTypeId TypeId() const noexcept = 0;

		/**
		* cooked product(payload blob + bulk)から自身を立ち上げる(既定 false=未対応)。
		*
		* **契約**(AssetSystemV2 §5。破ると Res が第 3 の表現になる):
		*   ① `ProductView<T>::Open`(version/整列の照合)
		*   ② product 内の全参照の**検証**(ここで落とす=以後は無検査 view)
		*   ③ bulk チャンクの束縛(`ReadAssetBulkChunk`)
		*   ④ 型固有の軽い正規化(wire enum → ランタイム enum 等)
		* **wire フィールドを Res のメンバへ 1 対 1 で写す実装は禁止**。blob は `AdoptProduct` で
		* 保持し、view として公開する(コピーせず、product 型を第 2 の宣言にしない)。
		*/
		virtual bool LoadProduct(ResourceLoadContext& ctx)
		{
			(void)ctx;
			return false;
		}

		//--- 依存との結び付け(対応型のみ override。Docs/Design/MaterialInstance.md §2-2)-----------

		/**
		* Hard 依存が揃った後に、他の資産(の現世代)へ結び付く型か。true の型は `Link` が成功するまで**公開されない**
		* (SelfOnly の要求も完了しない・`TryGet` はどのポリシーでも返さない・Ready リスナーも呼ばれない)。
		*/
		[[nodiscard]] virtual bool RequiresLink() const noexcept { return false; }

		/**
		* Hard 依存が揃った時点(ゲームスレッド・1 世代につき 1 回)に呼ばれる。`context` で引けるのは自分の Hard import の
		* Ready な現世代だけ。引いた相手は「結び付け」として記録され、相手が再読み込みされるとこの資産も読み直される。
		* false = 自分の失敗(FailedSelf)。
		*/
		[[nodiscard]] virtual bool Link(class ResourceLinkContext& context)
		{
			(void)context;
			return true;
		}

		//--- residency(CPU bulk。対応型のみ override。AssetSystemV2 RuntimeAPI §3)-----------
		// bulk へのアクセスは Span を毎回引くこと(生ポインタを保持しない)— Evict/再取得で実体が入れ替わる。

		/** CPU bulk の解放(EvictCpuBulk)に対応する型か。 */
		[[nodiscard]] virtual bool SupportsBulkEviction() const { return false; }
		/** CPU bulk を解放する(identity/メタは常駐のまま。GPU upload 済みが前提=呼ぶのは bridge)。 */
		virtual void EvictBulk() {}
		/** CPU bulk が常駐しているか(Evict 済みなら false)。 */
		[[nodiscard]] virtual bool HasBulkResident() const { return true; }
		/** EnsureCpuBulk の適用(ゲームスレッド)。fresh は同型・同 id の decode 済み新インスタンス。 */
		virtual void AdoptBulk(Resource& fresh) { (void)fresh; }

		[[nodiscard]] const Guid& SourceGuid() const noexcept { return _guid; }
		void SetSourceGuid(const Guid& guid) noexcept { _guid = guid; }

		/**
		* インスタンス世代(identity メタデータ)。ResourceManager がロード確定時に Row の世代を
		* スタンプする。ホットリロードの新インスタンスは新世代=Guid+世代 で「どの実体か」を
		* 一意に指せる(renderer 側ランタイムシステムのキーが典型消費者)。
		*/
		[[nodiscard]] uint32_t Generation() const noexcept { return _generation; }
		void SetGeneration(uint32_t generation) noexcept { _generation = generation; }

		//--- 侵入参照カウント(TResourcePtr が呼ぶ。const 参照から数えるため const)。
		void AddRef() const noexcept { _refCount.fetch_add(1, std::memory_order_relaxed); }
		/** 参照を放す。0 になったら owner の dead row へ(owner 無しは自己 delete)。DLL 越境のため out-of-line。 */
		ZNENGINE_API void Release() const noexcept;
		[[nodiscard]] uint32_t RefCount() const noexcept { return _refCount.load(std::memory_order_relaxed); }

	protected:
		Resource() = default;
		// 参照カウント/owner はインスタンス固有(移動・コピーで運ばない)。登録済み Resource が移動される
		// ことはない(unique_ptr 所有)ため、これは Add<T>(T&&)/FromRecord 等の「登録前の値運搬」専用。
		// product blob は move でのみ運ぶ(コピー元は blob を持たない手続き生成のみ=空)。
		Resource(const Resource& other) noexcept : _guid{ other._guid }, _generation{ other._generation } {}
		Resource(Resource&& other) noexcept
			: _guid{ other._guid }, _generation{ other._generation }, _product{ std::move(other._product) } {}
		Resource& operator=(const Resource& other) noexcept { _guid = other._guid; _generation = other._generation; return *this; }
		Resource& operator=(Resource&& other) noexcept
		{
			_guid = other._guid;
			_generation = other._generation;
			_product = std::move(other._product);
			return *this;
		}

		/**
		* ロード済み product blob の所有権を引き取る(`LoadProduct` から `std::move(ctx.payload)` で渡す)。
		* 以後この Res が生きている間、blob 内を指す view/Span は有効(`ProductStorage` の move は
		* バッファのアドレスを動かさない)。
		*/
		void AdoptProduct(ProductStorage&& product) noexcept { _product = std::move(product); }

		/** 保持している product blob(未ロード/手続き生成なら空)。 */
		[[nodiscard]] Span<const std::byte> ProductBytes() const noexcept { return _product.Bytes(); }

		Guid _guid{};
		uint32_t _generation{ 0 }; // identity メタ(Row.generation のスタンプ。値運搬でコピーされる)
		ProductStorage _product{};  // 保持した product blob(view/Span の裏付け。move-only)

	private:
		friend class ResourceManager;
		mutable std::atomic<uint32_t> _refCount{ 0 };
		ResourceManager* _owner{ nullptr }; // 非所有 backptr(死亡通知先。マネージャ破棄で null 化=zombie)
		bool _canonical{ false };           // 正本(マネージャの登録エントリが所有ピン)か。Invalidate で false
		mutable bool _inDeadRow{ false };   // dead row 二重積み防止(drain が再確認して外す)
	};

	/**
	* **型を落とした**ピン(AddRef/Release で参照先を生かす RAII)。`TResourcePtr<T>` は T が完全型であることを
	* 要求する(ResourceType 制約)ため、**自分と同じ型の Resource を参照するメンバ**(例: Dynamic Material Instance が
	* 親 ResMaterial を持つ)では使えない。そのための最小の口。型付きで見せるのは持ち主の責務(static_cast)。
	* 非直列化(wire は id の Guid のみ)。コピー/移動は参照カウントを正しく運ぶ。
	*/
	class ResourcePin final
	{
	public:
		ResourcePin() = default;
		explicit ResourcePin(const Resource* ptr) noexcept
			: _id{ ptr != nullptr ? ptr->SourceGuid() : Guid{} }, _ptr{ ptr }
		{
			if (_ptr != nullptr) { _ptr->AddRef(); }
		}
		ResourcePin(const ResourcePin& other) noexcept : _id{ other._id }, _ptr{ other._ptr }
		{
			if (_ptr != nullptr) { _ptr->AddRef(); }
		}
		ResourcePin(ResourcePin&& other) noexcept : _id{ other._id }, _ptr{ other._ptr } { other._ptr = nullptr; }
		ResourcePin& operator=(const ResourcePin& other) noexcept
		{
			if (other._ptr != nullptr) { other._ptr->AddRef(); }
			if (_ptr != nullptr) { _ptr->Release(); }
			_id = other._id;
			_ptr = other._ptr;
			return *this;
		}
		ResourcePin& operator=(ResourcePin&& other) noexcept
		{
			if (this != &other)
			{
				if (_ptr != nullptr) { _ptr->Release(); }
				_id = other._id;
				_ptr = other._ptr;
				other._ptr = nullptr;
			}
			return *this;
		}
		~ResourcePin()
		{
			if (_ptr != nullptr) { _ptr->Release(); }
		}

		[[nodiscard]] const Guid& GetResourceId() const noexcept { return _id; }
		[[nodiscard]] const Resource* Get() const noexcept { return _ptr; }
		[[nodiscard]] bool IsValid() const noexcept { return _ptr != nullptr; }

	private:
		Guid _id{};
		const Resource* _ptr{ nullptr };
	};

	/**
	* `Resource` 派生かつ wire 型 ID を持つ具象 Resource 型。`Load<T>`/`Add<T>`/`TResourcePtr<T>` の制約。
	* `ZN_ASSET_TYPE` を書き忘れた型はここで弾かれる(型 ID の宣言は**必須**)。
	*/
	template<class T>
	concept ResourceType = std::derived_from<T, Resource> && requires
	{
		{ T::kTypeId } -> std::convertible_to<AssetTypeId>;
		{ T::kTypeName } -> std::convertible_to<const char8_t*>;
	} && T::kTypeId.IsValid();

	/**
	* `Resource::Link` に渡される入口(ResourceManager が実装)。自分の Hard import のうち **Ready な現世代**だけを Guid で引ける
	* (import に無い Guid・未 Ready・型違いは null)。引けた相手は結び付けとして記録される(相手の再読み込みで自分も読み直される)。
	*/
	class ResourceLinkContext
	{
	public:
		[[nodiscard]] virtual const Resource* FindLinked(const Guid& id) = 0;

		template<ResourceType T>
		[[nodiscard]] const T* Find(const Guid& id)
		{
			const Resource* resource{ FindLinked(id) };
			return resource != nullptr && resource->TypeId() == T::kTypeId ? static_cast<const T*>(resource) : nullptr;
		}

	protected:
		~ResourceLinkContext() = default;
	};

	/**
	* Resource への型付き**所有**ハンドル(参照カウント)。**参照 identity(`_id`=対象アセットの Guid)を持ち
	* 直列化される**(エディタが詳細パネルで設定/永続化する参照)＋ **解決済みポインタ `_ptr`(runtime のみ・
	* 非直列化・保持中は AddRef でピン)** を束ねる。`Load<T>`/`Add<T>` の戻り値。未解決/型不一致は
	* `!ptr`/`IsValid()==false`。直列化の wire は Guid 16B のみ(コピー/破棄のカウント操作は wire に影響しない)。
	*
	* `kResourceTypeId`(=`T::kTypeId`)はリフレクションが本型を「T 型アセットへの参照」と分類するための signal
	* (ZnCore の `AddField` がこの静的定数をダックタイプで検出 → `ReflectedKind::ResourceRef`。ZnCore は本型を
	* 直接知らずに済む)。`_id` は**先頭メンバ**(reflection が field.offset で Guid を読めるように)。
	* リフレクション経由の代入は型消去 memcpy ではなく `resourceAssignFn`(=SetAssetId)を通すこと(参照の解放漏れ防止)。
	*/
	template<ResourceType T>
	class TResourcePtr final
	{
	public:
		/** リフレクション signal: 参照先アセットの wire 型 ID(schema の resourceTypeId → エディタが型制約に使う)。 */
		static constexpr AssetTypeId kResourceTypeId{ T::kTypeId };

		/**
		* 本型は参照先を**所有する**(参照カウントでピンし、cook の ImportMap では kind=Hard =
		* 親の Ready 閉包に入る)。非所有の `TResourceId<T>` と区別するための signal で、
		* リフレクションがダックタイプで読む(`kResourceTypeId` は「何を指すか」しか運ばない)。
		*/
		static constexpr bool kOwnsResource{ true };

		TResourcePtr() = default;
		explicit TResourcePtr(const T* ptr) noexcept
			: _id{ ptr != nullptr ? ptr->SourceGuid() : Guid{} }, _ptr{ ptr }
		{
			if (_ptr != nullptr) { _ptr->AddRef(); }
		}
		explicit TResourcePtr(const Guid& id) noexcept : _id{ id } {} // 未解決の参照(id のみ・遅延解決)

		TResourcePtr(const TResourcePtr& other) noexcept : _id{ other._id }, _ptr{ other._ptr }
		{
			if (_ptr != nullptr) { _ptr->AddRef(); }
		}
		TResourcePtr(TResourcePtr&& other) noexcept : _id{ other._id }, _ptr{ other._ptr }
		{
			other._ptr = nullptr;
		}
		TResourcePtr& operator=(const TResourcePtr& other) noexcept
		{
			// 先に AddRef(自己代入・同一対象でも安全)。
			if (other._ptr != nullptr) { other._ptr->AddRef(); }
			if (_ptr != nullptr) { _ptr->Release(); }
			_id = other._id;
			_ptr = other._ptr;
			return *this;
		}
		TResourcePtr& operator=(TResourcePtr&& other) noexcept
		{
			if (this != &other)
			{
				if (_ptr != nullptr) { _ptr->Release(); }
				_id = other._id;
				_ptr = other._ptr;
				other._ptr = nullptr;
			}
			return *this;
		}
		~TResourcePtr()
		{
			if (_ptr != nullptr) { _ptr->Release(); }
		}

		/** 参照アセットの identity(直列化される)。 */
		[[nodiscard]] const Guid& GetResourceId() const noexcept { return _id; }

		/** 参照先変更=未解決に戻す(旧参照は解放)。同一 id は no-op(解決済みキャッシュを壊さない)。 */
		void SetResourceId(const ResourceId& id) noexcept { SetResourceIdInternal(id.value); }

		/**
		* **リフレクション専用**(`TypeInfo` の `resourceAssignFn` が呼ぶ経路)。ZnCore は
		* `ResourceId` を知らず `Guid` しか扱えないため、生 Guid を受ける口がここに要る。
		* 通常のコードは `SetResourceId(const ResourceId&)` を使うこと。
		*/
		void SetResourceIdInternal(const Guid& id) noexcept
		{
			if (_id == id)
			{
				return;
			}
			if (_ptr != nullptr) { _ptr->Release(); _ptr = nullptr; }
			_id = id;
		}

		[[nodiscard]] const T* Get() const noexcept { return _ptr; }
		[[nodiscard]] const T* operator->() const noexcept { return _ptr; }
		[[nodiscard]] const T& operator*() const noexcept { return *_ptr; }
		[[nodiscard]] explicit operator bool() const noexcept { return _ptr != nullptr; }
		[[nodiscard]] bool IsValid() const noexcept { return _ptr != nullptr; }

	private:
		Guid _id{};                // 参照アセットの identity(直列化・エディタ設定)。先頭メンバ=reflection が offset0 で読む。
		const T* _ptr{ nullptr };  // 解決済みポインタ(保持中は AddRef ピン。runtime のみ・非直列化)
	};
}
