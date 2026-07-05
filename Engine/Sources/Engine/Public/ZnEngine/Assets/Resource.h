#pragma once
#include <ZnRhi/RhiFwd.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Containers/Span.h>
#include <concepts>
#include <cstddef>
#include <cstdint>

namespace zen
{
	class GpuUploadManager; // ZnRenderCore/GpuUploadManager.h
	class ResourceManager;
	struct AssetFileHeader;

	/**
	* Serialize(データ復元)に渡す文脈。cooked payload バイト列 + header(bulk 索引/schemaVersion)+ path を持つ。
	* **device 非依存**(GPU に触れない=将来 worker スレッドで decode 可能)。bulk は `ReadAssetBulkChunk(path, header.bulkChunks[i])`
	* で読む。tagged payload の型は `ParseTaggedBinary(payload)` で各 Resource が自分の形式で復号する
	* (Material=ZTBS tagged / Texture・Mesh=独自 BinaryReader 形式。wire は統一しない=生 payload を各自 decode)。
	*/
	struct ResourceLoadContext final
	{
		Span<const std::byte> payload;
		const AssetFileHeader& header;
		const char8_t* path;
	};

	/**
	* PostLoad(GPU 初期化)に渡す文脈。device / バッチアップローダ / 参照 Resource 解決用の
	* ResourceManager を束ねる(いずれも参照のみ・非所有。uploads の所有とライフサイクルは EngineLoop 側)。
	*/
	struct ResourceInitContext final
	{
		rhi::Device& device;
		GpuUploadManager& uploads;
		ResourceManager& resources;
	};

	/**
	* ランタイム資産(runtime object)の多相基底。ロードのライフサイクルを2段に分ける(UE の Serialize/PostLoad 型):
	*   ① Serialize : cooked payload/bulk → 自身の CPU データフィールドを復元(device 非依存)。
	*   ② PostLoad  : 復元済み CPU データから GPU リソース等を初期化(device + 参照解決が要る)。
	*   ③ Destroy   : GPU リソースを破棄(data-only 資産は no-op)。device 破棄より前に呼ぶ。
	*
	* ResourceManager が生成・所有し `unique_ptr<Resource>` で束ねる。汎用 `Load<T>`(assetTypeId→factory)が ①→② を駆動。
	* `TypeId()` は非 RTTI 環境での安全な down-cast 用(ResourceManager が `TypeId()==T::kTypeId` を確かめて static_cast)。
	* 仮想 dispatch は ResourceManager と同じ ZnEngine 内で起きるため DLL 越境の vtable 問題は無い。
	*/
	class Resource
	{
	public:
		virtual ~Resource() = default;

		/** wire 型 ID(.znasset ヘッダ assetTypeId と一致)。安全 cast/factory 照合に使う。 */
		[[nodiscard]] virtual uint32_t TypeId() const noexcept = 0;

		/** cooked payload/bulk から自身の CPU データを復元する(既定 false=未対応)。 */
		virtual bool Serialize(const ResourceLoadContext& ctx)
		{
			(void)ctx;
			return false;
		}

		/** 復元済み CPU データから GPU リソース等を初期化する(既定 no-op = data-only)。 */
		virtual void PostLoad(const ResourceInitContext& ctx)
		{
			(void)ctx;
		}

		/** GPU リソースを破棄する(既定 no-op = data-only)。 */
		virtual void Destroy(rhi::Device& device)
		{
			(void)device;
		}

		[[nodiscard]] const Guid& SourceGuid() const noexcept { return _guid; }
		void SetSourceGuid(const Guid& guid) noexcept { _guid = guid; }

	protected:
		Guid _guid{};
	};

	/** `Resource` 派生かつ wire 型 ID(`kTypeId`)を持つ具象 Resource 型。`Load<T>`/`Add<T>`/`TResourcePtr<T>` の制約。 */
	template<class T>
	concept ResourceType = std::derived_from<T, Resource> && requires
	{
		{ T::kTypeId } -> std::convertible_to<uint32_t>;
	};

	/**
	* Resource への型付きハンドル。**参照 identity(`_id`=対象アセットの Guid)を持ち直列化される**(エディタが詳細
	* パネルで設定/永続化する参照)＋ **解決済みポインタ `_ptr`(runtime のみ・非直列化)** を束ねる。
	* `Load<T>`/`Add<T>` の戻り値。未解決/型不一致は `!ptr`/`IsValid()==false`。
	*
	* `kResourceTypeId`(=`T::kTypeId`)はリフレクションが本型を「T 型アセットへの参照」と分類するための signal
	* (ZnCore の `AddField` がこの静的定数をダックタイプで検出 → `ReflectedKind::ResourceRef`。ZnCore は本型を
	* 直接知らずに済む)。`_id` は**先頭メンバ**(reflection が field.offset で Guid を読めるように)。
	*/
	template<ResourceType T>
	class TResourcePtr final
	{
	public:
		/** リフレクション signal: 参照先アセットの wire 型 ID(schema の resourceTypeId → エディタが型制約に使う)。 */
		static constexpr uint32_t kResourceTypeId{ T::kTypeId };

		TResourcePtr() = default;
		explicit TResourcePtr(const T* ptr) noexcept
			: _id{ ptr != nullptr ? ptr->SourceGuid() : Guid{} }, _ptr{ ptr } {}
		explicit TResourcePtr(const Guid& id) noexcept : _id{ id } {} // 未解決の参照(id のみ・PostLoad で解決)

		/** 参照アセットの identity(直列化される)。 */
		[[nodiscard]] const Guid& AssetId() const noexcept { return _id; }
		void SetAssetId(const Guid& id) noexcept { _id = id; _ptr = nullptr; } // 参照先変更=未解決に戻す

		[[nodiscard]] const T* Get() const noexcept { return _ptr; }
		[[nodiscard]] const T* operator->() const noexcept { return _ptr; }
		[[nodiscard]] const T& operator*() const noexcept { return *_ptr; }
		[[nodiscard]] explicit operator bool() const noexcept { return _ptr != nullptr; }
		[[nodiscard]] bool IsValid() const noexcept { return _ptr != nullptr; }

	private:
		Guid _id{};                // 参照アセットの identity(直列化・エディタ設定)。先頭メンバ=reflection が offset0 で読む。
		const T* _ptr{ nullptr };  // 解決済みポインタ(runtime のみ・非直列化)
	};
}
