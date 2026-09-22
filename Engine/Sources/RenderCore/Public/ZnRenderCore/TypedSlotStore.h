#pragma once
#include <ZnRenderCore/RenderCoreApi.h>
#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Misc/StringId.h>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>
#include <unordered_map>
#include <vector>

namespace zen
{
	/**
	* slot の**型指紋**(名前 + サイズ + 整列)。RTTI を使わないので型そのものは持てないが、同じ名前を別サイズの型で
	* 読み書きする取り違えは配置(Add)と実行時(Locate)の両方で捕まえる。名前が同一性の契約 — 別の型に同じ名前を付けてはいけない。
	*/
	struct TypedSlotTypeInfo final
	{
		StringId name{};
		uint32_t size{ 0 };
		uint32_t align{ 0 };

		[[nodiscard]] bool Matches(const TypedSlotTypeInfo& other) const noexcept
		{
			return name == other.name && size == other.size && align == other.align;
		}
	};

	/**
	* **固定 slot 配置**(名前 → arena 内の offset/size/align)。所有者(パイプラインの compile 等)が全ての利用者の宣言から作り、
	* ストアはこれへ bind して arena を 1 回だけ確保する(per-slot の確保は無い)。
	* `tag` は所有者が意味を与える 1 バイト(0 = 未設定。RenderPipeline は成果の生成相に使う)。
	*/
	class ZNRENDERCORE_API TypedSlotLayout
	{
	public:
		struct Slot final
		{
			StringId name{};
			uint32_t offset{ 0 };
			uint32_t size{ 0 };
			uint32_t align{ 0 };
			uint8_t tag{ 0 };
		};

		/** slot を登録する(既存と型指紋が一致すれば no-op)。false = 同名で別指紋(呼び側が検証エラーにする)。 */
		bool Add(const TypedSlotTypeInfo& info);
		/** tag を書く(意味は所有者が決める。規則の検査も所有者)。false = 未登録。 */
		bool SetTag(StringId name, uint8_t tag);
		[[nodiscard]] const Slot* Find(StringId name) const noexcept;
		[[nodiscard]] int32_t IndexOf(StringId name) const noexcept;
		[[nodiscard]] const std::vector<Slot>& Slots() const noexcept { return _slots; }
		[[nodiscard]] size_t ArenaSize() const noexcept { return _arenaSize; }

	private:
		std::vector<Slot> _slots{};
		std::unordered_map<uint32_t, uint32_t> _index{}; // StringId 値 → slot
		size_t _arenaSize{ 0 };
	};

	/**
	* **型付き slot ストア**(Unity SRP の ContextContainer / UE RDG の Blackboard の「器」に相当)。
	* 値は「タグ型」で識別する: `struct XxxTag { static constexpr const char8_t* kName; using Type = ...; }`。
	*  - `Write<Tag>(value)` : 生成/差し替え(最新値だけを持つ)
	*  - `Read<Tag>()`       : 必須読み(不在は check 失敗)
	*  - `TryRead<Tag>()`    : 任意読み(不在 = null)
	*  - `TryMutable<Tag>()` : 既存値の部分更新(不在 = null)
	* 値は trivially copyable(ハンドル束/POD)に限り、bind した配置の固定 slot(16 バイト整列済み arena)に置く。
	* **誰が読み書きしてよいか**は知らない(検査は所有者側のラッパー = Renderer の RenderPipelineBlackboard が
	* 宣言と突き合わせて足す)。この層は「配置 + 型指紋 + 存在」だけを保証する。
	*/
	class ZNRENDERCORE_API TypedSlotStore final
	{
	public:
		TypedSlotStore();
		~TypedSlotStore();
		TypedSlotStore(const TypedSlotStore&) = delete;
		TypedSlotStore& operator=(const TypedSlotStore&) = delete;

		/** 配置へ bind する(arena を確保。足りていれば再確保しない)。全 slot は「未生成」になる。 */
		void Bind(const TypedSlotLayout& layout);
		/** 全 slot を「未生成」に戻す(arena は保持)。 */
		void Clear() noexcept;
		[[nodiscard]] const TypedSlotLayout* Layout() const noexcept { return _layout; }

		/** 名前で存在確認(型は見ない)。 */
		[[nodiscard]] bool Has(StringId name) const noexcept;

		template<class Tag>
		[[nodiscard]] bool Has() const noexcept
		{
			return Has(Key<Tag>());
		}

		template<class Tag>
		[[nodiscard]] const typename Tag::Type& Read() const
		{
			const std::byte* bytes{ Locate(Key<Tag>(), TypeInfo<Tag>(), /*requirePresent=*/true) };
			ZEN_CHECK(bytes != nullptr); // 未生成 / 配置に無い
			return *reinterpret_cast<const typename Tag::Type*>(bytes);
		}

		template<class Tag>
		[[nodiscard]] const typename Tag::Type* TryRead() const noexcept
		{
			return reinterpret_cast<const typename Tag::Type*>(Locate(Key<Tag>(), TypeInfo<Tag>(), /*requirePresent=*/true));
		}

		template<class Tag>
		[[nodiscard]] typename Tag::Type* TryMutable() noexcept
		{
			return reinterpret_cast<typename Tag::Type*>(LocateMutable(Key<Tag>(), TypeInfo<Tag>(), /*requirePresent=*/true));
		}

		template<class Tag>
		typename Tag::Type& Write(const typename Tag::Type& value)
		{
			static_assert(std::is_trivially_copyable_v<typename Tag::Type>, "slot の値はハンドル束(POD)のみ");
			std::byte* bytes{ LocateMutable(Key<Tag>(), TypeInfo<Tag>(), /*requirePresent=*/false) };
			std::memcpy(bytes, &value, sizeof(value));
			return *reinterpret_cast<typename Tag::Type*>(bytes);
		}

		/** タグの StringId(内部化は型ごとに 1 回)。 */
		template<class Tag>
		[[nodiscard]] static StringId Key() noexcept
		{
			static const StringId key{ Tag::kName };
			return key;
		}

		/** タグの型指紋(名前 + サイズ + 整列)。 */
		template<class Tag>
		[[nodiscard]] static TypedSlotTypeInfo TypeInfo() noexcept
		{
			static_assert(alignof(typename Tag::Type) <= 16, "slot の整列は 16 バイトまで(arena の整列単位)");
			return TypedSlotTypeInfo{ Key<Tag>(), static_cast<uint32_t>(sizeof(typename Tag::Type)),
				static_cast<uint32_t>(alignof(typename Tag::Type)) };
		}

		//--- 低レベル(検査付きラッパーが使う。型指紋は check、存在は戻り値)---

		/** 読み: null = 不在(requirePresent)or 配置に無い。型指紋の不一致は check 失敗。 */
		[[nodiscard]] const std::byte* Locate(StringId key, const TypedSlotTypeInfo& info, bool requirePresent) const noexcept;
		/**
		* 書き: 該当 slot を「生成済み」にして返す。requirePresent(部分更新)で不在なら null。
		* 配置に無い名前への書き込み(!requirePresent)は捨て先(scratch)を返す = 呼び手が違反として数える。
		*/
		[[nodiscard]] std::byte* LocateMutable(StringId key, const TypedSlotTypeInfo& info, bool requirePresent) noexcept;

	private:
		static constexpr size_t kScratchBytes{ 256 }; // 配置に無い slot への Write の捨て先の大きさ

		const TypedSlotLayout* _layout{ nullptr };
		std::vector<std::byte> _storage{};  // arena(整列のため余分に確保)
		std::byte* _base{ nullptr };        // 16 バイト整列済みの arena 先頭
		std::vector<uint8_t> _present{};    // slot ごとの生成済みフラグ
	};
}
