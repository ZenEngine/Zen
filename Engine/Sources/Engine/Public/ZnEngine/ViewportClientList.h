#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/ViewportId.h>
#include <ZnAppCore/PlatformBase/WindowEventListener.h>
#include <vector>

namespace zen
{
	class IViewportClient;

	/**
	* 複数の `IViewportClient` を束ねる。`IWindowEventListener` として InputRouter に1つ登録され、
	* 入力を配下 client へ fan-out し、毎フレーム `Update` を回す。client/context は ViewportId で疎結合。
	* (将来は focus 中ビューポートだけへ配る等。現状は全 client へ配る。)
	*/
	class ZNENGINE_API ViewportClientList final : public IWindowEventListener
	{
	public:
		void Add(IViewportClient* client); // 所有しない
		void Update(float deltaSeconds);
		[[nodiscard]] IViewportClient* FindByViewport(ViewportId id) const;

		/** hit-test 用に ViewportContext レジストリ(矩形参照元)を与える(所有しない)。 */
		void SetRegistry(ViewportContextRegistry* registry) { _registry = registry; }

		/** キーボードのフォーカス viewport。マウス押下で自動更新。初期値は明示設定可。 */
		void SetFocus(ViewportId id) { _focused = id; }
		[[nodiscard]] ViewportId Focus() const { return _focused; }

		void OnWindowResized(PlatformBaseWindow&, uint32_t, uint32_t) override {}
		InputReply OnKey(PlatformBaseWindow& window, Key key, bool pressed) override;
		InputReply OnMouseMove(PlatformBaseWindow& window, float x, float y) override;
		InputReply OnMouseButton(PlatformBaseWindow& window, MouseButton button, bool pressed) override;
		InputReply OnMouseWheel(PlatformBaseWindow& window, float deltaX, float deltaY) override;

	private:
		// カーソル位置(_lastX,_lastY)の下にある viewport の client を返す(矩形 hit-test)。
		[[nodiscard]] IViewportClient* HitTest(float x, float y) const;

		std::vector<IViewportClient*> _clients{};
		ViewportContextRegistry* _registry{ nullptr };
		ViewportId _focused{};
		ViewportId _captured{};      // ドラッグ中の対象 viewport(ボタン押下で設定、全解放で解除)
		int _buttonsDown{ 0 };
		float _lastX{ 0.0f };
		float _lastY{ 0.0f };
	};
}
