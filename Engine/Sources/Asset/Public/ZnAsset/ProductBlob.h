#pragma once
#include <ZnCore/Containers/Span.h>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string_view>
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
*/
namespace zen
{
	/**
	* product 型のレイアウト契約(HeaderTool が `<Module>.products.generated.h` に特殊化を生成する)。
	* kVersion = レイアウトハッシュ(フィールド名/型/オフセットから決定的に導出。C# ProductWriter と一致)。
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
	* product blob の読み口。`Open` がヘッダ(magic/version/rootSize/totalSize)を検証し、
	* 以後は固定オフセット直読み+境界チェック付き Resolve。blob バイト列は呼び出し側が
	* view より長く生かすこと(view は非所有)。
	*/
	class ProductBlobView final
	{
	public:
		/** 検証付きで開く。失敗(短い/magic 不一致/version 不一致/サイズ矛盾)は nullopt = 再 cook 対象。 */
		template<class TRoot>
		[[nodiscard]] static std::optional<ProductBlobView> Open(
			Span<const std::byte> blob, uint32_t expectedVersion)
		{
			if (blob.size() < sizeof(ProductBlobHeader))
			{
				return std::nullopt;
			}
			ProductBlobHeader header{};
			std::memcpy(&header, blob.data(), sizeof(header));
			if (header.magic != ProductBlobHeader::kMagic
				|| header.productVersion != expectedVersion
				|| header.rootSize != sizeof(TRoot)
				|| header.totalSize != blob.size()
				|| sizeof(ProductBlobHeader) + header.rootSize > blob.size())
			{
				return std::nullopt;
			}
			return ProductBlobView{ blob };
		}

		/** root struct(POD)。blob 内を指す(コピーしない)。 */
		template<class TRoot>
		[[nodiscard]] const TRoot& Root() const
		{
			return *reinterpret_cast<const TRoot*>(_blob.data() + sizeof(ProductBlobHeader));
		}

		/** 配列の解決(境界チェック。範囲外は空 Span=データ破損を暴走させない)。 */
		template<class T>
		[[nodiscard]] Span<const T> Resolve(const ProductSpan<T>& span) const
		{
			const uint64_t begin{ span.offset };
			const uint64_t bytes{ static_cast<uint64_t>(span.count) * sizeof(T) };
			if (begin + bytes > _blob.size())
			{
				return {};
			}
			return Span<const T>{ reinterpret_cast<const T*>(_blob.data() + begin), span.count };
		}

		/** 文字列の解決(UTF-8・境界チェック。範囲外は空)。 */
		[[nodiscard]] std::u8string_view Resolve(const ProductStringRef& text) const
		{
			const uint64_t begin{ text.offset };
			if (begin + text.length > _blob.size())
			{
				return {};
			}
			return std::u8string_view{ reinterpret_cast<const char8_t*>(_blob.data() + begin), text.length };
		}

	private:
		explicit ProductBlobView(Span<const std::byte> blob) noexcept : _blob{ blob } {}

		Span<const std::byte> _blob;
	};
}
