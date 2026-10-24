#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/ViewportDrawItem.h>
#include <ZnEngine/ViewportId.h>
#include <ZnAppCore/PlatformBase/WindowEventListener.h>
#include <ZnCore/Containers/Span.h>
#include <vector>

namespace zen
{
	class IViewportClient;

	/**
	* 複数の `IViewportClient` を束ねる **focused/captured 配送管理**。`IWindowEventListener` として
	* InputRouter に1つ登録され、入力をヒットした viewport の client へ配送し、毎フレーム `Update` を回す。
	* client/context は ViewportId で疎結合。
	* hit-test の矩形は自前で持たない: 発行側(UI layout の UiViewportSlot → 合成ルート)が毎フレーム
	* `SetDrawItems` で与える(コンポジタと同一のリスト=矩形の真実は UI 側)。
	*/
	class ZNENGINE_API ViewportClientList final : public IWindowEventListener
	{
	public:
		void Add(IViewportClient* client); // 所有しない
		/**
		* client を配送対象から外す(ペイン窓の非表示等)。外した viewport がフォーカス/キャプチャ中なら
		* 先頭 client(メインビューポート)へフォーカスを戻す(以降のキー入力が休眠ペインへ飛ばない)。
		*/
		void Remove(IViewportClient* client);
		/**
		* 配送対象の client を同じ位置で差し替える(担当 viewport の所有者交代=実行モードの possess/eject)。
		* リスト順(先頭=メイン=フォーカス復帰先)を保つため Remove+Add ではなくこれを使う。
		* from が未登録/null なら追加、to が null なら削除と同じ。フォーカス/キャプチャは to の viewport へ移す。
		*/
		void Replace(IViewportClient* from, IViewportClient* to);
		void Update(float deltaSeconds);
		/** ゲーム/物理の Update 位相の後に回す更新(IViewportClient::LateUpdate)。 */
		void LateUpdate(float deltaSeconds);
		[[nodiscard]] IViewportClient* FindByViewport(ViewportId id) const;
		/** 登録済み client の列挙(ブリッジが pending 要求を全 client から消費する用。所有しない)。 */
		[[nodiscard]] Span<IViewportClient* const> Clients() const
		{
			return Span<IViewportClient* const>{ _clients.data(), _clients.size() };
		}

		/**
		* このフレームの viewport 矩形(draw item)を与える(コピー保持。リスト順=合成順=下から手前)。
		* 矩形の真実は発行側(UI layout/合成ルート)にあり、コンポジタと同じリストを受け取る。
		*/
		void SetDrawItems(Span<const ViewportDrawItem> items);

		/** キーボードのフォーカス viewport。マウス押下で自動更新。初期値は明示設定可。 */
		void SetFocus(ViewportId id) { _focused = id; }
		[[nodiscard]] ViewportId Focus() const { return _focused; }

		void OnWindowResized(PlatformBaseWindow&, uint32_t, uint32_t) override {}
		InputReply OnKey(PlatformBaseWindow& window, Key key, bool pressed) override;
		InputReply OnMouseMove(PlatformBaseWindow& window, float x, float y) override;
		InputReply OnMouseButton(PlatformBaseWindow& window, MouseButton button, bool pressed, KeyModifier modifiers) override;
		InputReply OnMouseWheel(PlatformBaseWindow& window, float deltaX, float deltaY) override;

	private:
		// カーソル位置(_lastX,_lastY)の下にある viewport の client を返す(矩形 hit-test)。
		[[nodiscard]] IViewportClient* HitTest(float x, float y) const;
		// id に対応する draw item(矩形)。座標のローカル変換とサイズ通知に使う。無ければ nullptr。
		[[nodiscard]] const ViewportDrawItem* FindItem(ViewportId id) const;
		// 配送直前の前処理: client へ viewport サイズを通知する(分割ペインのオーバーレイヒット用)。
		void NotifyViewportSize(IViewportClient& client) const;

		std::vector<IViewportClient*> _clients{};
		std::vector<ViewportDrawItem> _drawItems{}; // このフレームの矩形(発行順=合成順。hit-test は逆順走査)
		ViewportId _focused{};
		ViewportId _captured{};      // ドラッグ中の対象 viewport(ボタン押下で設定、全解放で解除)
		int _buttonsDown{ 0 };
		float _lastX{ 0.0f };
		float _lastY{ 0.0f };
	};
}
