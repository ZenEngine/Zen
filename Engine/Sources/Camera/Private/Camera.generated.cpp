// このファイルはZenHeaderToolによって自動生成されています。手で編集しないでください。
// 再生成: ZenHeaderTool <SourcesRoot>
#include <ZnCore/Reflection/TypeInfo.h>
#include <ZnCamera/SpringArmComponent.h>

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(SpringArmComponent)
	ZEN_REFLECT_SUPER(EntityComponent)
	ZEN_REFLECT_REQUIRE(TransformComponent)
	ZEN_REFLECT_DISALLOW_MULTIPLE()
	ZEN_REFLECT_ADD_COMPONENT_MENU(u8"Camera/Spring Arm")
	ZEN_REFLECT_FIELD_FLAGS(_targetArmLength, ::zen::ReflectedFieldFlags::Keyable)
	ZEN_REFLECT_FIELD_SETTER(_targetArmLength, SetTargetArmLength)
	ZEN_REFLECT_FIELD_FLAGS(_socketOffset, ::zen::ReflectedFieldFlags::Keyable)
	ZEN_REFLECT_FIELD_SETTER(_socketOffset, SetSocketOffset)
	ZEN_REFLECT_FIELD_FLAGS(_targetOffset, ::zen::ReflectedFieldFlags::Keyable)
	ZEN_REFLECT_FIELD_SETTER(_targetOffset, SetTargetOffset)
	ZEN_REFLECT_FIELD(_doCollisionTest)
	ZEN_REFLECT_FIELD_SETTER(_doCollisionTest, SetDoCollisionTest)
	ZEN_REFLECT_FIELD(_probeSize)
	ZEN_REFLECT_FIELD_SETTER(_probeSize, SetProbeSize)
	ZEN_REFLECT_FIELD(_probeChannel)
	ZEN_REFLECT_FIELD_SETTER(_probeChannel, SetProbeChannel)
	ZEN_REFLECT_FIELD(_enableCameraLag)
	ZEN_REFLECT_FIELD_SETTER(_enableCameraLag, SetEnableCameraLag)
	ZEN_REFLECT_FIELD(_cameraLagSpeed)
	ZEN_REFLECT_FIELD_SETTER(_cameraLagSpeed, SetCameraLagSpeed)
	ZEN_REFLECT_FIELD(_cameraLagMaxDistance)
	ZEN_REFLECT_FIELD_SETTER(_cameraLagMaxDistance, SetCameraLagMaxDistance)
	ZEN_REFLECT_FIELD(_enableCameraRotationLag)
	ZEN_REFLECT_FIELD_SETTER(_enableCameraRotationLag, SetEnableCameraRotationLag)
	ZEN_REFLECT_FIELD(_cameraRotationLagSpeed)
	ZEN_REFLECT_FIELD_SETTER(_cameraRotationLagSpeed, SetCameraRotationLagSpeed)
	ZEN_REFLECT_FIELD(_inheritPitch)
	ZEN_REFLECT_FIELD_SETTER(_inheritPitch, SetInheritPitch)
	ZEN_REFLECT_FIELD(_inheritYaw)
	ZEN_REFLECT_FIELD_SETTER(_inheritYaw, SetInheritYaw)
	ZEN_REFLECT_FIELD(_inheritRoll)
	ZEN_REFLECT_FIELD_SETTER(_inheritRoll, SetInheritRoll)
ZEN_END_REFLECT(SpringArmComponent)
}
