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
		class UiScreen;
		class UiScreenStack;
		class UiWidget;
	}

	/**
	* マークアップ(JSON)からウィジェットツリーを作り、**画面として画面スタックへ積む**橋渡し(UiFramework.md §2)。
	* ルートが UiScreen ならそのまま、そうでなければ既定の UiScreen(inputMode = All・フォーカスを取る)で包んで積む。
	* 読み直すと、このホストが前回積んだ画面を外して新しい画面を積む(他の画面には触れない)。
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
		/** screens の layer(レイヤー名)へ積む。 */
		UiLayoutHost(ui::UiScreenStack& screens, StringView layer);

		/** 生の JSON ファイルから構築する(dev 経路。以後この path が監視対象)。 */
		bool LoadFile(PathView path);

		/** cooked 資産(.znasset / ResUiLayout)から構築する。 */
		bool LoadAsset(ResourceManager& resources, PathView path);

		/** マークアップ文字列から直接構築する(エディタのライブ編集がここへ流し込む)。 */
		bool LoadMarkup(StringView markup);

		/** 現在のレイアウトを外す。 */
		void Clear();

		/** マークアップのルート(包んだ場合は包まれた側。読み込んでいなければ nullptr)。エディタのノード対応の起点。 */
		[[nodiscard]] ui::UiWidget* GetContentRoot() const noexcept { return _content; }

		//--- ホットリロード(dev)

		void SetWatchEnabled(bool enabled) noexcept { _watchEnabled = enabled; }
		[[nodiscard]] bool IsWatchEnabled() const noexcept { return _watchEnabled; }

		/** 監視中のファイルが変わっていれば再構築する(フレーム毎に呼ぶ。間隔は内部で間引く)。 */
		void PollHotReload(float deltaSeconds);

		[[nodiscard]] const Path& GetWatchedPath() const noexcept { return _watchedPath; }
		[[nodiscard]] StringView GetLastError() const noexcept { return _lastError.ToView(); }

	private:
		[[nodiscard]] bool ReadFileText(PathView path, String& outText);

		/** 前回の画面を外して tree を画面として積む。 */
		void Show(std::unique_ptr<ui::UiWidget> tree);

		ui::UiScreenStack* _screens;
		String _layer;
		ui::UiScreen* _screen{ nullptr };	// このホストが積んだ画面(非所有=スタックが所有)
		ui::UiWidget* _content{ nullptr };	// マークアップのルート
		Path _watchedPath{};
		String _loadedMarkup{};	// 監視の比較元(内容一致なら再構築しない)
		String _lastError{};
		float _pollTimer{ 0.0f };
		bool _watchEnabled{ false };
	};
}
