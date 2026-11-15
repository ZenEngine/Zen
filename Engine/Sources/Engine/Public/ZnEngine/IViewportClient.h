#pragma once
#include <ZnEngine/CameraState.h>
#include <ZnEngine/ViewportId.h>
#include <cstdint>

namespace zen
{
	class IWindowEventListener;

	namespace input
	{
		class InputSystem;
	}

	/**
	* ビューポートの操作主体。CameraState を所有し、入力(InputListener 経由)と
	* 毎フレームの Update で視点を更新する。担当する ViewportContext は ViewportId で疎結合に紐づく。
	* 逆向き(viewport → 視点を答える client)は ViewportContext::SetViewClient: フレーム駆動側は Extract で、viewport の client に
	* 視点(Camera)とカメラカットの番号(CameraCutSerial)を聞いて、描画へ渡す値を作る。
	*/
	class IViewportClient
	{
	public:
		virtual ~IViewportClient() = default;

		/** 毎フレームの更新(押下中キーでの移動など)。ゲーム/物理の Update 位相より前に呼ばれる。 */
		virtual void Update(float deltaSeconds) { (void)deltaSeconds; }

		/**
		* ゲーム/物理の Update 位相の後に呼ばれる更新。ワールドの状態(アクティブカメラの transform 等)から
		* 視点を解決する client 向け=同フレームの移動を反映した視点で描ける。既定 no-op。
		*/
		virtual void LateUpdate(float deltaSeconds) { (void)deltaSeconds; }

		/**
		* 入力の所有者として配送対象に載った(true)/外れた(false)通知。合成ループが担当ビューポートの
		* client を差し替えるとき(実行モードの possess/eject)に呼ぶ。マッピングコンテキストの積み降ろしと
		* 押下中状態のリセットに使う(外れた側に押しっぱなしのキーやドラッグを残さない)。既定 no-op。
		*/
		virtual void SetInputActive(bool active) { (void)active; }

		/** この client が持つ視点状態(真実はここ。フレーム駆動側が Extract で読んで ViewFramePacket へ値で写す)。 */
		[[nodiscard]] virtual CameraState& Camera() = 0;
		[[nodiscard]] virtual const CameraState& Camera() const = 0;

		/**
		* カメラカット(視点の不連続。テレポートを含む)の通し番号。値が変わったフレームで担当 ViewportContext が
		* テンポラル履歴を一度だけ無効化する(ViewportContext::ConsumeCameraCut)。
		* 連続移動では変えない。既定 0(不連続を申告しない client)。
		*/
		[[nodiscard]] virtual uint32_t CameraCutSerial() const { return 0; }

		/** 担当する ViewportContext の id(疎結合の紐づけ)。 */
		[[nodiscard]] virtual ViewportId Viewport() const = 0;
		virtual void SetViewport(ViewportId id) = 0;

		/** 入力を受ける具象は自身の IWindowEventListener を返す(ViewportClientList が fan-out)。既定 nullptr。 */
		[[nodiscard]] virtual IWindowEventListener* InputListener() { return nullptr; }

		/**
		* 担当 viewport の現在矩形サイズ(物理 px)。ViewportClientList が入力配送時に draw item から
		* 通知する(分割ペイン等、viewport がウィンドウ全面でない場合のオーバーレイヒット判定用)。既定 no-op。
		*/
		virtual void SetViewportSize(uint32_t width, uint32_t height) { (void)width; (void)height; }

		/**
		* 軸固定ビュー(DCC の正射影ビュー)。0 = 自由透視、1..6 = Top/Bottom/Front/Back/Left/Right
		* (カメラは軸向きの正射影に固定され、回転は無効=パン+ズームのみ)。既定 no-op。
		*/
		virtual void SetAxisView(uint8_t axisView) { (void)axisView; }

		/**
		* アクション入力(ゲームパッド等)の供給元を結線する。ポーリングは合成ルート(EngineLoop)が
		* フレームに 1 回だけ行い、client はここで自分のアクション/マッピングコンテキストを登録して
		* Update で値を読むだけ(デバイスを知らない)。参照は client より長生きする前提。既定 no-op。
		*/
		virtual void BindInput(input::InputSystem& input) { (void)input; }

		/**
		* 保留中のピック要求(カメラ操作/ギズモに使われなかった素の LMB クリック)を取り出す。
		* 取り出せたら true(1 回で消費)。座標はビューポートのピクセル、modifiers は bit0=Ctrl, bit1=Shift。
		* ループ(EngineLoop)が毎フレーム消費し、GPU ピッキング(PickingPass)へ橋渡しする。既定=無し。
		*/
		[[nodiscard]] virtual bool TryConsumePendingPick(uint32_t& outX, uint32_t& outY, uint8_t& outModifiers)
		{
			(void)outX; (void)outY; (void)outModifiers;
			return false;
		}

		/**
		* ビューポート内で押されたエディタ向けショートカット。埋め込みビューポートはキーボードフォーカスが
		* ランタイム側にあり、Ctrl+Z 等がエディタへ届かない — client がここへ積み、ブリッジが毎フレーム
		* 消費してエディタへ転送する。None が返るまで繰り返し呼ぶ(1 回で 1 件消費)。既定=無し。
		*/
		enum class PendingEditorCommand : uint8_t
		{
			None,
			Undo,
			Redo,
			ToggleEditorIcons, // G キー。表示状態の真実はエディタ側(チェック/永続/明示 push)なので転送する
			DeleteSelection,   // Delete キー。選択とモデルの真実はエディタ側(Undo 可)なので転送する
			TerrainBrushSmaller, // [ キー(地形ブラシ中)。ブラシ状態の真実はエディタ側なので転送する
			TerrainBrushLarger,  // ] キー(地形ブラシ中)
		};
		[[nodiscard]] virtual PendingEditorCommand TryConsumePendingEditorCommand()
		{
			return PendingEditorCommand::None;
		}

		/**
		* 視点を正確な姿勢へ設定する(比較/再現用。内部の yaw/pitch も同期させ、以降のマウス操作が飛ばないようにする)。
		* yaw/pitch はラジアン。既定 no-op(フライ操作を持たない client 向け)。
		*/
		virtual void SetCameraPose(const Vector3f& position, float yawRadians, float pitchRadians, float fovYRadians)
		{
			(void)position; (void)yawRadians; (void)pitchRadians; (void)fovYRadians;
		}

		/** 現在の視点姿勢を取り出す(camera.get 用)。取得できたら true。既定=無し。 */
		[[nodiscard]] virtual bool GetCameraPose(Vector3f& outPosition, float& outYawRadians,
			float& outPitchRadians, float& outFovYRadians) const
		{
			(void)outPosition; (void)outYawRadians; (void)outPitchRadians; (void)outFovYRadians;
			return false;
		}

		/**
		* 「選択をフレームに収める」(F キー)要求を積む。埋め込みビューポートにフォーカスがある間は
		* client が OnKey で直接積むが、エディタのパネル(Outliner/Details)にフォーカスがある場合は
		* コンソールコマンド(camera.frameselected)経由でここへ積まれる。既定 no-op。
		*/
		virtual void RequestFrameSelected() {}

		/** 保留中の「選択をフレーム」要求を取り出す(1 回で消費)。ブリッジが毎フレーム消費する。既定=無し。 */
		[[nodiscard]] virtual bool TryConsumePendingFrameSelected() { return false; }

		/**
		* 「選択を床へスナップ」(End キー)要求を積む。F キーと同じ 2 経路(ビューポートにフォーカス=OnKey、
		* Outliner/Details にフォーカス=コンソールコマンド scene.snaptofloor)。接地計算と書き戻しは
		* ブリッジ(選択+World を持つ SceneSync)が行う。既定 no-op。
		*/
		virtual void RequestSnapSelectionToFloor() {}

		/** 保留中の「選択を床へスナップ」要求を取り出す(1 回で消費)。既定=無し。 */
		[[nodiscard]] virtual bool TryConsumePendingSnapSelectionToFloor() { return false; }

		/**
		* ツール捕捉(地形ブラシ等)。true の間、素の LMB(修飾なし・他ボタンなし)はギズモ/クリックピックへ渡さず
		* ドラッグとして追跡する(カメラ操作 = Alt/RMB/MMB は従来どおり)。既定 no-op。
		*/
		virtual void SetToolCapture(bool capture) { (void)capture; }
		/**
		* ポインタ状態(ビューポートのピクセル座標と「ツール捕捉中の LMB ドラッグ中か」)。ブラシのブリッジが
		* 毎フレーム読む。座標が無い(未ホバー)なら false。既定=無し。
		*/
		[[nodiscard]] virtual bool GetToolPointer(float& outX, float& outY, bool& outDragging) const
		{
			(void)outX; (void)outY; (void)outDragging;
			return false;
		}
		/** ツールの「逆向き」修飾(Shift)が押されているか(地形ブラシ: 盛る ⇄ 削る)。既定=無し。 */
		[[nodiscard]] virtual bool IsToolInvertHeld() const { return false; }
		/** ツールのポインタの筆圧 0..1(ペンタブレット。マウス/未対応は 1)。GetToolPointer と同じ時点の値。既定=1。 */
		[[nodiscard]] virtual float GetToolPressure() const { return 1.0f; }

		/**
		* 視線方向を保ったまま center を注視点にして distance だけ引いた位置へ移動する(選択のフレーム)。
		* 以降のオービット/ドリーのピボット(focusDistance)も更新する。既定 no-op(フライ操作を持たない client 向け)。
		*/
		virtual void FocusOn(const Vector3f& center, float distance) { (void)center; (void)distance; }
	};
}
