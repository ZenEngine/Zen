#pragma once

#include <ZnCore/Containers/Array.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Math/Vector2.h>
#include <ZnCore/Strings/String.h>
#include <ZnUiCore/UiCoreApi.h>

#include <cstdint>

namespace zen::ui
{
	class UiWidget;

	/**
	* マークアップのノード ⇔ 実体化したウィジェットの対応(UI レイアウトエディタのライブプレビュー用)。
	*
	* ノードの同一性は「ルートからのデータ子インデックスの列」(GetDataChildren の並び = マークアップの
	* children の並び)。ツリーはマークアップから毎回作り直すので、同じマークアップなら同じパスが同じノードを指す。
	* マークアップにエディタ専用の id を足さずに済む。文字列形は "0/2/1"(ルート自身は "")。
	*/
	namespace UiAuthoringPath
	{
		/**
		* point(ルートの座標系 = 論理px)の下にある最も深いデータノード。デザイン時の選択なので
		* HitTestInvisible 等のヒット設定は見ない(見えているものは選べる)。Hidden/Collapsed は除外、
		* 判定はレイアウト矩形(レンダートランスフォーム前 = ヒットテストと同じ規約)。クリップしない親の外へはみ出した子も
		* 描かれているので選べる(ClipsChildren の親の外は探さない)。何にも当たらなければ nullptr。
		*/
		[[nodiscard]] ZNUICORE_API UiWidget* PickAt(UiWidget& root, Vector2f point);

		/** root から widget へのデータ子インデックスの列。widget が root 配下のデータノードでなければ false。 */
		[[nodiscard]] ZNUICORE_API bool PathOf(const UiWidget& root, const UiWidget& widget, TArray<uint32_t>& outPath);

		/** パスの指すウィジェット(範囲外なら nullptr)。 */
		[[nodiscard]] ZNUICORE_API UiWidget* Resolve(UiWidget& root, Span<const uint32_t> path);

		[[nodiscard]] ZNUICORE_API String ToString(Span<const uint32_t> path);

		/** "0/2/1" → [0,2,1]、"" → []。数字以外が混じれば false。 */
		[[nodiscard]] ZNUICORE_API bool Parse(StringView text, TArray<uint32_t>& outPath);
	}
}
