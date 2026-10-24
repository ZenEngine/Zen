#pragma once

#include <ZnUiCore/Widgets/UiPanel.h>

namespace zen::ui
{
	/** グリッドの行/列の長さ指定。 */
	ZNENUM()
	enum class UiGridUnit : uint8_t
	{
		Auto,	// 内容の望むサイズ
		Pixel,	// 固定(論理px)
		Star,	// 余りを比率で分配(value=重み)
	};

	ZNSTRUCT()
	struct UiGridLength final
	{
		ZEN_REFLECT_BODY_VALUE()

		ZNPROPERTY()
		UiGridUnit unit{ UiGridUnit::Auto };
		ZNPROPERTY()
		float value{ 1.0f };

		[[nodiscard]] static constexpr UiGridLength Auto() noexcept { return UiGridLength{ UiGridUnit::Auto, 0.0f }; }
		[[nodiscard]] static constexpr UiGridLength Pixel(const float pixels) noexcept { return UiGridLength{ UiGridUnit::Pixel, pixels }; }
		[[nodiscard]] static constexpr UiGridLength Star(const float weight = 1.0f) noexcept { return UiGridLength{ UiGridUnit::Star, weight }; }
	};

	/**
	* グリッド(行列定義 Auto/Pixel/Star + 子のセル指定 UiLayoutParams::grid*)。
	*
	* 計測: Pixel は固定、Auto はスパン 1 の子の望むサイズの最大、Star は残りを重みで分配
	* (制約が無制限の軸では Star も Auto 扱い)。スパン >1 の子は既に決まった列幅に収まる前提で
	* Star 列だけを伸ばす簡易版。行列が未定義なら 1 行 1 列(Star)。子が定義数を超えるセルを指すときは
	* 最後の定義を繰り返す(Rows({ Auto }) だけ書けば全行 Auto になる)。
	* 子の横位置はセル内で crossAlignment(Start/Center/End/Stretch)に従う。縦はセル高いっぱい。
	*/
	ZNCLASS()
	class ZNUICORE_API UiGrid final : public UiPanel
	{
		ZEN_REFLECT_BODY()
	public:
		void SetRows(Span<const UiGridLength> rows);
		void SetColumns(Span<const UiGridLength> columns);
		void AddRow(const UiGridLength& row);
		void AddColumn(const UiGridLength& column);
		void SetSpacing(Vector2f spacing);
		[[nodiscard]] std::size_t RowCount() const noexcept { return _rows.Num() > 0 ? _rows.Num() : 1; }
		[[nodiscard]] std::size_t ColumnCount() const noexcept { return _columns.Num() > 0 ? _columns.Num() : 1; }

		[[nodiscard]] UiSlotFields GetChildSlotFields() const noexcept override
		{
			return UiSlotFields::Margin | UiSlotFields::GridCell | UiSlotFields::CrossAlignment;
		}

	protected:
		[[nodiscard]] Vector2f MeasureContent(const UiConstraints& constraints) override;
		void ArrangeContent(const UiRect& finalRect) override;

	private:
		/** 1 軸ぶんのトラック解決(計測と配置で共用)。out は各トラックの長さ。 */
		void ResolveTracks(int32_t axis, float available, bool bounded, TArray<float>& out) const;
		[[nodiscard]] UiGridLength TrackDef(int32_t axis, std::size_t index) const noexcept;
		/** 実効トラック数 = 定義数と、子が参照する最大セル(index+span)の大きい方(未定義分は最後の定義を繰り返す)。 */
		[[nodiscard]] std::size_t TrackCount(int32_t axis) const noexcept;

		ZNPROPERTY()
		TArray<UiGridLength> _rows;
		ZNPROPERTY()
		TArray<UiGridLength> _columns;
		ZNPROPERTY()
		Vector2f _spacing{};
		TArray<float> _columnSizes;
		TArray<float> _rowSizes;
	};

	/**
	* ドックパネル(子を追加順に Left/Top/Right/Bottom へ張り付け、最後の子は残り全部)。
	*/
	ZNCLASS()
	class ZNUICORE_API UiDockPanel final : public UiPanel
	{
		ZEN_REFLECT_BODY()
	public:
		void SetLastChildFill(bool fill);

		[[nodiscard]] UiSlotFields GetChildSlotFields() const noexcept override
		{
			return UiSlotFields::Margin | UiSlotFields::Dock;
		}

	protected:
		[[nodiscard]] Vector2f MeasureContent(const UiConstraints& constraints) override;
		void ArrangeContent(const UiRect& finalRect) override;

	private:
		ZNPROPERTY()
		bool _lastChildFill{ true };
	};

	/**
	* 折り返しパネル(主軸方向に並べ、収まらなければ次の行/列へ)。
	*/
	ZNCLASS()
	class ZNUICORE_API UiWrapPanel final : public UiPanel
	{
		ZEN_REFLECT_BODY()
	public:
		void SetDirection(UiStackDirection direction);
		void SetSpacing(Vector2f spacing);

		[[nodiscard]] UiSlotFields GetChildSlotFields() const noexcept override { return UiSlotFields::Margin; }

	protected:
		[[nodiscard]] Vector2f MeasureContent(const UiConstraints& constraints) override;
		void ArrangeContent(const UiRect& finalRect) override;

	private:
		/** 行分割の共通処理。arrange=true なら配置も行う。戻り値=全体サイズ。 */
		Vector2f Flow(const UiRect& area, bool bounded, bool arrange);

		ZNPROPERTY()
		UiStackDirection _direction{ UiStackDirection::Horizontal };
		ZNPROPERTY()
		Vector2f _spacing{};
	};
}
