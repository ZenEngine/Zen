#include <ZnEngine/GameViewportClient.h>
#include <ZnEngine/Camera/WorldCameraAttachment.h> // メイン View の CameraDirector(Frame の書き手)
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Gameplay/WorldGameClock.h> // WorldDeltaSeconds(デバッグ Pause/Step)
#include <algorithm>
#include <cmath>

namespace zen
{
	GameViewportClient::GameViewportClient() = default;
	GameViewportClient::~GameViewportClient() = default;

	void GameViewportClient::SetWorld(World* const world)
	{
		_world = world;
		if (CameraDirector* const director{ Director() })
		{
			director->SetFallback(_camera); // 現在の視点を新しい World の fallback として引き継ぐ
		}
	}

	void GameViewportClient::SetFallbackCamera(const CameraState& camera)
	{
		_camera = camera;
		_hasActiveCamera = false;
		if (CameraDirector* const director{ Director() })
		{
			director->SetFallback(camera);
		}
	}

	CameraDirector* GameViewportClient::Director() const noexcept
	{
		if (_world == nullptr)
		{
			return nullptr;
		}
		WorldCameraAttachment* const attachment{ _world->Subsystems().Get<WorldCameraAttachment>() };
		return attachment != nullptr ? attachment->Director(kMainCameraView) : nullptr;
	}

	GameViewportClient::PendingPlayCommand GameViewportClient::TryConsumePendingPlayCommand()
	{
		const PendingPlayCommand command{ _pendingCommand };
		_pendingCommand = PendingPlayCommand::None;
		return command;
	}

	void GameViewportClient::LateUpdate(const float deltaSeconds)
	{
		// View の唯一の消費者としてここで 1 回だけ Director を進め、確定 Frame を視点として写す。
		// source の選択・ブレンド・不連続の判定は Director の責務(この client は判断を持たない)。
		CameraDirector* const director{ Director() };
		if (director == nullptr)
		{
			_hasActiveCamera = false; // 添付なし(ヘッドレス等)= fallback のまま
			return;
		}
		// ブレンド・補間はワールド時間で進める(デバッグ Pause の止まったフレームは 0 = 視点は止まった位置のまま。
		// Eject 中の自由カメラは編集側 client = 実時間なので影響しない)。
		director->Advance(*_world, WorldDeltaSeconds(*_world, deltaSeconds));
		const CameraFrame& frame{ director->Frame() };
		_camera = frame.state;
		_hasActiveCamera = frame.hasSource;
		_discontinuitySerial = frame.discontinuitySerial;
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
