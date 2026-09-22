#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnCore/Containers/Array.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Reflection/TypeInfo.h>
#include <concepts>
#include <cstdint>
#include <type_traits>

/**
* ポストプロセス Effect の登録簿(Docs/Design/PostProcessRegistry.md §4)。
*
* 持つのは「Params の型」と「その合成関数」だけ。名前・ID・size/align・構築/破棄・フィールド列は TypeInfo が持つので二重に持たない。
* 登録は起動時に明示(組み込みは RegisterDefaultPostProcessEffects、プラグインは StartupModule で Register<T>() 1 行)。
* 解除・世代は持たない(native モジュールを実行中に外す経路が無い)。描画が始まった後の登録はエラーログ(登録忘れの検出)。
*/
namespace zen
{
	/**
	* Volume で混ぜられる設定型の形(PostProcessParamsCommon.h)。継承ではなく形で縛る:
	* 反射済み(TypeInfo)/ 既定構築可(T{} = 登録既定値)/ BlendOverridden(dst, src, alpha)/ IsActive()。
	*/
	template<typename T>
	concept PostProcessParams = ReflectedStruct<T> && std::is_default_constructible_v<T>
		&& requires(T& dst, const T& src, float alpha) { T::BlendOverridden(dst, src, alpha); }
		&& requires(const T& params) { { params.IsActive() } -> std::convertible_to<bool>; };

	struct PostProcessEffectDesc final
	{
		const TypeInfo* type{ nullptr };
		void (*blend)(void* dst, const void* src, float alpha){ nullptr }; // → T::BlendOverridden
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
			});
		}

		/** 登録順(= slot 順)。 */
		[[nodiscard]] Span<const PostProcessEffectDesc> Effects() const noexcept { return Span<const PostProcessEffectDesc>{ _effects.GetData(), _effects.Num() }; }
		/** Params 型 → slot。未登録 = -1。 */
		[[nodiscard]] int32_t SlotOf(const TypeInfo& type) const noexcept;
		template<PostProcessParams T>
		[[nodiscard]] int32_t SlotOf() const noexcept { return SlotOf(T::StaticTypeInfo()); }
		/** 全 Params を並べたバッファの大きさ(16 バイト整列)。 */
		[[nodiscard]] uint32_t TotalBytes() const noexcept { return _totalBytes; }

		/** 描画が始まった(Snapshot が組まれた)= 以後の登録はエラー。PostProcessSnapshot が呼ぶ。 */
		void MarkInUse() noexcept { _inUse = true; }
		/** 全登録を外す(テスト専用。既存の Snapshot は使えなくなる)。 */
		void ResetForTests();

	private:
		PostProcessRegistry() = default;
		void Add(PostProcessEffectDesc desc);

		TArray<PostProcessEffectDesc> _effects{};
		uint32_t _totalBytes{ 0 };
		bool _inUse{ false };
	};

	/** 組み込み(Bloom / AutoExposure / Tonemap / Exposure / DepthOfField / MotionBlur)を登録する。冪等。 */
	ZNRENDERER_API void RegisterDefaultPostProcessEffects();
}
