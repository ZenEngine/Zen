#pragma once

#include <ZnUiCore/Widgets/UiWidget.h>

#include <memory>

namespace zen::ui
{
	/**
	* 利用者が設定する中身を 0〜1 個持つウィジェットの基底(ボタン等)。
	*
	* ここが持つのは**中身の所有の契約だけ**: 保持・親子のつなぎ・データとしての子の列挙・上限 1。
	* 配置(揃え・余白・スクロール)も寿命の扱い(条件付きマウント等)も持たない = 公開プロパティも Slot 項目も
	* 増やさない。配置は各派生が自分で決める(UiButton は UiAlignedContent の共通処理を使う)。
	* MeasureContent / ArrangeContent を派生が実装しない場合、中身は配置されない(大きさ 0)。
	*
	* 中身の設定は構築時に一度だけ(このフレームワークの構造変更の制約。動的な差し替えは UiShow / UiForEach の経路)。
	* 誤用(二度目・マウント後)は開発時の assert。マークアップの子が多すぎる等の外部データの不正は
	* UiLayoutSerializer が入力検証としてエラーを返す(assert に頼らない)。
	*/
	ZNCLASS()
	class ZNUICORE_API UiContentWidget : public UiWidget
	{
		ZEN_REFLECT_BODY()
	public:
		UiContentWidget();
		~UiContentWidget() override;

		/**
		* 中身を設定する。**構築時(マウント前)に一度だけ**。nullptr は「未設定のまま」の意味で、設定済みの中身を
		* 消す操作ではない。設定済みへの二度目・マウント後の呼び出しは誤用(assert)。
		*/
		void SetContent(std::unique_ptr<UiWidget> content);

		/** 中身(未設定なら nullptr)。 */
		[[nodiscard]] UiWidget* GetContent() const noexcept { return _content.get(); }

		[[nodiscard]] bool AcceptsChildren() const noexcept final;
		void AddChildFromData(std::unique_ptr<UiWidget> child) final;
		[[nodiscard]] uint32_t GetMaxDataChildren() const noexcept final;
		[[nodiscard]] UiChildList GetDataChildren() const noexcept final;

		/**
		* 既定は中身だけ。内部部品を持つ派生は上書きし、部品を別メンバで所有したまま
		* `UiContentWidget::GetChildren().Then(UiChildList::Of(_part))` のようにつなぐ(UiScrollBox)。
		* データの子(GetDataChildren)は常に中身だけ。
		*/
		[[nodiscard]] UiChildList GetChildren() const noexcept override;

	private:
		std::unique_ptr<UiWidget> _content;
	};

	/**
	* 中身 1 つを「中身の margin + 左右 / 上下の揃え」(UiLayoutParams の margin / horizontalAlignment /
	* verticalAlignment)で置く共通処理。UiButton が使う。揃え = Start / Center / End は中身の望むサイズ、
	* Stretch は領域いっぱい。margin は中身の外側余白(ボタン自身の padding ではない)。
	*/
	namespace UiAlignedContent
	{
		[[nodiscard]] ZNUICORE_API Vector2f Measure(UiWidget* content, const UiConstraints& constraints);
		ZNUICORE_API void Arrange(UiWidget* content, const UiRect& finalRect);

		/** これを使う型が申告する Slot 項目。 */
		inline constexpr UiSlotFields kSlotFields{
			UiSlotFields::Margin | UiSlotFields::HorizontalAlignment | UiSlotFields::VerticalAlignment };
	}
}
