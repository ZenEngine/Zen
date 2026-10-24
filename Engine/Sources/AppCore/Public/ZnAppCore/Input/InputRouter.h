#pragma once
#include <ZnAppCore/AppCoreApi.h>
#include <ZnAppCore/PlatformBase/WindowEventListener.h>
#include <ZnAppCore/Input/ShortcutMap.h>

#include <vector>

namespace zen
{
	/**
	* ウィンドウの入力リスナー。アプリ層の入力ポリシーを一手に引き受ける。
	*
	* 流れ: HAL → InputRouter →(ショートカット解決して消費 or)→ 下流リスナーへファンアウト。
	* - キー押下時にチョードがバインド済みなら ConsoleRegistry のコマンド行を実行し、そのキーを**消費**
	*   (下流=ImGui等へ転送しない)。同じ物理キーが生む文字は次の1文字を飲み込む(@で入力欄に@が入らない)。
	* - 消費しなかったイベントは登録順に下流リスナー(ImGui入力バックエンド・レンダラ等)へ配る。
	* - レンダラやImGuiバックエンドはこのRouterにAddListenerで登録されるだけで、入力ポリシーもShortcutMapも持たない。
	* - @TODO(Phase3): when文脈(ImGuiのテキスト入力中はグローバルショートカットを抑止 等)。
	*/
	class ZNAPPCORE_API InputRouter final : public IWindowEventListener
	{
	public:
		/** 下流リスナーを登録する(非所有。登録順に配信)。 */
		void AddListener(IWindowEventListener* listener);

		/** キーバインド表。アプリ起動時に Bind(...) で既定バインドを設定する。 */
		[[nodiscard]] ShortcutMap& Shortcuts() noexcept { return _shortcuts; }

		void OnWindowResized(PlatformBaseWindow& window, uint32_t newWidth, uint32_t newHeight) override;
		InputReply OnMouseMove(PlatformBaseWindow& window, float x, float y) override;
		InputReply OnMouseButton(PlatformBaseWindow& window, MouseButton button, bool pressed, KeyModifier modifiers) override;
		InputReply OnMouseWheel(PlatformBaseWindow& window, float deltaX, float deltaY) override;
		InputReply OnKeyEvent(PlatformBaseWindow& window, Key key, bool pressed, KeyModifier modifiers) override;
		InputReply OnChar(PlatformBaseWindow& window, uint32_t codepoint) override;
		void OnFocusChanged(PlatformBaseWindow& window, bool focused) override;
		void OnDpiChanged(PlatformBaseWindow& window, float dpiScale) override;
		bool OnCloseRequested(PlatformBaseWindow& window) override;
		bool OnFileDrag(PlatformBaseWindow& window, const FileDragEvent& event) override;

	private:
		ShortcutMap _shortcuts{};
		KeyModifier _activeModifiers{ KeyModifier::None };
		bool _swallowNextChar{ false };
		std::vector<IWindowEventListener*> _listeners{};
		// マウスキャプチャ: ボタン押下を消費したリスナーを記録し、全ボタン解放までマウスを独占配信する
		// (viewport でドラッグ開始→ImGui パネル上に来ても viewport が受け取り続ける)。
		IWindowEventListener* _mouseCapture{ nullptr };
		int _buttonsDown{ 0 };
	};
}
