#include <ZnRenderIntegration/RenderSceneBinder.h>
#include <ZnRenderIntegration/RenderResourceBridge.h>
#include <ZnRenderIntegration/ComponentRenderBinderRegistry.h>
#include <ZnRenderIntegration/PostProcess/BloomEffect.h>
#include <ZnRenderIntegration/PostProcess/ExposureEffect.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/RenderSystem.h>
#include <ZnRenderer/PostProcess/PostProcessVolumeFeature.h>
#include <ZnRenderer/PostProcess/PostProcessResolve.h>
#include <ZnRenderCore/ShaderConstantSlot.h>
#include <ZnEngine/Assets/EngineResourceTypes.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Components/PostProcessVolume.h>
#include <ZnEngine/Components/CameraComponent.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnRhi/Rhi.h>
#include <gtest/gtest.h>
#include <memory>

// ポストプロセスの binder(Volume / カメラ / Effect)が World → PostProcessVolumeFeature へ結線されること。
// 紐づけは「同じ Entity」: Volume + Effect の Entity が Volume レコードに、Camera + Effect の Entity がカメラ層になる。
namespace zen::test
{
	namespace
	{
		struct Harness final
		{
			explicit Harness(std::unique_ptr<rhi::Device> device)
				: system{ std::move(device) }
				, scene{ system }
				, bridge{ resources, scene, system.GetRenderTextureSystem(), system.GetRenderMeshSystem(), system.GetRenderTerrainSystem() }
				, binder{ world, scene, resources, bridge }
			{
				RegisterEngineResourceTypes(resources);
			}
			~Harness()
			{
				system.GetUploads().Flush();
				system.GetDevice().EndFrame();
				system.GetDevice().WaitIdle();
			}
			[[nodiscard]] const PostProcessVolumeFeature& Feature() const noexcept { return scene.GetPostProcessVolumeFeature(); }

			World world{};
			ResourceManager resources{};
			RenderSystem system;
			RenderScene scene;
			RenderResourceBridge bridge;
			RenderSceneBinder binder;
		};
	}

	TEST(PostProcessBinder, VolumeAndCameraEntitiesBecomeRecordsWithTheirEffects)
	{
		std::unique_ptr<rhi::Device> device{ rhi::CreateDevice(rhi::DeviceDesc{
			.validationLevel = rhi::ValidationLevel::Disabled, .rootSignature = zen::MakeGlobalRootSignatureDesc() }) };
		if (device == nullptr)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		RegisterEngineComponentRenderBinders();
		Harness h{ std::move(device) };

		// Volume Entity: Box(半幅 2)を (10, 0, 0) に、Bloom を strength 0.5 で。
		const EntityHandle volumeId{ h.world.CreateEntity("cave") };
		Entity* volumeEntity{ h.world.GetEntity(volumeId) };
		auto* volume{ new PostProcessVolume() };
		volume->SetHalfExtents(Vector3f{ 2.0f, 2.0f, 2.0f });
		volume->SetBlendDistance(1.0f);
		volume->SetPriority(3);
		volumeEntity->AddComponent(volume); // RequireComponent で Transform が先に付く
		volumeEntity->FindComponentByType<TransformComponent>()->SetLocalTransform(Vector3f{ 10.0f, 0.0f, 0.0f }, Quaternion::Identity, Vector3f{ 1.0f, 1.0f, 1.0f });
		auto* bloom{ new BloomEffect() };
		BloomParams bloomParams{};
		bloomParams.override_strength = true;
		bloomParams.strength = 0.5f;
		bloom->SetParams(bloomParams);
		volumeEntity->AddComponent(bloom);
		h.world.NotifyEntityReady(volumeId);

		// カメラ Entity: Exposure を Manual に。
		const EntityHandle cameraId{ h.world.CreateEntity("camera") };
		Entity* cameraEntity{ h.world.GetEntity(cameraId) };
		auto* camera{ new CameraComponent() };
		camera->SetPostProcessWeight(1.0f);
		cameraEntity->AddComponent(camera);
		auto* exposure{ new ExposureEffect() };
		ExposureParams exposureParams{};
		exposureParams.override_mode = true;
		exposureParams.mode = ExposureMode::Manual;
		exposure->SetParams(exposureParams);
		cameraEntity->AddComponent(exposure);
		h.world.NotifyEntityReady(cameraId);

		h.binder.FlushChangedEntities();

		// レコード: Volume の Entity は hasVolume + Effect 1、カメラの Entity は hasCamera + Effect 1。
		const PostProcessEntityRecord* volumeRecord{ h.Feature().Find(static_cast<uint64_t>(volumeId)) };
		ASSERT_NE(volumeRecord, nullptr);
		EXPECT_TRUE(volumeRecord->hasVolume);
		EXPECT_FALSE(volumeRecord->hasCamera);
		EXPECT_EQ(volumeRecord->effectCount, 1u);
		EXPECT_EQ(volumeRecord->volume.priority, 3);
		EXPECT_FLOAT_EQ(volumeRecord->volume.halfExtents.GetX(), 2.0f);
		EXPECT_TRUE(volumeRecord->layer.Get<BloomParams>().override_strength);
		EXPECT_FLOAT_EQ(volumeRecord->layer.Get<BloomParams>().strength, 0.5f);
		// Transform が worldToLocal に畳まれている: (10,0,0) が局所原点。
		EXPECT_FLOAT_EQ(ComputePostProcessVolumeSpatialWeight(volumeRecord->volume, Vector3f{ 10.0f, 0.0f, 0.0f }), 1.0f);
		EXPECT_FLOAT_EQ(ComputePostProcessVolumeSpatialWeight(volumeRecord->volume, Vector3f{ 0.0f, 0.0f, 0.0f }), 0.0f);

		const PostProcessEntityRecord* cameraRecord{ h.Feature().Find(static_cast<uint64_t>(cameraId)) };
		ASSERT_NE(cameraRecord, nullptr);
		EXPECT_TRUE(cameraRecord->hasCamera);
		EXPECT_FALSE(cameraRecord->hasVolume);
		EXPECT_EQ(cameraRecord->layer.Get<ExposureParams>().mode, ExposureMode::Manual);

		// 解決: カメラが Volume の中にいる view → Bloom は Volume の値、Exposure はカメラ層。
		PostProcessResolveInputs inputs{};
		inputs.scene = &h.Feature();
		inputs.hasPosition = true;
		inputs.position = Vector3f{ 10.0f, 0.0f, 0.0f };
		inputs.cameraEntityRaw = static_cast<uint64_t>(cameraId);
		PostProcessSnapshot resolved{};
		ResolvePostProcess(inputs, resolved);
		EXPECT_FLOAT_EQ(resolved.Get<BloomParams>().strength, 0.5f);
		EXPECT_EQ(resolved.Get<ExposureParams>().mode, ExposureMode::Manual);

		// active=false → その slot は何も主張しない(既定へ)。
		bloom->SetActive(false);
		h.binder.FlushChangedEntities();
		ResolvePostProcess(inputs, resolved);
		EXPECT_FLOAT_EQ(resolved.Get<BloomParams>().strength, BloomParams{}.strength);

		// Effect を外す → Effect 数 0。Volume も外す → レコードが消える。
		volumeEntity->DestroyComponent(bloom->GetComponentHandle());
		h.world.FlushPendingDestroys();
		h.binder.FlushChangedEntities();
		ASSERT_NE(h.Feature().Find(static_cast<uint64_t>(volumeId)), nullptr);
		EXPECT_EQ(h.Feature().Find(static_cast<uint64_t>(volumeId))->effectCount, 0u);
		h.world.DestroyEntity(volumeId);
		h.world.FlushPendingDestroys();
		h.binder.FlushChangedEntities();
		EXPECT_EQ(h.Feature().Find(static_cast<uint64_t>(volumeId)), nullptr);
		EXPECT_EQ(h.Feature().Volumes().size(), 0u);
	}
}
