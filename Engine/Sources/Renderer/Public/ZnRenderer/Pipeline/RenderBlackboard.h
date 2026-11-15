#pragma once
#include <ZnRenderer/RendererApi.h>
#include <cstddef>
#include <cstdint>
#include <new>
#include <type_traits>
#include <utility>

namespace zen
{
	class RenderGraph;

	/** Blackboard に置く型の名前(ZEN_RENDER_BLACKBOARD_TYPE が特殊化する。未登録の型は Create / Get がコンパイルできない)。 */
	template<class T>
	struct RenderBlackboardTypeName;

	/**
	* **1 view の描画 1 回ぶんの共通の値の置き場**(RenderFrame が持つ。寿命 = RenderPipeline::Render 1 回)。
	* 値は**型で引く**: 作る段が `Create<T>()`、読む段が `Get<T>()`(無ければ check 失敗 = 並びの誤り)か `TryGet<T>()`(無い = その段は走っていない)。
	* 誰が作るかは RenderPipeline::Render の呼び出し順がそのまま表す。宣言・登録・検証の仕組みは持たない(置き場だけ)。
	* 作ってすぐ隣が使う値はここへ置かず、Render 内の引数と戻り値で渡す。
	*
	* 置ける型は ZEN_RENDER_BLACKBOARD_TYPE で登録したもの(名前のハッシュがキー。RTTI を使わず、DLL をまたいでも同じ値)。
	* メモリはグラフのフレームアロケータから取る(デストラクタは呼ばれない = trivially destructible のみ)。
	*/
	class ZNRENDERER_API RenderBlackboard final
	{
	public:
		explicit RenderBlackboard(RenderGraph& graph) noexcept
			: _graph{ graph }
		{
		}

		RenderBlackboard(const RenderBlackboard&) = delete;
		RenderBlackboard& operator=(const RenderBlackboard&) = delete;

		/** 値を作る(1 回の描画で型ごとに 1 回。2 回目は check 失敗)。引数なし = 既定値(「まだ無い / その機能は Off」)。 */
		template<class T, class... Args>
		T& Create(Args&&... args)
		{
			static_assert(std::is_trivially_destructible_v<T>, "Blackboard の値は trivially destructible のみ(デストラクタを呼ばない)");
			static_assert(alignof(T) <= kMaxAlign, "Blackboard の値の整列は 16 バイトまで");
			void* const memory{ Emplace(Key<T>(), RenderBlackboardTypeName<T>::kName, sizeof(T)) };
			return *new (memory) T{ std::forward<Args>(args)... };
		}

		/** 必須の読み書き。無ければ check 失敗(作る段より前に読んでいる)。 */
		template<class T>
		[[nodiscard]] T& Get()
		{
			return *static_cast<T*>(Require(Key<T>(), RenderBlackboardTypeName<T>::kName, sizeof(T)));
		}

		template<class T>
		[[nodiscard]] const T& Get() const
		{
			return *static_cast<const T*>(Require(Key<T>(), RenderBlackboardTypeName<T>::kName, sizeof(T)));
		}

		/** 任意の読み書き。null = 作る段が走っていない(別の分岐 等)。 */
		template<class T>
		[[nodiscard]] T* TryGet() noexcept
		{
			return static_cast<T*>(Find(Key<T>(), sizeof(T)));
		}

		template<class T>
		[[nodiscard]] const T* TryGet() const noexcept
		{
			return static_cast<const T*>(Find(Key<T>(), sizeof(T)));
		}

		/** 型のキー(登録名の FNV-1a 64)。 */
		template<class T>
		[[nodiscard]] static constexpr uint64_t Key() noexcept
		{
			uint64_t hash{ 14695981039346656037ull };
			for (const char8_t* p{ RenderBlackboardTypeName<T>::kName }; *p != u8'\0'; ++p)
			{
				hash = (hash ^ static_cast<uint8_t>(*p)) * 1099511628211ull;
			}
			return hash;
		}

	private:
		struct Entry final
		{
			uint64_t key{ 0 };
			void* value{ nullptr };
			uint32_t size{ 0 };
		};
		static constexpr uint32_t kMaxEntries{ 32 };
		static constexpr size_t kMaxAlign{ 16 }; // SIMD の行列 / ベクトルを持つ型まで

		[[nodiscard]] void* Emplace(uint64_t key, const char8_t* name, size_t size);
		[[nodiscard]] void* Require(uint64_t key, const char8_t* name, size_t size) const;
		[[nodiscard]] void* Find(uint64_t key, size_t size) const noexcept;

		RenderGraph& _graph;
		Entry _entries[kMaxEntries]{};
		uint32_t _count{ 0 };
	};
}

#define ZEN_RENDER_BLACKBOARD_U8_INNER(text) u8##text
#define ZEN_RENDER_BLACKBOARD_U8(text) ZEN_RENDER_BLACKBOARD_U8_INNER(text)

/** 型を Blackboard に置けるようにする(namespace zen の中、型の定義の直後に書く。名前 = 型名なので重ならない)。 */
#define ZEN_RENDER_BLACKBOARD_TYPE(Type) \
	template<> struct RenderBlackboardTypeName<Type> final { static constexpr const char8_t* kName{ ZEN_RENDER_BLACKBOARD_U8(#Type) }; }
