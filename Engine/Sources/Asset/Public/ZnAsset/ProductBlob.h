#pragma once
#include <ZnCore/Containers/Span.h>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <new>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

/**
* Product payload(relocatable blob)の共通規約(AssetSystemV2 §5。[Hagen] の frozen pointer 設計)。
*
* レイアウト(little-endian):
*   [ProductBlobHeader 16B] magic 'ZPRB' / productVersion / rootSize / totalSize
*   [root struct rootSize B] … HeaderTool が layout を検証する POD(宣言 = レイアウトの単一真実)
*   [tail data]              … ProductSpan / ProductStringRef が指す可変長データ(offset は blob 先頭基準)
*
* - **reflection decode・ヒープ確保・unfreeze パスをしない**: ロード = バイト列を保持して view を開くだけ。
*   フィールドは root struct の固定オフセット直読み、可変長は Resolve(境界チェック付き)。
* - **migration は存在しない**: productVersion(レイアウトハッシュ。HeaderTool 生成)不一致 = Open 失敗
*   = 再 cook(source から再生成可能の原則)。
* - offset は u32(1 blob ≤ 4GB)。大物(ピクセル/頂点/DXIL)は blob に埋めず bulk チャンク参照
*   (ChunkIndex = u32 の BulkIndex 行番号)。
*
* 書き手と配置の規則(writer-locality):
* - **product 宣言は writer が住む C++ モジュールに置く**(Texture 系=ZnTextureCook / Mesh 系=ZnMeshCook)。
*   writer が C#(`ZNSTRUCT(Product, CsWriter)` → schema.json → 生成 ProductWriter)の product は
*   C++ 読み手モジュール(Engine/Assets/Products/=Material/Prefab/UiLayout)に置く。
* - span 要素型の命名: product 専用型は `Product` を冠する(SkeletonJointProduct 等)。CPU/GPU ランタイム型と
*   **宣言を共用**する場合は無接尾辞可(StaticMeshSubMesh 等。改名 = kVersion 昇版 = 全再 cook なので注意)。
*
* 「レイアウトバージョン」の同一概念 4 名(全て同じハッシュ値。改名は波及が大きいため対応表で運用):
*   C++ `ProductTraits<T>::kVersion` = C# 生成 `XxxProductWriter.ProductVersion`
*   = ZPRB header の `productVersion` 欄 = product 封筒 `AssetFileHeader::schemaVersion`(診断スロット)。
*
* **寿命と ABI の前提**(`ProductView` が `reinterpret_cast` で直読みするための条件。破ると UB):
* - blob は `kProductAlignment` 整列の生バイト列であること(`ProductStorage` が型として保証する。
*   借用 span で開く場合は呼び出し側の責任 — `Open` が実アドレスを検証して落とす)。
* - product 型(`ZNSTRUCT(Product)`)は **implicit-lifetime な POD**(トリビアル・仮想無し・
*   ユーザー定義 ctor/dtor 無し)であること。HeaderTool が offsetof/sizeof を static_assert で固定する。
* - `ProductView` は**非所有**。裏付けとなる `ProductStorage`(または借用元バッファ)より
*   長生きしてはならない。`ProductStorage` の move はバッファのアドレスを動かさないので、
*   move しても既に開いた view は無効化されない。
*/
namespace zen
{
	/**
	* product blob の整列要件。root/tail の直読みが未整列アクセスにならないことの根拠で、
	* `ProductStorage` の確保整列でもある。product 型の alignof はこれ以下であること(`ProductView` が static_assert)。
	*/
	inline constexpr size_t kProductAlignment{ 16 };

	/**
	* ロード済み product blob の**所有**バイト列(move-only)。整列を型として保証し、
	* `Res*` がこれを保持することで view が blob 内を直接指せる(コピー無し)。
	* ロード側(ResourceManager)から `Res*` へ move で所有権が渡る。
	*/
	class ProductStorage final
	{
	public:
		ProductStorage() = default;
		~ProductStorage() { Reset(); }

		ProductStorage(const ProductStorage&) = delete;
		ProductStorage& operator=(const ProductStorage&) = delete;

		ProductStorage(ProductStorage&& other) noexcept
			: _data{ std::exchange(other._data, nullptr) }, _size{ std::exchange(other._size, size_t{ 0 }) }
		{
		}
		ProductStorage& operator=(ProductStorage&& other) noexcept
		{
			if (this != &other)
			{
				Reset();
				_data = std::exchange(other._data, nullptr);
				_size = std::exchange(other._size, size_t{ 0 });
			}
			return *this;
		}

		/** 未初期化の領域を確保する(呼び出し側が `MutableBytes` を埋める。ファイル読み用)。 */
		[[nodiscard]] static ProductStorage Allocate(size_t size)
		{
			ProductStorage storage{};
			if (size != 0)
			{
				storage._data = static_cast<std::byte*>(
					::operator new(size, std::align_val_t{ kProductAlignment }));
				storage._size = size;
			}
			return storage;
		}

		/** 既存バイト列から複製する(手続き生成/テストの合成 blob 用)。 */
		[[nodiscard]] static ProductStorage Copy(Span<const std::byte> bytes)
		{
			ProductStorage storage{ Allocate(bytes.size()) };
			if (!bytes.empty())
			{
				std::memcpy(storage._data, bytes.data(), bytes.size());
			}
			return storage;
		}

		[[nodiscard]] Span<const std::byte> Bytes() const noexcept
		{
			return Span<const std::byte>{ _data, _size };
		}
		[[nodiscard]] Span<std::byte> MutableBytes() noexcept { return Span<std::byte>{ _data, _size }; }
		[[nodiscard]] bool Empty() const noexcept { return _size == 0; }
		[[nodiscard]] size_t Size() const noexcept { return _size; }

		void Reset() noexcept
		{
			if (_data != nullptr)
			{
				::operator delete(_data, _size, std::align_val_t{ kProductAlignment });
				_data = nullptr;
				_size = 0;
			}
		}

	private:
		std::byte* _data{ nullptr };
		size_t _size{ 0 };
	};

	/**
	* product 型のレイアウト契約(HeaderTool が `<Module>.products.generated.h` に特殊化を生成する)。
	* kVersion = レイアウトハッシュ(フィールド名/型/オフセットから決定的に導出。C# ProductWriter と一致)。
	* ProductSpan<T> の要素が product struct なら要素の kVersion も畳む(2026-09-15): root の版だけを照合する
	* Open が、ネスト record のフィールド追加(stride 変更)を必ず検出する。
	*/
	template<class T>
	struct ProductTraits; // 特殊化のみ(未生成の型を Open しようとするとコンパイルエラー)

	/** blob 先頭の検証ヘッダ(16B)。 */
	struct ProductBlobHeader final
	{
		static constexpr uint32_t kMagic{ 0x42525A50u }; // 'ZPRB'

		uint32_t magic{ kMagic };
		uint32_t productVersion{ 0 }; // レイアウトハッシュ(HeaderTool 生成の ProductTraits<T>::kVersion)
		uint32_t rootSize{ 0 };       // root struct のサイズ(= ProductTraits<T>::kSize)
		uint32_t totalSize{ 0 };      // blob 全体(ヘッダ含む)
	};
	static_assert(sizeof(ProductBlobHeader) == 16);

	/** blob 内 UTF-8 文字列参照(offset は blob 先頭基準)。 */
	struct ProductStringRef final
	{
		uint32_t offset{ 0 };
		uint32_t length{ 0 };
	};
	static_assert(sizeof(ProductStringRef) == 8);

	/** blob 内配列参照(offset は blob 先頭基準・要素は POD)。 */
	template<class T>
	struct ProductSpan final
	{
		uint32_t offset{ 0 };
		uint32_t count{ 0 };
	};
	static_assert(sizeof(ProductSpan<uint32_t>) == 8);

	/**
	* **フラット product**(span/string 無し=root のみ)の native 書き手ヘルパ。
	* C# generator を通らない native cooker(TextureCook 等)用。root 領域はゼロ初期化済みで
	* fill がフィールド代入だけを行う=パディングはゼロのまま(決定性・原則 7)。
	*/
	template<class T, class TFill>
	[[nodiscard]] std::vector<std::byte> BuildFlatProductBlob(TFill&& fill)
	{
		std::vector<std::byte> blob(sizeof(ProductBlobHeader) + sizeof(T), std::byte{ 0 });
		ProductBlobHeader header{};
		header.productVersion = ProductTraits<T>::kVersion;
		header.rootSize = sizeof(T);
		header.totalSize = static_cast<uint32_t>(blob.size());
		std::memcpy(blob.data(), &header, sizeof(header));
		fill(*reinterpret_cast<T*>(blob.data() + sizeof(ProductBlobHeader)));
		return blob;
	}

	/**
	* span/string 付き product の native 書き手(TextureCook/MeshCook 等の C++ cooker 用)。
	* root はゼロ初期化済み領域(パディング決定性)で、`Root()` にフィールド代入し、
	* 可変長は `Append`/`AppendString`(整列+末尾追記。返り値の参照を root へ代入する)。
	* C# 側の生成 Writer と同じ blob 形('ZPRB' header+root+tail)を出す。
	*/
	template<class TRoot>
	class ProductBlobBuilder final
	{
	public:
		ProductBlobBuilder()
			: _rootBytes(sizeof(TRoot), std::byte{ 0 })
		{
		}

		[[nodiscard]] TRoot& Root() noexcept { return *reinterpret_cast<TRoot*>(_rootBytes.data()); }

		/** 要素列を tail へ追記する(要素アラインでパディング。**要素は POD・パディング無しであること**)。 */
		template<class T>
		[[nodiscard]] ProductSpan<T> Append(Span<const T> items)
		{
			Pad(alignof(T));
			ProductSpan<T> span{};
			span.offset = TailOffset();
			span.count = static_cast<uint32_t>(items.size());
			const auto* bytes{ reinterpret_cast<const std::byte*>(items.data()) };
			_tail.insert(_tail.end(), bytes, bytes + items.size() * sizeof(T));
			return span;
		}

		[[nodiscard]] ProductStringRef AppendString(std::u8string_view text)
		{
			ProductStringRef ref{};
			ref.offset = TailOffset();
			ref.length = static_cast<uint32_t>(text.size());
			const auto* bytes{ reinterpret_cast<const std::byte*>(text.data()) };
			_tail.insert(_tail.end(), bytes, bytes + text.size());
			return ref;
		}

		[[nodiscard]] std::vector<std::byte> Finish() const
		{
			std::vector<std::byte> blob(sizeof(ProductBlobHeader) + _rootBytes.size() + _tail.size());
			ProductBlobHeader header{};
			header.productVersion = ProductTraits<TRoot>::kVersion;
			header.rootSize = static_cast<uint32_t>(_rootBytes.size());
			header.totalSize = static_cast<uint32_t>(blob.size());
			std::memcpy(blob.data(), &header, sizeof(header));
			std::memcpy(blob.data() + sizeof(header), _rootBytes.data(), _rootBytes.size());
			std::memcpy(blob.data() + sizeof(header) + _rootBytes.size(), _tail.data(), _tail.size());
			return blob;
		}

	private:
		[[nodiscard]] uint32_t TailOffset() const noexcept
		{
			return static_cast<uint32_t>(sizeof(ProductBlobHeader) + _rootBytes.size() + _tail.size());
		}

		void Pad(size_t align)
		{
			while ((sizeof(ProductBlobHeader) + _rootBytes.size() + _tail.size()) % align != 0)
			{
				_tail.push_back(std::byte{ 0 });
			}
		}

		std::vector<std::byte> _rootBytes; // ゼロ初期化済み root 領域(パディングもゼロ=決定性)
		std::vector<std::byte> _tail{};
	};

	/**
	* product blob の**型付き**読み口。`Open` がヘッダ(magic/version/rootSize/totalSize)と
	* 整列を検証し、以後は固定オフセット直読み+検証付き `TryResolve`。
	*
	* 型付きである意味: root 型が view に固定されるため `Open<A>` した blob から `Root<B>()` を
	* 取り出す誤用が**書けない**(旧 `ProductBlobView` は非型付きで、同サイズの別型なら検証も素通りした)。
	*
	* blob バイト列(`ProductStorage` または借用 span)は view より長く生かすこと(view は非所有)。
	*/
	template<class TRoot>
	class ProductView final
	{
	public:
		// 直読みの前提: product 型の整列要件は blob の確保整列に収まること。
		static_assert(alignof(TRoot) <= kProductAlignment, "product 型の alignof が kProductAlignment を超えている");

		/**
		* 検証付きで開く。失敗(短い/未整列/magic 不一致/version 不一致/サイズ矛盾)は nullopt = 再 cook 対象。
		* 期待 version は `ProductTraits<TRoot>::kVersion` を内部で使う(引数で渡さない = 取り違え不能)。
		*/
		[[nodiscard]] static std::optional<ProductView> Open(Span<const std::byte> blob)
		{
			if (blob.size() < sizeof(ProductBlobHeader))
			{
				return std::nullopt;
			}
			// 直読みの前提(整列)。mmap や借用バッファ由来で未整列なら読まずに落とす。
			if (reinterpret_cast<uintptr_t>(blob.data()) % kProductAlignment != 0)
			{
				return std::nullopt;
			}
			ProductBlobHeader header{};
			std::memcpy(&header, blob.data(), sizeof(header));
			if (header.magic != ProductBlobHeader::kMagic
				|| header.productVersion != ProductTraits<TRoot>::kVersion
				|| header.rootSize != sizeof(TRoot)
				|| header.totalSize != blob.size()
				|| sizeof(ProductBlobHeader) + header.rootSize > blob.size())
			{
				return std::nullopt;
			}
			return ProductView{ blob };
		}

		/** root struct(POD)。blob 内を指す(コピーしない)。 */
		[[nodiscard]] const TRoot& Root() const noexcept
		{
			return *reinterpret_cast<const TRoot*>(_blob.data() + sizeof(ProductBlobHeader));
		}

		/** blob 全体(バイト列を持ち回す型=Prefab/UiLayout の中身受け渡し等)。 */
		[[nodiscard]] Span<const std::byte> Bytes() const noexcept { return _blob; }

		/**
		* 配列の解決。**破損(nullopt)と正当な空(空 Span)を区別する**。
		* 検証: 要素整列 / tail 領域内(header・root を指す offset を弾く) / 終端超過。
		*/
		template<class T>
		[[nodiscard]] std::optional<Span<const T>> TryResolve(const ProductSpan<T>& span) const
		{
			if (span.count == 0)
			{
				return Span<const T>{}; // 正当な空(offset は未使用)
			}
			const uint64_t begin{ span.offset };
			const uint64_t bytes{ static_cast<uint64_t>(span.count) * sizeof(T) };
			if (begin < TailBegin() || begin % alignof(T) != 0 || begin + bytes > _blob.size())
			{
				return std::nullopt;
			}
			return Span<const T>{ reinterpret_cast<const T*>(_blob.data() + begin), span.count };
		}

		/**
		* 破損を**空として扱う**解決(名前で意図を明示する)。asset ロードでは使わない —
		* 「破損 = 再 cook 対象」を fail-loud に扱う必要があるため `TryResolve`/`ResolveInto` を使う。
		* 用途は**取りこぼしてよい入力**(IPC メッセージ等。破損メッセージは 1 件破棄で足りる)。
		*/
		template<class T>
		[[nodiscard]] Span<const T> ResolveOr(const ProductSpan<T>& span) const
		{
			return TryResolve(span).value_or(Span<const T>{});
		}
		[[nodiscard]] std::u8string_view ResolveOr(const ProductStringRef& text) const
		{
			return TryResolve(text).value_or(std::u8string_view{});
		}

		/** 文字列(UTF-8)の解決。空文字列は正当・範囲外は nullopt。 */
		[[nodiscard]] std::optional<std::u8string_view> TryResolve(const ProductStringRef& text) const
		{
			if (text.length == 0)
			{
				return std::u8string_view{};
			}
			const uint64_t begin{ text.offset };
			if (begin < TailBegin() || begin + text.length > _blob.size())
			{
				return std::nullopt;
			}
			return std::u8string_view{ reinterpret_cast<const char8_t*>(_blob.data() + begin), text.length };
		}

	private:
		explicit ProductView(Span<const std::byte> blob) noexcept : _blob{ blob } {}

		/** tail(可変長領域)の開始 = header + root。参照はここより手前を指してはならない。 */
		[[nodiscard]] static constexpr uint64_t TailBegin() noexcept
		{
			return sizeof(ProductBlobHeader) + sizeof(TRoot);
		}

		Span<const std::byte> _blob;
	};

	/**
	* `TryResolve` の糖衣。**破損なら false**(読み込み失敗にする)、解決できたら `out` へ入れて true。
	* 参照が多い型で `if (!ResolveInto(...) || !ResolveInto(...)) { return false; }` と束ねるために使う
	* (「破損を空として続行しない」= fail-loud の既定を、呼び出し側の書き忘れに依存させない)。
	*/
	template<class TRoot, class T>
	[[nodiscard]] inline bool ResolveInto(
		const ProductView<TRoot>& view, const ProductSpan<T>& span, Span<const T>& out)
	{
		const std::optional<Span<const T>> resolved{ view.TryResolve(span) };
		if (!resolved)
		{
			return false;
		}
		out = *resolved;
		return true;
	}

	template<class TRoot>
	[[nodiscard]] inline bool ResolveInto(
		const ProductView<TRoot>& view, const ProductStringRef& text, std::u8string_view& out)
	{
		const std::optional<std::u8string_view> resolved{ view.TryResolve(text) };
		if (!resolved)
		{
			return false;
		}
		out = *resolved;
		return true;
	}
}
