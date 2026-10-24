#pragma once

#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Containers/SlotMap.h>
#include <ZnCore/Containers/Span.h>
#include <ZnUiCore/Animation/UiEasing.h>
#include <ZnUiCore/Paint/UiVertexColor.h>
#include <ZnUiCore/UiCoreApi.h>

#include <cstdint>

namespace zen::ui
{
	class UiAnimationClock;
	struct UiTweenTrack;
	using UiAnimationHandle = dod::slot_map_key64<UiTweenTrack>;

	/** アニメ可能なプロパティの識別子。遷移宣言(UiTransitionSpec)と結合する。
	* 静的な名前登録(マークアップ/エディタ用)は後続フェーズ。MVPは各ウィジェットが定数を公開する。 */
	using UiPropertyId = uint16_t;

	/**
	* アニメ可能な値スロット(float 1〜4成分。float/Vector2f/LinearColor を包摂)。
	*
	* - 「ベース値(遷移完了後の目標)+稼働トラックの現在値」を持つ。宣言層/binding は目標を書き、
	*   時間は UiAnimationClock(保持層)が所有する。
	* - ウィジェットのメンバとして置く(クロックがアドレスを保持するため **非ムーブ**)。
	*   破棄で稼働トラックを自動停止する。
	*/
	class ZNUICORE_API UiAnimatedValue final
	{
	public:
		explicit UiAnimatedValue(const uint32_t componentCount) noexcept
			: _count{ static_cast<uint8_t>(componentCount) }
		{
			ZEN_ASSERT(componentCount >= 1 && componentCount <= 4);
		}

		~UiAnimatedValue();

		UiAnimatedValue(const UiAnimatedValue&) = delete;
		UiAnimatedValue& operator=(const UiAnimatedValue&) = delete;

		/** 現在有効な値(稼働中はブレンド値、なければベース値)。 */
		[[nodiscard]] Span<const float> Effective() const noexcept
		{
			return Span<const float>{ _animating ? _animated : _base, _count };
		}

		/** 目標値(遷移完了後の値)。同値判定はこちらと比較する。 */
		[[nodiscard]] Span<const float> Target() const noexcept
		{
			return Span<const float>{ _base, _count };
		}

		[[nodiscard]] bool IsAnimating() const noexcept { return _animating; }
		[[nodiscard]] uint32_t ComponentCount() const noexcept { return _count; }

		/** 稼働トラックを止めて即時に値を反映する。 */
		void SetImmediate(Span<const float> value);

		//--- 型付きの便宜アクセサ

		[[nodiscard]] float AsFloat() const noexcept { return Effective()[0]; }
		[[nodiscard]] float TargetFloat() const noexcept { return _base[0]; }
		void SetImmediate(const float value) { SetImmediate(Span<const float>{ &value, 1 }); }

		[[nodiscard]] LinearColor AsColor() const noexcept
		{
			const Span<const float> value{ Effective() };
			return LinearColor{ value[0], value[1], value[2], value[3] };
		}
		[[nodiscard]] LinearColor TargetColor() const noexcept
		{
			return LinearColor{ _base[0], _base[1], _base[2], _base[3] };
		}
		void SetImmediate(const LinearColor& color)
		{
			const float value[4]{ color.GetR(), color.GetG(), color.GetB(), color.GetA() };
			SetImmediate(Span<const float>{ value, 4 });
		}

	private:
		friend class UiAnimationClock;

		float _base[4]{};
		float _animated[4]{};
		UiAnimationClock* _clock{ nullptr };
		UiAnimationHandle _handle{};
		uint8_t _count{ 1 };
		bool _animating{ false };
	};

	/** property の変更に適用する遷移の宣言(ウィジェットが小配列で保持)。 */
	struct UiTransitionSpec final
	{
		UiPropertyId property{ 0 };
		float duration{ 0.0f };
		UiEasing easing{ UiEasing::Linear };
	};
}
