#include <ZnEngine/Debug/EditorIconRegistry.h>
#include <ZnEngine/Components/PointLightComponent.h>
#include <ZnEngine/Components/SpotLightComponent.h>
#include <ZnEngine/Components/CameraComponent.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <gtest/gtest.h>

// エディタ開発アイコンの登録面(型 → アイコン名/色)の検証。描画側(EditorIconFeature)への提出は
// RendererTests/EditorIconFeatureTest が担う。
namespace zen::test
{
	TEST(EditorIconRegistry, EngineRegistrationsResolveComponentTypes)
	{
		RegisterEngineEditorIcons();
		EditorIconRegistry& registry{ EditorIconRegistry::Get() };
		const size_t count{ registry.Count() };
		EXPECT_GE(count, 7u); // ライト×3 / プローブ / デカール / カメラ / スカイ

		// 再登録は上書き(冪等)= 件数が増えない。
		RegisterEngineEditorIcons();
		EXPECT_EQ(registry.Count(), count);

		const EditorIconRegistration* pointLight{ registry.Find(PointLightComponent::StaticTypeInfo()) };
		ASSERT_NE(pointLight, nullptr);
		EXPECT_EQ(pointLight->icon, StringId{ u8"PointLight" });

		const EditorIconRegistration* spotLight{ registry.Find(SpotLightComponent::StaticTypeInfo()) };
		ASSERT_NE(spotLight, nullptr);
		EXPECT_EQ(spotLight->icon, StringId{ u8"SpotLight" }); // 完全一致が基底(Light 系)より優先

		const EditorIconRegistration* camera{ registry.Find(CameraComponent::StaticTypeInfo()) };
		ASSERT_NE(camera, nullptr);
		EXPECT_EQ(camera->icon, StringId{ u8"Camera" });

		// 登録の無い型(Transform 等)はアイコンなし。
		EXPECT_EQ(registry.Find(TransformComponent::StaticTypeInfo()), nullptr);
	}
}
