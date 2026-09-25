#pragma once
#include <ZnCore/Containers/Array.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Math/Vector2.h>
#include <ZnCore/Strings/String.h>
#include <cstdint>
#include <memory>
#include <vector>

namespace zen
{
	class UiLayoutHost;
	class UiWindow;
	struct UiWindowSurface;

	/** UI レイアウトプレビューの出来事(UiLayoutPreviewEventMsg の中身。送信はセッションの持ち主)。 */
	struct UiLayoutPreviewEvent final
	{
		enum class Kind : uint32_t
		{
			Picked = 0,		// text = 選んだノードのパス("0/2/1"、ルート = "")
			Loaded = 1,		// マークアップを表示した
			LoadFailed = 2,	// text = 理由(表示は前の状態のまま)
			Moved = 3,		// text = "パス|x|y"(ドラッグで動かしたノードと、その anchorOffset の確定値。論理 px の整数)
		};
		Kind kind{ Kind::Loaded };
		String text{};
	};

	/**
	* UI レイアウトのライブプレビュー(UiLayoutEditor.md P2)。プレビュー窓に UiSystem の面を付け
	* (AttachSurface = フォント/レイアウト/paint/描画元の登録は UiSystem が他の追加窓と同じ経路で駆動)、
	* 受け取ったマークアップを UiLayoutHost でゲームUIレイヤーへ載せる。**エディタが描く偽物ではなく
	* ランタイムそのもの**を表示するのが要点(見た目のずれが原理的に起きない)。
	*
	* クリックは UI の操作ではなく「ノードの選択」: デザイン時のピック(UiAuthoringPath)でマークアップ上の
	* パスを求めて返す。選択ノードは窓の ImGui オーバーレイで枠を描く。
	*
	* 配置領域(レイアウトを並べる矩形)は窓より一回り小さい(`UiRoot::SetLayoutInset`)。周りの余白は
	* はみ出した部品を描いて掴めるためのキャンバス。
	*
	* ドラッグ = 部品の移動(UiLayoutEditor.md P3)。動かすのは「掴んだ部品か、その祖先のうち、親が anchorOffset を
	* 読む(Overlay 系)最寄りのもの」。ドラッグ中はランタイムの部品へ直接反映し(往復を待たない)、離したときの
	* 確定値を Moved として返す。**真実はエディタのツリー**: エディタが値を書き Undo を積み、マークアップを送り直す。
	*/
	class UiLayoutPreviewController final
	{
	public:
		UiLayoutPreviewController();
		~UiLayoutPreviewController();

		UiLayoutPreviewController(const UiLayoutPreviewController&) = delete;
		UiLayoutPreviewController& operator=(const UiLayoutPreviewController&) = delete;

		/** 窓に面を付ける(付いていれば何もしない)。FrameBegin(UiSystem::Update の外)で呼ぶ。 */
		void Show(const std::shared_ptr<UiWindow>& window);
		/** 面を外す(窓は隠さない)。FrameBegin で呼ぶ。 */
		void Hide();
		[[nodiscard]] bool IsShown() const noexcept { return _surface != nullptr; }

		/** 表示するマークアップと選択(宣言的全量)。マークアップの反映は Update が間引いて行う。 */
		void SetState(StringView markup, StringView selectedPath);

		/** PreRender: 保留中のマークアップを反映する(同じ内容なら作り直さない)。 */
		void Update();

		/** 左ボタンの押下(窓のクライアント座標 = 物理 px)。下の部品を選び、ドラッグ移動の準備をする。 */
		void PointerDown(float physicalX, float physicalY);
		/** 押している間の移動。しきい値を超えたら部品を動かす。 */
		void PointerMove(float physicalX, float physicalY);
		/** 左ボタンを離した。動かしていれば Moved を積む。 */
		void PointerUp();

		/** 出来事を 1 件取り出す(無ければ false)。 */
		[[nodiscard]] bool ConsumeEvent(UiLayoutPreviewEvent& outEvent);

		/** 選択ノードの枠(窓の ImGui フレーム内で呼ぶ。ImGui のコンテキストは呼び出し側が束ねる)。 */
		void DrawSelectionOverlay() const;

	private:
		UiWindowSurface* _surface{ nullptr };
		std::unique_ptr<UiLayoutHost> _host;
		String _pendingMarkup{};
		String _appliedMarkup{};
		bool _hasApplied{ false };
		TArray<uint32_t> _selectedPath{};
		bool _hasSelection{ false };
		uint32_t _framesSinceApply{ 0 };
		std::vector<UiLayoutPreviewEvent> _events{};

		// ドラッグ移動(ウィジェットのポインタは持たない = 途中でマークアップを作り直してもパスで引き直す)。
		struct Drag final
		{
			TArray<uint32_t> path{};		// 動かす部品
			Vector2f startOffset{};			// 押した時点の anchorOffset(論理 px)
			Vector2f startPointer{};		// 押した位置(物理 px)
			bool active{ false };
			bool moving{ false };			// しきい値を超えた
		};
		Drag _drag{};

		[[nodiscard]] float Scale() const noexcept;
		void Select(Span<const uint32_t> path);
	};
}
