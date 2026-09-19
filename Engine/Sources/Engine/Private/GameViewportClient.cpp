#include <ZnEngine/GameViewportClient.h>
#include <ZnEngine/GameCamera.h> // ResolveActiveCamera(アクティブ CameraComponent → CameraState)
#include <algorithm>
#include <cmath>

namespace zen
{
	GameViewportClient::GameViewportClient() = default;
	GameViewportClient::~GameViewportClient() = default;

	void GameViewportClient::SetFallbackCamera(const CameraState& camera)
	{
		_camera = camera;
		_hasActiveCamera = false;
	}

	GameViewportClient::PendingPlayCommand GameViewportClient::TryConsumePendingPlayCommand()
	{
		const PendingPlayCommand command{ _pendingCommand };
		_pendingCommand = PendingPlayCommand::None;
		return command;
	}

	void GameViewportClient::LateUpdate(float /*deltaSeconds*/)
	{
		// 位置/回転/FOV だけを書き換える(near/far/projection は fallback から引き継ぐ)。
		// 解決できない間は直前の視点を保つ(カメラエンティティの一時的な欠落でカットしない)。
		_hasActiveCamera = _world != nullptr && ResolveActiveCamera(*_world, _camera);
	}

	void GameViewportClient::SetInputActive(const bool active)
	{
		_inputActive = active;
		if (!active)
		{
			_pendingCommand = PendingPlayCommand::None; // 外れた後に古い要求を残さない
		}
	}

	bool GameViewportClient::GetCameraPose(Vector3f& outPosition, float& outYawRadians,
		float& outPitchRadians, float& outFovYRadians) const
	{
		// 回転を yaw(Y)→pitch(X) の順の合成として分解する(camera.get の表示用。識別子 -Z 前方)。
		const Vector3f forward{ _camera.Forward() };
		outPosition = _camera.position;
		outYawRadians = std::atan2(-forward.GetX(), -forward.GetZ());
		outPitchRadians = std::asin(std::clamp(forward.GetY(), -1.0f, 1.0f));
		outFovYRadians = _camera.fovYRadians;
		return true;
	}

	InputReply GameViewportClient::OnKey(PlatformBaseWindow& /*window*/, const Key key, const bool pressed)
	{
		if (pressed)
		{
			if (key == Key::Escape)
			{
				_pendingCommand = PendingPlayCommand::Stop;
			}
			else if (key == Key::F8)
			{
				_pendingCommand = PendingPlayCommand::Eject;
			}
		}
		return InputReply::Handled();
	}

	InputReply GameViewportClient::OnMouseMove(PlatformBaseWindow& /*window*/, float /*x*/, float /*y*/)
	{
		return InputReply::Handled();
	}

	InputReply GameViewportClient::OnMouseButton(PlatformBaseWindow& /*window*/, MouseButton /*button*/,
		bool /*pressed*/, KeyModifier /*modifiers*/)
	{
		return InputReply::Handled();
	}

	InputReply GameViewportClient::OnMouseWheel(PlatformBaseWindow& /*window*/, float /*deltaX*/, float /*deltaY*/)
	{
		return InputReply::Handled();
	}
}
