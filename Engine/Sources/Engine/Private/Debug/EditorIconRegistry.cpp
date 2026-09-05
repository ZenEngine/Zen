#include <ZnEngine/Debug/EditorIconRegistry.h>
#include <ZnEngine/Components/PointLightComponent.h>
#include <ZnEngine/Components/SpotLightComponent.h>
#include <ZnEngine/Components/DirectionalLightComponent.h>
#include <ZnEngine/Components/ReflectionProbeComponent.h>
#include <ZnEngine/Components/DecalComponent.h>
#include <ZnEngine/Components/CameraComponent.h>
#include <ZnEngine/Components/SkyAtmosphereComponent.h>
#include <ZnEngine/Components/VolumetricCloudComponent.h>
#include <ZnCore/Reflection/TypeInfo.h>

namespace zen
{
	EditorIconRegistry& EditorIconRegistry::Get() noexcept
	{
		static EditorIconRegistry instance{};
		return instance;
	}

	void EditorIconRegistry::Register(const TypeInfo& type, const StringId icon, const LinearColor& tint)
	{
		for (EditorIconRegistration& registration : _registrations)
		{
			if (registration.type == &type)
			{
				registration.icon = icon; // 再登録は上書き(冪等 = テスト/ホットリロードで二重登録しない)
				registration.tint = tint;
				return;
			}
		}
		_registrations.push_back(EditorIconRegistration{ &type, icon, tint });
	}

	const EditorIconRegistration* EditorIconRegistry::Find(const TypeInfo& type) const
	{
		// 完全一致を優先(派生型に専用アイコンがあればそちらが勝つ)。
		for (const EditorIconRegistration& registration : _registrations)
		{
			if (registration.type == &type)
			{
				return &registration;
			}
		}
		for (const EditorIconRegistration& registration : _registrations)
		{
			if (registration.type != nullptr && type.IsChildOf(*registration.type))
			{
				return &registration;
			}
		}
		return nullptr;
	}

	void RegisterEngineEditorIcons()
	{
		// 系統色は EngineComponentVisualizers のギズモ配色に合わせる(ライト=黄 / プローブ=シアン /
		// デカール=マゼンタ)。カメラ/スカイは中立色。アイコン名 = Engine/Assets/Icons/Editor/<名前>.png。
		// 1 件追加 = PNG 1 枚+1 行。
		const LinearColor lightColor{ 1.0f, 0.9f, 0.35f, 1.0f };
		const LinearColor probeColor{ 0.15f, 0.9f, 1.0f, 1.0f };
		const LinearColor decalColor{ 1.0f, 0.45f, 0.85f, 1.0f };
		const LinearColor cameraColor{ 0.9f, 0.9f, 0.95f, 1.0f };
		const LinearColor skyColor{ 0.45f, 0.7f, 1.0f, 1.0f };

		EditorIconRegistry& registry{ EditorIconRegistry::Get() };
		registry.Register(PointLightComponent::StaticTypeInfo(), StringId{ u8"PointLight" }, lightColor);
		registry.Register(SpotLightComponent::StaticTypeInfo(), StringId{ u8"SpotLight" }, lightColor);
		registry.Register(DirectionalLightComponent::StaticTypeInfo(), StringId{ u8"DirectionalLight" }, lightColor);
		registry.Register(ReflectionProbeComponent::StaticTypeInfo(), StringId{ u8"ReflectionProbe" }, probeColor);
		registry.Register(DecalComponent::StaticTypeInfo(), StringId{ u8"Decal" }, decalColor);
		registry.Register(CameraComponent::StaticTypeInfo(), StringId{ u8"Camera" }, cameraColor);
		registry.Register(SkyAtmosphereComponent::StaticTypeInfo(), StringId{ u8"SkyAtmosphere" }, skyColor);
		registry.Register(VolumetricCloudComponent::StaticTypeInfo(), StringId{ u8"VolumetricCloud" }, skyColor);
	}
}
