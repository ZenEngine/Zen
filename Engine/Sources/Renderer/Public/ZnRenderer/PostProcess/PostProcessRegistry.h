#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnCore/Containers/Array.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Reflection/TypeInfo.h>
#include <array>
#include <atomic>
#include <concepts>
#include <cstdint>
#include <type_traits>

/**
* ポストプロセス Effect の登録簿(Docs/Design/PostProcessRegistry.md §4)。
*
* 持つのは「Params の型」と「その合成関数」だけ。名前・ID・size/align・構築/破棄・フィールド列は TypeInfo が持つので二重に持たない。
* 組み込み(Exposure / DepthOfField / MotionBlur / Bloom / LocalExposure)は**登録簿を最初に使った時点で**入っている
* (Get() の初回 = 静的局所の構築。RenderSystem の生成や呼び出し順に依存しない)。プラグインは StartupModule で Register<T>() 1 行。
* 解除・世代は持たない(native モジュールを実行中に外す経路が無い)。Snapshot の作成より後の登録は受け付けて警告する
* (作成済みの Snapshot は Reset するまでその型を持たない。slot は追加だけなので既存の slot は壊れない)。
*/
namespace zen
{
	/**
	* Volume で混ぜられる設定型の形(PostProcessParamsCommon.h)。継承ではなく形で縛る:
	* 反射済み(TypeInfo)/ 既定構築可(T{} = 登録既定値)/ BlendOverridden(dst, src, alpha)/ IsActive()。
	*/
	template<typename T>
	concept PostProcessParams = ReflectedStruct<T> && std::is_default_constructible_v<T> && std::is_copy_assignable_v<T>
		&& requires(T& dst, const T& src, float alpha) { T::BlendOverridden(dst, src, alpha); }
		&& requires(const T& params) { { params.IsActive() } -> std::convertible_to<bool>; };

	struct PostProcessEffectDesc final
	{
		const TypeInfo* type{ nullptr };
		void (*blend)(void* dst, const void* src, float alpha){ nullptr }; // → T::BlendOverridden
		void (*copy)(void* dst, const void* src){ nullptr };               // → *dst = *src(Override フラグごと写す。PostProcessSnapshot::CopyFrom)
		uint32_t offset{ 0 };                                              // PostProcessSnapshot のバッファ内の位置(Register 時に採番)
	};

	class ZNRENDERER_API PostProcessRegistry final
	{
	public:
		[[nodiscard]] static PostProcessRegistry& Get() noexcept;

		PostProcessRegistry(const PostProcessRegistry&) = delete;
		PostProcessRegistry& operator=(const PostProcessRegistry&) = delete;

		/** 登録(同型の再登録は no-op)。 */
		template<PostProcessParams T>
		void Register()
		{
			Add(PostProcessEffectDesc{
				.type = &T::StaticTypeInfo(),
				.blend = [](void* dst, const void* src, const float alpha)
				{
					T::BlendOverridden(*static_cast<T*>(dst), *static_cast<const T*>(src), alpha);
				},
				.copy = [](void* dst, const void* src)
				{
					*static_cast<T*>(dst) = *static_cast<const T*>(src);
				},
			});
		}

		/** 登録順(= slot 順)。 */
		[[nodiscard]] Span<const PostProcessEffectDesc> Effects() const noexcept
		{
			// 要素は書き終えてから数を公開する(release)= 読み手は書きかけの要素を見ない。配列は固定長で動かない。
			return Span<const PostProcessEffectDesc>{ _effects.data(), _count.load(std::memory_order_acquire) };
		}
		/** Params 型 → slot。未登録 = -1。 */
		[[nodiscard]] int32_t SlotOf(const TypeInfo& type) const noexcept;
		template<PostProcessParams T>
		[[nodiscard]] int32_t SlotOf() const noexcept { return SlotOf(T::StaticTypeInfo()); }
		/** 全 Params を並べたバッファの大きさ(16 バイト整列)。 */
		[[nodiscard]] uint32_t TotalBytes() const noexcept { return _totalBytes.load(std::memory_order_acquire); }

		/** 登録できる型の上限(固定長 = 後からの登録で配列が動かない = 別スレッドの読み手と競合しない)。 */
		static constexpr uint32_t kMaxEffects{ 64 };

		/** Snapshot が組まれた = 以後の登録は警告(作成済みの Snapshot はその型を持たない)。PostProcessSnapshot が呼ぶ。 */
		void MarkInUse() noexcept { _inUse = true; }
		/** 全登録を外す(テスト専用。組み込みも外れる = 戻すときは RegisterDefaultPostProcessEffects。既存の Snapshot は使えなくなる)。 */
		void ResetForTests();

	private:
		PostProcessRegistry(); // 組み込みを登録する
		void Add(PostProcessEffectDesc desc);

		// 後からの登録(プラグイン)が、別スレッドで Snapshot を読んでいる最中に来ても安全なように、固定長の配列 + 公開数。
		// 書き手(登録)は 1 スレッド(モジュールの起動)を前提にする。
		std::array<PostProcessEffectDesc, kMaxEffects> _effects{};
		std::atomic<uint32_t> _count{ 0 };
		std::atomic<uint32_t> _totalBytes{ 0 };
		bool _inUse{ false };
	};

	/**
	* 組み込みを登録する。冪等。登録簿の構築時に自動で呼ばれるので、通常は呼ばなくてよい
	* (ResetForTests で空にした登録簿を元へ戻すテスト用)。
	*/
	ZNRENDERER_API void RegisterDefaultPostProcessEffects();
}
