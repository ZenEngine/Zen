#pragma once
#include <ZnAppCore/AppCoreApi.h>
#include <cstdint>
#include <ZnAppCore/PlatformBase/InputTypes.h>
#include <ZnAppCore/PlatformBase/InputReply.h>

namespace zen
{
	class PlatformBaseWindow;

	/**
	* ウィンドウ・入力イベントの通知先。
	* std::functionによるアロケーションを避けるため、生ポインタで登録する(所有しない)。
	* リスナーはウィンドウより先に登録解除すること(SetEventListener(nullptr))。
	*
	* 入力イベントはプラットフォーム非依存の型(Key/MouseButton)で発行される。
	* これによりImGui等の上位層はOS APIに直接依存せず、全プラットフォームで同じ経路を使える。
	*/
	class ZNAPPCORE_API IWindowEventListener
	{
	public:
		virtual ~IWindowEventListener() = default;

		/** クライアント領域のサイズが変わったときに呼ばれる(最小化では呼ばれない)。 */
		virtual void OnWindowResized(PlatformBaseWindow& window, uint32_t newWidth, uint32_t newHeight) = 0;

		//--- 入力(既定は空実装=未消費)。戻り値 InputReply は「消費したか(Handled)」。
		//    InputRouter は Handled で下流配信を止める(ImGui の WantCapture / viewport のドラッグ捕捉)。

		/** マウスがクライアント領域内で移動した(座標は物理ピクセル、クライアント原点)。 */
		virtual InputReply OnMouseMove(PlatformBaseWindow& /*window*/, float /*x*/, float /*y*/) { return InputReply::Unhandled(); }
		/**
		* マウスボタンの押下/解放。modifiers はイベント時点の修飾キー状態(HAL が OS の同期状態から採取)。
		* キーイベントの自前追跡はフォーカスを持たない間の遷移を取りこぼすため、修飾判定はこちらを使うこと。
		*/
		virtual InputReply OnMouseButton(PlatformBaseWindow& /*window*/, MouseButton /*button*/, bool /*pressed*/,
			KeyModifier /*modifiers*/) { return InputReply::Unhandled(); }
		/** マウスホイール(縦・横)。1ノッチ=1.0。 */
		virtual InputReply OnMouseWheel(PlatformBaseWindow& /*window*/, float /*deltaX*/, float /*deltaY*/) { return InputReply::Unhandled(); }
		/** キーの押下/解放。 */
		virtual InputReply OnKey(PlatformBaseWindow& /*window*/, Key /*key*/, bool /*pressed*/) { return InputReply::Unhandled(); }
		/**
		* キーの押下/解放(修飾キー状態付き。HAL はこちらを呼ぶ)。既定は OnKey へ委譲するので、
		* 修飾を要らないリスナーは OnKey だけを実装すればよい。
		*/
		virtual InputReply OnKeyEvent(PlatformBaseWindow& window, Key key, bool pressed, KeyModifier /*modifiers*/)
		{
			return OnKey(window, key, pressed);
		}
		/** 文字入力(UTF-32コードポイント)。テキスト入力用。 */
		virtual InputReply OnChar(PlatformBaseWindow& /*window*/, uint32_t /*codepoint*/) { return InputReply::Unhandled(); }
		/**
		* IME 通知。Start に Handled を返したリスナーが合成を所有し、HAL は IME 既定の合成窓を出さない
		* (リスナーが未確定文字列を自前で描く)。未処理なら OS 既定(合成窓表示・確定は OnChar で届く)。
		*/
		virtual InputReply OnImeComposition(PlatformBaseWindow& /*window*/, const ImeCompositionEvent& /*event*/) { return InputReply::Unhandled(); }
		/** ウィンドウのフォーカス取得/喪失。 */
		virtual void OnFocusChanged(PlatformBaseWindow& /*window*/, bool /*focused*/) {}
		/** DPIスケールが変わった(モニタ間移動など)。 */
		virtual void OnDpiChanged(PlatformBaseWindow& /*window*/, float /*dpiScale*/) {}

		/**
		* ウィンドウのクローズ要求(WM_CLOSE)。true=このリスナーが処理した(HAL は何もしない。
		* 所有者が「入力キャプチャ解除→描画停止→Hide」等のクローズ手順を担う契約)。
		* false(既定)=未処理としてアプリ終了要求へフォールバック(メインウィンドウの従来挙動)。
		* HAL が黙って Hide してはならない(隠れた swapchain へ Wait/Present し続ける事故を防ぐ)。
		*/
		virtual bool OnCloseRequested(PlatformBaseWindow& /*window*/) { return false; }

		/**
		* OS のファイル D&D。Enter/Over で true を返すと「受け入れる」(カーソルがコピー表示になる)。
		* Drop で true = 受け取った。Leave の戻り値は無視。同期(OS のドラッグループから呼ばれる)。
		*/
		virtual bool OnFileDrag(PlatformBaseWindow& /*window*/, const FileDragEvent& /*event*/) { return false; }
	};
}
