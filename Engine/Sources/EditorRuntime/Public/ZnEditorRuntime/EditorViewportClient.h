#pragma once
#include <ZnEditorRuntime/EditorRuntimeApi.h>
#include <ZnEngine/IViewportClient.h>
#include <ZnEngine/CameraState.h>
#include <ZnEngine/ViewportId.h>
#include <ZnAppCore/PlatformBase/WindowEventListener.h>
#include <memory>
#include <vector>

namespace zen
{
	/**
	* エディタのフライ/オービット視点。`IViewportClient`(CameraState 所有 + Update)+ `IWindowEventListener`
	* (Maya: Alt+LMB orbit / Alt+MMB pan / Alt+RMB dolly、UE: RMB look + RMB中 WASD フライ、wheel dolly)。
	* 担当 ViewportContext は ViewportId で疎結合(render 側が id で対応付け)。dll-export はファクトリ関数で行う。
	*/
	class EditorViewportClient final : public IViewportClient, public IWindowEventListener
	{
	public:
		// IViewportClient
		void Update(float deltaSeconds) override;
		[[nodiscard]] CameraState& Camera() override { return _camera; }
		[[nodiscard]] const CameraState& Camera() const override { return _camera; }
		[[nodiscard]] ViewportId Viewport() const override { return _viewportId; }
		void SetViewport(ViewportId id) override { _viewportId = id; }
		[[nodiscard]] IWindowEventListener* InputListener() override { return this; }
		[[nodiscard]] bool TryConsumePendingPick(uint32_t& outX, uint32_t& outY, uint8_t& outModifiers) override;
		[[nodiscard]] PendingEditorCommand TryConsumePendingEditorCommand() override;
		void SetCameraPose(const Vector3f& position, float yawRadians, float pitchRadians, float fovYRadians) override;
		[[nodiscard]] bool GetCameraPose(Vector3f& outPosition, float& outYawRadians,
			float& outPitchRadians, float& outFovYRadians) const override;
		void RequestFrameSelected() override { _hasPendingFrameSelected = true; }
		[[nodiscard]] bool TryConsumePendingFrameSelected() override;
		void FocusOn(const Vector3f& center, float distance) override;

		// IWindowEventListener(入力のみ。リサイズは無視)。戻り値=消費したか(InputReply)。
		void OnWindowResized(PlatformBaseWindow&, uint32_t, uint32_t) override {}
		InputReply OnKey(PlatformBaseWindow& window, Key key, bool pressed) override;
		InputReply OnMouseMove(PlatformBaseWindow& window, float x, float y) override;
		InputReply OnMouseButton(PlatformBaseWindow& window, MouseButton button, bool pressed) override;
		InputReply OnMouseWheel(PlatformBaseWindow& window, float deltaX, float deltaY) override;

	private:
		void ApplyRotation();          // _yaw/_pitch → _camera.rotation
		void Look(float dx, float dy); // その場回転
		void Orbit(float dx, float dy);
		void Pan(float dx, float dy);
		void Dolly(float amount);      // +で前進(ズームイン)。_focusDistance も追従

		CameraState _camera{};
		ViewportId _viewportId{};
		float _yaw{ 0.0f };
		float _pitch{ 0.0f };
		float _focusDistance{ 5.0f };
		// 移動(RMB 押下中のみ)
		bool _moveForward{ false };
		bool _moveBack{ false };
		bool _moveLeft{ false };
		bool _moveRight{ false };
		bool _moveUp{ false };
		bool _moveDown{ false };
		bool _fast{ false };
		// 修飾/ボタン状態
		bool _altDown{ false };
		bool _ctrlDown{ false };      // ピックの修飾(トグル選択)用。キー自体は消費しない
		bool _gizmoDragging{ false }; // 素の LMB をギズモが捕捉中(カメラへ渡さない)
		bool _lmbDown{ false };
		bool _mmbDown{ false };
		bool _rmbDown{ false };
		bool _haveLastMouse{ false };
		float _lastMouseX{ 0.0f };
		float _lastMouseY{ 0.0f };
		// 保留中のピック要求(素の LMB クリック。EngineLoop が TryConsumePendingPick で消費)
		bool _hasPendingPick{ false };
		uint32_t _pendingPickX{ 0 };
		uint32_t _pendingPickY{ 0 };
		uint8_t _pendingPickModifiers{ 0 };
		// 保留中の「選択をフレーム」要求(F キー。ブリッジが bounds を計算してカメラを寄せる)。
		bool _hasPendingFrameSelected{ false };
		// 保留中のエディタコマンド転送(Ctrl+Z/Y。フォーカスがビューポートにある間のエディタ操作を届ける)
		std::vector<PendingEditorCommand> _pendingEditorCommands{};
	};

	/** エディタビューポート client を生成する(合成ルート=アプリが呼ぶ)。基底型で返し具象を隠す。 */
	[[nodiscard]] ZNEDITORRUNTIME_API std::unique_ptr<IViewportClient> CreateEditorViewportClient();
}
