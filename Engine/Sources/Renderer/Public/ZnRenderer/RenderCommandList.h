#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Reflection/TypeInfo.h> // HashReflectedName(Feature の型キー)
#include <ZnCore/Strings/String.h>      // StringView(引数に載せられない型の判定)
#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>
#include <span>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace zen
{
	class RenderScene;
	class RenderSystem;

	/**
	* コマンドの名前(テンプレート引数に文字列リテラルを書くための型)。`Push<u8"PointLight.Set">(...)` の形で使う。
	* 名前は診断と統計の鍵(適用側の処理は、名前ではなくメソッドのポインタで決まる)。
	*/
	template<size_t N>
	struct RenderCommandName final
	{
		char8_t chars[N]{};

		constexpr RenderCommandName(const char8_t (&text)[N]) noexcept
		{
			for (size_t i{ 0 }; i < N; ++i)
			{
				chars[i] = text[i];
			}
		}
	};

	namespace render_command_detail
	{
		/** 持ち主の無い参照(呼び出しの間しか生きない物を指しうる型)。コマンドの引数にできない。 */
		template<class T>
		struct IsNonOwningView : std::false_type {};
		template<class T, size_t Extent>
		struct IsNonOwningView<std::span<T, Extent>> : std::true_type {};
		template<class Char, class Traits>
		struct IsNonOwningView<std::basic_string_view<Char, Traits>> : std::true_type {};
		template<>
		struct IsNonOwningView<StringView> : std::true_type {};

		/**
		* コマンドの引数にできる型か: 値で運べる物だけ(ポインタ・持ち主の無い参照は不可)。
		* 積んだ時と適用する時は別の時点(別のスレッドになりうる)なので、積んだ側の物を指す引数は、適用の時には無効かもしれない。
		*/
		template<class T>
		inline constexpr bool kIsCommandArgument{
			!std::is_pointer_v<T> && !std::is_member_pointer_v<T> && !std::is_reference_v<T> && !IsNonOwningView<T>::value
			&& std::is_move_constructible_v<T> };

		/** メソッドの仮引数として受けられる形か: 値・const 参照・右辺値参照(書き戻し用の非 const 参照は不可)。 */
		template<class Param>
		inline constexpr bool kIsCommandParameter{
			!std::is_lvalue_reference_v<Param> || std::is_const_v<std::remove_reference_t<Param>> };

		/** 名前ごとに 1 つの、プロセスの寿命の文字列(テンプレート引数の値を静的な記憶域に置く)。 */
		template<RenderCommandName Name>
		struct NameStorage final
		{
			static constexpr const char8_t* Get() noexcept { return Name.chars; }
		};
	}

	/** コマンドを適用する時に渡す文脈(宛先を引く元)。 */
	struct RenderCommandContext final
	{
		RenderSystem& system;
	};

	/** scene の Feature を型キーで引く(RenderScene::Find<T> と同じ表。未登録は null)。 */
	[[nodiscard]] ZNRENDERER_API void* FindRenderCommandFeature(RenderScene& scene, uint32_t featureKey) noexcept;

	/**
	* **ゲーム側 → 描画側の、保持型の物への変更を運ぶ、順序のある 1 本のコマンド列**
	* (Docs/Design/RenderThread_WorldPartition_FastGeo_Review.md §7-7「最終形」)。
	*
	* - 1 件のコマンド = 「宛先(scene とその Feature)のメソッド 1 つ」+「値の引数」。型を消して、積んだ順に並べて持つ。
	* - 積むのはゲームスレッドだけ(ロックなし)。積む時点はいつでもよい(同期点の中に限らない)。
	* - 適用(Apply)は、積んだ順に、ちょうど 1 回。宛先の scene が破棄済み(世代違い)のコマンドは、適用せずに捨てる。
	*   適用した後 / 捨てた後に、引数のデストラクタを呼ぶ。
	* - 引数は値だけ(ポインタ・Span・StringView は積めない = コンパイルエラー)。大きいデータは move で渡す。
	* - 適用の失敗(無い ID・準備されていない資産など)は、適用側(Feature)がログを出して、その描画物を「無い」ままにする。
	*   ゲーム側へは返さない。
	*
	* 列そのものは move できる(同期点の締めで、積まれた列をフレームパケットへ移して公開する)。
	*/
	class ZNRENDERER_API RenderCommandList final
	{
	public:
		RenderCommandList() noexcept = default;
		~RenderCommandList();
		RenderCommandList(RenderCommandList&& other) noexcept;
		RenderCommandList& operator=(RenderCommandList&& other) noexcept;
		RenderCommandList(const RenderCommandList&) = delete;
		RenderCommandList& operator=(const RenderCommandList&) = delete;

		/**
		* scene の Feature(か RenderScene 自身)のメソッドを呼ぶコマンドを積む。
		* Target = kFeatureName を宣言した Feature(RenderScene に登録済みの物)か、RenderScene。
		* 引数は、メソッドの仮引数の型(参照と const を外した型)へ、積む時に変換して持つ。
		*/
		template<RenderCommandName Name, class Target, class... Params, class... Args>
		void Push(RenderScene& scene, const uint64_t sceneEpoch, void (Target::*method)(Params...), Args&&... args)
		{
			static_assert(sizeof...(Params) == sizeof...(Args), "RenderCommandList::Push: 引数の数がメソッドと合っていない");
			static_assert((render_command_detail::kIsCommandParameter<Params> && ...),
				"RenderCommandList::Push: 非 const の参照を取るメソッドはコマンドにできない(結果は FrameResults で返す)");
			static_assert((render_command_detail::kIsCommandArgument<std::decay_t<Params>> && ...),
				"RenderCommandList::Push: ポインタ / Span / StringView は引数にできない(値か、所有するバッファで渡す)");
			using Entry = TEntry<Target, Params...>;
			static_assert(alignof(Entry) <= kEntryAlignment, "RenderCommandList::Push: 引数の型の整列が大きすぎる");
			void* const memory{ Allocate(sizeof(Entry)) };
			Entry* const entry{ new (memory) Entry{ method, std::forward<Args>(args)... } };
			entry->apply = &Entry::Apply;
			entry->destroy = &Entry::Destroy;
			entry->name = render_command_detail::NameStorage<Name>::Get();
			entry->scene = &scene;
			entry->sceneEpoch = sceneEpoch;
			Commit(*entry, sizeof(Entry));
		}

		/** noexcept のメソッドも同じに積める(メソッドのポインタの型から noexcept を外すだけ)。 */
		template<RenderCommandName Name, class Target, class... Params, class... Args>
		void Push(RenderScene& scene, const uint64_t sceneEpoch, void (Target::*method)(Params...) noexcept, Args&&... args)
		{
			Push<Name>(scene, sceneEpoch, static_cast<void (Target::*)(Params...)>(method), std::forward<Args>(args)...);
		}

		/**
		* 積んだ順に適用して、空にする(描画側の仕事)。宛先の scene が生きていない(破棄済み / 世代違い)コマンドは捨てる。
		* 戻り値 = 適用した件数。
		*/
		size_t Apply(const RenderCommandContext& context);

		/** 適用せずに捨てて、空にする(終了時・破棄する scene 宛ての物)。 */
		void Discard() noexcept;

		[[nodiscard]] bool IsEmpty() const noexcept { return _count == 0; }
		[[nodiscard]] size_t Count() const noexcept { return _count; }

		/** 直近の Apply が、宛先の scene が生きていなくて捨てた件数(テスト・診断用)。 */
		[[nodiscard]] size_t LastDroppedCount() const noexcept { return _lastDropped; }

		/** 積まれているコマンドを、積んだ順にたどる(テスト・診断用)。visit(名前, 宛先の scene)。 */
		template<class Visitor>
		void ForEach(Visitor&& visit) const
		{
			for (const Block& block : _blocks)
			{
				for (size_t offset{ 0 }; offset < block.used;)
				{
					const EntryBase* const entry{ reinterpret_cast<const EntryBase*>(block.data.get() + offset) };
					visit(std::u8string_view{ entry->name }, static_cast<const RenderScene*>(entry->scene));
					offset += entry->size;
				}
			}
		}

		/** その名前のコマンドが積まれている数(テスト用)。 */
		[[nodiscard]] size_t CountNamed(std::u8string_view name) const;

	private:
		static constexpr size_t kEntryAlignment{ 16 };
		static constexpr size_t kBlockBytes{ 64 * 1024 };

		struct EntryBase
		{
			void (*apply)(EntryBase& entry, void* target){ nullptr };
			void (*destroy)(EntryBase& entry) noexcept { nullptr };
			void* (*resolve)(RenderScene& scene) noexcept { nullptr };
			const char8_t* name{ nullptr };
			RenderScene* scene{ nullptr };
			uint64_t sceneEpoch{ 0 };
			uint32_t size{ 0 }; // このコマンドが占めるバイト数(整列済み。次のコマンドまでの距離)
		};

		template<class Target, class... Params>
		struct TEntry final : EntryBase
		{
			using Method = void (Target::*)(Params...);

			template<class... Args>
			explicit TEntry(const Method inMethod, Args&&... inArgs)
				: method{ inMethod }
				, arguments{ std::forward<Args>(inArgs)... }
			{
				resolve = &Resolve;
			}

			static void* Resolve(RenderScene& scene) noexcept
			{
				if constexpr (std::is_same_v<Target, RenderScene>)
				{
					return &scene;
				}
				else
				{
					return FindRenderCommandFeature(scene, HashReflectedName(Target::kFeatureName));
				}
			}

			static void Apply(EntryBase& base, void* const target)
			{
				TEntry& self{ static_cast<TEntry&>(base) };
				std::apply([&self, target](std::decay_t<Params>&... values)
				{
					(static_cast<Target*>(target)->*self.method)(static_cast<Params&&>(values)...);
				}, self.arguments);
			}

			static void Destroy(EntryBase& base) noexcept
			{
				static_cast<TEntry&>(base).~TEntry();
			}

			Method method;
			std::tuple<std::decay_t<Params>...> arguments;
		};

		struct Block final
		{
			std::unique_ptr<std::byte[]> data{};
			size_t capacity{ 0 };
			size_t used{ 0 };
		};

		[[nodiscard]] void* Allocate(size_t bytes);
		void Commit(EntryBase& entry, size_t bytes) noexcept;
		/** 全コマンドのデストラクタを呼んで空にする(先頭のブロックは使い回す)。 */
		void DestroyAll() noexcept;

		std::vector<Block> _blocks{};
		size_t _count{ 0 };
		size_t _lastDropped{ 0 };
	};

	/**
	* 1 つの scene 宛てにコマンドを積む口(結線層の結線が持つ)。列と宛先(scene とその世代)を束ねただけの物。
	* 結線は、Feature を呼ぶ代わりに `commands.Push<u8"名前">(&Feature::Method, 値...)` と書く。
	*/
	class RenderSceneCommands final
	{
	public:
		RenderSceneCommands(RenderCommandList& list, RenderScene& scene, const uint64_t sceneEpoch) noexcept
			: _list{ &list }
			, _scene{ &scene }
			, _sceneEpoch{ sceneEpoch }
		{
		}

		template<RenderCommandName Name, class Target, class... Params, class... Args>
		void Push(void (Target::*method)(Params...), Args&&... args) const
		{
			_list->template Push<Name>(*_scene, _sceneEpoch, method, std::forward<Args>(args)...);
		}

		template<RenderCommandName Name, class Target, class... Params, class... Args>
		void Push(void (Target::*method)(Params...) noexcept, Args&&... args) const
		{
			_list->template Push<Name>(*_scene, _sceneEpoch, static_cast<void (Target::*)(Params...)>(method), std::forward<Args>(args)...);
		}

	private:
		RenderCommandList* _list;
		RenderScene* _scene;
		uint64_t _sceneEpoch;
	};
}
