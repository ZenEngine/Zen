#pragma once

#include <ZnCore/Containers/Array.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Strings/String.h>
#include <ZnUiCore/Signals/UiLifetimeScope.h>
#include <ZnUiCore/Widgets/UiScreen.h>

#include <cstdint>
#include <initializer_list>
#include <memory>

namespace zen::ui
{
	/**
	* 名前付きレイヤーごとの画面スタック(UiFramework.md §2)。ゲームUIレイヤー(UiRoot::kGameLayer)の**唯一の中身**で、
	* 画面の出し入れはここの Push / Pop だけが行う(スタックを迂回して画面を出す経路を作らない)。
	*
	* - レイヤーは奥 → 手前の順(既定: Game / GameMenu / Menu / Modal)。各レイヤーは後入れ先出し。
	* - 各レイヤーで表示されるのは一番上の画面だけ(下は状態を保ったまま Collapsed)。
	* - アクティブ判定: 手前のレイヤーから見て、一番上の画面はアクティブ。ただし inputMode = Menu の画面より奥の
	*   レイヤーは非アクティブ(表示は残るが入力もフォーカスも受けない)。
	* - フォーカス: アクティブで takesFocus な最も手前の画面が「フォーカス画面」。ナビゲーションはその中に限られ、
	*   フォーカス画面が変わったら restoreFocus(前回位置)→ desiredFocus(semanticName)→ 最初の focusable の順で入れる。
	*   非アクティブになった画面は、そのときのフォーカスを覚えておく。
	*/
	class ZNUICORE_API UiScreenStack final : public UiWidget
	{
	public:
		/** 既定のレイヤー名(奥 → 手前)。 */
		static constexpr const char8_t* kGameLayerName{ u8"Game" };
		static constexpr const char8_t* kGameMenuLayerName{ u8"GameMenu" };
		static constexpr const char8_t* kMenuLayerName{ u8"Menu" };
		static constexpr const char8_t* kModalLayerName{ u8"Modal" };

		UiScreenStack();
		/** レイヤー名を奥 → 手前の順で与える(重複不可)。 */
		explicit UiScreenStack(std::initializer_list<StringView> layerNames);
		~UiScreenStack() override;

		/** layer の一番上へ積む(下の画面は非表示・非アクティブになる)。未知のレイヤーなら nullptr。 */
		UiScreen* Push(StringView layer, std::unique_ptr<UiScreen> screen);

		/** screen を外して破棄する(どのレイヤーのどの位置でもよい)。下の画面が復帰し、フォーカスも戻る。 */
		bool Remove(UiScreen& screen);

		/** layer の一番上を外して破棄する。空なら false。 */
		bool Pop(StringView layer);

		/** layer の画面を全部外す。 */
		void Clear(StringView layer);

		[[nodiscard]] UiScreen* GetTop(StringView layer) const noexcept;
		[[nodiscard]] std::size_t GetCount(StringView layer) const noexcept;

		/** ナビゲーション/フォーカスの範囲になる画面(アクティブで takesFocus な最も手前。無ければ nullptr)。 */
		[[nodiscard]] UiScreen* GetFocusScreen() const noexcept;

		/** 最も手前のアクティブな画面の入力モード(画面が無ければ Game)。F2 で入力の振り分けに使う。 */
		[[nodiscard]] UiInputMode GetEffectiveInputMode() const noexcept;

		[[nodiscard]] UiChildList GetChildren() const noexcept override
		{
			return Span<const std::unique_ptr<UiWidget>>{ _children.GetData(), _children.Num() };
		}

		/** ナビゲーションはフォーカス画面の中だけ(無ければナビ対象なし)。 */
		[[nodiscard]] UiWidget* GetNavigationScope() noexcept override;

	protected:
		[[nodiscard]] Vector2f MeasureContent(const UiConstraints& constraints) override;
		void ArrangeContent(const UiRect& finalRect) override;
		void MountChildren(UiRoot& root, UiMountScope& scope) override;
		void UnmountChildren() override;

	private:
		struct Layer final
		{
			String name;
			TArray<std::unique_ptr<UiMountScope>> scopes;	// 画面ごとのマウント境界(_children の該当範囲と同順)
		};

		[[nodiscard]] int32_t FindLayer(StringView name) const noexcept;
		/** layer の画面が _children のどこから始まるか。 */
		[[nodiscard]] std::size_t LayerBegin(int32_t layer) const noexcept;
		[[nodiscard]] std::size_t LayerEnd(int32_t layer) const noexcept { return LayerBegin(layer) + _counts[static_cast<std::size_t>(layer)]; }
		void RemoveAt(int32_t layer, std::size_t index);
		/** 可視性・アクティブ・フォーカスを今のスタックから決め直す。 */
		void UpdateActivation();

		TArray<Layer> _layers;
		TArray<std::size_t> _counts;						// レイヤーごとの画面数
		TArray<std::unique_ptr<UiWidget>> _children;		// 全画面(レイヤー順・各レイヤー内は下 → 上)
		UiScreen* _focusScreen{ nullptr };
	};
}
