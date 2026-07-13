#pragma once

#include <ZnCore/Misc/Path.h>
#include <ZnCore/Strings/String.h>
#include <ZnUi/UiApi.h>

#include <memory>

namespace zen
{
	class ResourceManager;

	namespace ui
	{
		class UiRoot;
	}

	/**
	* マークアップ(JSON)からウィジェットツリーを作り、UiRoot のレイヤーへ載せる橋渡し。
	*
	* 2つの入口を持つ:
	*  - **cooked**: `LoadAsset(resources, path)` … .znasset(ResUiLayout)をロードして構築
	*  - **dev**:    `LoadFile(path)`            … 生の .json を直接読む(cook 不要。反復が速い)
	*
	* ホットリロード(dev 経路): `SetWatchEnabled(true)` で監視し、内容が変わったら**レイヤーを丸ごと
	* 再構築**する(diff/reconcile はしない=フレームワークの規約。編集中はアニメ状態が飛ぶ)。
	* 再構築はマウント境界の張り替えなので、binding も宣言から作り直される。
	*/
	class ZNUI_API UiLayoutHost final
	{
	public:
		UiLayoutHost(ui::UiRoot& root, uint32_t layer);

		/** 生の JSON ファイルから構築する(dev 経路。以後この path が監視対象)。 */
		bool LoadFile(PathView path);

		/** cooked 資産(.znasset / ResUiLayout)から構築する。 */
		bool LoadAsset(ResourceManager& resources, PathView path);

		/** マークアップ文字列から直接構築する(エディタのライブ編集がここへ流し込む)。 */
		bool LoadMarkup(StringView markup);

		/** 現在のレイアウトを外す。 */
		void Clear();

		//--- ホットリロード(dev)

		void SetWatchEnabled(bool enabled) noexcept { _watchEnabled = enabled; }
		[[nodiscard]] bool IsWatchEnabled() const noexcept { return _watchEnabled; }

		/** 監視中のファイルが変わっていれば再構築する(フレーム毎に呼ぶ。間隔は内部で間引く)。 */
		void PollHotReload(float deltaSeconds);

		[[nodiscard]] const Path& GetWatchedPath() const noexcept { return _watchedPath; }
		[[nodiscard]] StringView GetLastError() const noexcept { return _lastError.ToView(); }

	private:
		[[nodiscard]] bool ReadFileText(PathView path, String& outText);

		ui::UiRoot* _root;
		uint32_t _layer;
		Path _watchedPath{};
		String _loadedMarkup{};	// 監視の比較元(内容一致なら再構築しない)
		String _lastError{};
		float _pollTimer{ 0.0f };
		bool _watchEnabled{ false };
	};
}
