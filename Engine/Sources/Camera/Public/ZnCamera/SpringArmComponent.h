#pragma once
#include <ZnCamera/CameraApi.h>
#include <ZnEngine/Entity/EntityComponent.h>
#include <ZnCore/Math/Vector3.h>

namespace zen
{
	/**
	* スプリングアーム(ブーム)。UE の SpringArmComponent と同形(Docs/Design/SpringArm.md)。
	*
	* この Entity のワールド姿勢を「アームの根元(pivot)と向き」として、**直接の子 Entity 群**(通常はカメラ 1 個)を
	* アームの先端 = 根元から後方(Forward = -Z の反対 = +Z)へ TargetArmLength 伸ばした位置に置く。
	*  - TargetOffset  … 根元へ足すワールド空間オフセット(見下ろし位置を胸→頭へ上げる等)。
	*  - SocketOffset  … 先端へ足すアーム空間オフセット(肩越し視点は X)。
	*  - DoCollisionTest … 根元から先端へ半径 ProbeSize の球をスイープし、当たれば先端を手前へ引き寄せる
	*    (ProbeChannel のトレース = 既定 Camera(4)。相手の応答が Block の物にだけ当たる。CollisionChannels.md)。
	*  - CameraLag / RotationLag … 根元の位置/アームの向きを指数減衰で遅らせる(速さ = 秒あたりの追従率)。
	*    CameraLagMaxDistance > 0 なら遅れの距離を制限する。
	*  - InheritPitch/Yaw/Roll … false の軸は親のワールド回転を継がず、この Entity のローカル回転だけを使う
	*    (プレイヤーの向きに追従させたくない軸を固定する)。
	* 純データ。駆動は WorldSpringArmAttachment(Update 位相・物理の書き戻しの後・カメラ Director の前)。
	* 子の Entity は自分の local transform を毎フレーム上書きされる(スケールは保つ)。
	*/
	ZNCLASS(RequireComponent = TransformComponent, DisallowMultiple, AddComponentMenu = "Camera/Spring Arm")
	class ZNCAMERA_API SpringArmComponent : public EntityComponent
	{
		ZEN_REFLECT_BODY()
	public:
		[[nodiscard]] float TargetArmLength() const noexcept { return _targetArmLength; }
		void SetTargetArmLength(float length) noexcept { _targetArmLength = length; MarkChanged(); }
		[[nodiscard]] const Vector3f& SocketOffset() const noexcept { return _socketOffset; }
		void SetSocketOffset(const Vector3f& offset) noexcept { _socketOffset = offset; MarkChanged(); }
		[[nodiscard]] const Vector3f& TargetOffset() const noexcept { return _targetOffset; }
		void SetTargetOffset(const Vector3f& offset) noexcept { _targetOffset = offset; MarkChanged(); }

		[[nodiscard]] bool DoCollisionTest() const noexcept { return _doCollisionTest; }
		void SetDoCollisionTest(bool enabled) noexcept { _doCollisionTest = enabled; MarkChanged(); }
		[[nodiscard]] float ProbeSize() const noexcept { return _probeSize; }
		void SetProbeSize(float radius) noexcept { _probeSize = radius; MarkChanged(); }
		[[nodiscard]] uint8_t ProbeChannel() const noexcept { return _probeChannel; }
		void SetProbeChannel(uint8_t channel) noexcept { _probeChannel = channel; MarkChanged(); }

		[[nodiscard]] bool EnableCameraLag() const noexcept { return _enableCameraLag; }
		void SetEnableCameraLag(bool enabled) noexcept { _enableCameraLag = enabled; MarkChanged(); }
		[[nodiscard]] float CameraLagSpeed() const noexcept { return _cameraLagSpeed; }
		void SetCameraLagSpeed(float speed) noexcept { _cameraLagSpeed = speed; MarkChanged(); }
		[[nodiscard]] float CameraLagMaxDistance() const noexcept { return _cameraLagMaxDistance; }
		void SetCameraLagMaxDistance(float distance) noexcept { _cameraLagMaxDistance = distance; MarkChanged(); }
		[[nodiscard]] bool EnableCameraRotationLag() const noexcept { return _enableCameraRotationLag; }
		void SetEnableCameraRotationLag(bool enabled) noexcept { _enableCameraRotationLag = enabled; MarkChanged(); }
		[[nodiscard]] float CameraRotationLagSpeed() const noexcept { return _cameraRotationLagSpeed; }
		void SetCameraRotationLagSpeed(float speed) noexcept { _cameraRotationLagSpeed = speed; MarkChanged(); }

		[[nodiscard]] bool InheritPitch() const noexcept { return _inheritPitch; }
		void SetInheritPitch(bool inherit) noexcept { _inheritPitch = inherit; MarkChanged(); }
		[[nodiscard]] bool InheritYaw() const noexcept { return _inheritYaw; }
		void SetInheritYaw(bool inherit) noexcept { _inheritYaw = inherit; MarkChanged(); }
		[[nodiscard]] bool InheritRoll() const noexcept { return _inheritRoll; }
		void SetInheritRoll(bool inherit) noexcept { _inheritRoll = inherit; MarkChanged(); }

	private:
		// アームの長さ(m。UE 既定 300cm)。
		ZNPROPERTY(Keyable)
		float _targetArmLength{ 3.0f };
		// 先端のアーム空間オフセット(肩越し = X)。
		ZNPROPERTY(Keyable)
		Vector3f _socketOffset{};
		// 根元のワールド空間オフセット。
		ZNPROPERTY(Keyable)
		Vector3f _targetOffset{};

		// 根元→先端の球スイープで遮蔽物の手前へ引き寄せる。
		ZNPROPERTY()
		bool _doCollisionTest{ true };
		// probe の球半径(m。UE 既定 12cm)。
		ZNPROPERTY()
		float _probeSize{ 0.12f };
		// probe のトレースチャネル(既定 4 = Camera。CollisionChannels.md)。
		ZNPROPERTY()
		uint8_t _probeChannel{ 4 };

		// 位置のラグ(根元の追従を遅らせる)。
		ZNPROPERTY()
		bool _enableCameraLag{ false };
		// 位置ラグの速さ(1/秒。大きいほど速く追従。0 以下 = ラグなし)。
		ZNPROPERTY()
		float _cameraLagSpeed{ 10.0f };
		// 位置ラグの最大遅れ距離(m。0 = 無制限)。
		ZNPROPERTY()
		float _cameraLagMaxDistance{ 0.0f };
		// 回転のラグ(アームの向きの追従を遅らせる)。
		ZNPROPERTY()
		bool _enableCameraRotationLag{ false };
		ZNPROPERTY()
		float _cameraRotationLagSpeed{ 10.0f };

		// 親のワールド回転をどの軸で継ぐか(false の軸はこの Entity のローカル回転だけ)。
		ZNPROPERTY()
		bool _inheritPitch{ true };
		ZNPROPERTY()
		bool _inheritYaw{ true };
		ZNPROPERTY()
		bool _inheritRoll{ true };
	};
}
