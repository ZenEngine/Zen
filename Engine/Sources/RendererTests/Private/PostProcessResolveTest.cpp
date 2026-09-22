#include <ZnRenderer/PostProcess/PostProcessResolve.h>
#include <ZnRenderer/PostProcess/PostProcessVolumeFeature.h>
#include <ZnRenderer/PostProcess/PostProcessRegistry.h>
#include <ZnRenderer/PostProcess/BloomParams.h>
#include <ZnRenderer/PostProcess/ExposureParams.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/Quaternion.h>
#include <gtest/gtest.h>

// Volume / カメラ層の解決(Docs/Design/PostProcessRegistry.md §6 / PostProcessVolume.md §5〜§6)。RHI 不要。
namespace zen::test
{
	namespace
	{
		struct RegisterBuiltIns final
		{
			RegisterBuiltIns() { RegisterDefaultPostProcessEffects(); }
		};

		[[nodiscard]] PostProcessVolumeDesc BoxAt(const Vector3f& center, const Vector3f& half, const float blend, const int32_t priority = 0, const float weight = 1.0f)
		{
			PostProcessVolumeDesc desc{};
			desc.shape = PostProcessVolumeShape::Box;
			desc.worldToLocal = Matrix44f::FromScaleRotationTranslation(Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::Identity, center).InverseFast();
			desc.halfExtents = half;
			desc.blendDistance = blend;
			desc.priority = priority;
			desc.weight = weight;
			return desc;
		}

		void AddBloomEffect(PostProcessVolumeFeature& feature, const uint64_t entity, const float strength)
		{
			feature.AddEffectRef(entity);
			feature.LayerFor(entity).Edit<BloomParams>([strength](BloomParams& b) { b.override_strength = true; b.strength = strength; });
		}
	}

	TEST(PostProcessVolumeSpatialWeight, BoxSphereAndBlendDistance)
	{
		const PostProcessVolumeDesc box{ BoxAt(Vector3f{ 10.0f, 0.0f, 0.0f }, Vector3f{ 1.0f, 1.0f, 1.0f }, 2.0f) };
		EXPECT_FLOAT_EQ(ComputePostProcessVolumeSpatialWeight(box, Vector3f{ 10.0f, 0.0f, 0.0f }), 1.0f); // 中心
		EXPECT_FLOAT_EQ(ComputePostProcessVolumeSpatialWeight(box, Vector3f{ 11.0f, 0.0f, 0.0f }), 1.0f); // 境界は内側
		EXPECT_FLOAT_EQ(ComputePostProcessVolumeSpatialWeight(box, Vector3f{ 12.0f, 0.0f, 0.0f }), 0.5f); // 表面から 1m = blend の半分 → smoothstep(0.5) = 0.5
		EXPECT_FLOAT_EQ(ComputePostProcessVolumeSpatialWeight(box, Vector3f{ 13.0f, 0.0f, 0.0f }), 0.0f); // blend の外
		// 角の外側は対角距離(1,1 のはみ出し = √2 > 1 なので 1m 直線より弱い)。
		EXPECT_LT(ComputePostProcessVolumeSpatialWeight(box, Vector3f{ 12.0f, 2.0f, 0.0f }), 0.5f);

		PostProcessVolumeDesc sphere{ box };
		sphere.shape = PostProcessVolumeShape::Sphere;
		sphere.halfExtents = Vector3f{ 1.0f, 1.0f, 1.0f };
		EXPECT_FLOAT_EQ(ComputePostProcessVolumeSpatialWeight(sphere, Vector3f{ 10.5f, 0.5f, 0.0f }), 1.0f);
		EXPECT_FLOAT_EQ(ComputePostProcessVolumeSpatialWeight(sphere, Vector3f{ 12.0f, 0.0f, 0.0f }), 0.5f);

		PostProcessVolumeDesc hard{ box };
		hard.blendDistance = 0.0f;
		EXPECT_FLOAT_EQ(ComputePostProcessVolumeSpatialWeight(hard, Vector3f{ 11.0f, 0.0f, 0.0f }), 1.0f);
		EXPECT_FLOAT_EQ(ComputePostProcessVolumeSpatialWeight(hard, Vector3f{ 11.01f, 0.0f, 0.0f }), 0.0f);

		PostProcessVolumeDesc global{ box };
		global.global = true;
		EXPECT_FLOAT_EQ(ComputePostProcessVolumeSpatialWeight(global, Vector3f{ 1000.0f, 0.0f, 0.0f }), 1.0f);
	}

	TEST(PostProcessResolve, VolumesApplyInPriorityOrderWithSpatialAlpha)
	{
		RegisterBuiltIns registered{};
		PostProcessVolumeFeature feature{};
		// A(priority 0): strength 1、B(priority 1): strength 0。カメラは両方の内側。
		feature.UpsertVolume(1, BoxAt(Vector3f{}, Vector3f{ 5.0f, 5.0f, 5.0f }, 0.0f, 0, 0.5f));
		AddBloomEffect(feature, 1, 1.0f);
		feature.UpsertVolume(2, BoxAt(Vector3f{}, Vector3f{ 5.0f, 5.0f, 5.0f }, 0.0f, 1, 0.5f));
		AddBloomEffect(feature, 2, 0.0f);

		PostProcessSnapshot base{}; base.Reset();
		base.Edit<BloomParams>([](BloomParams& b) { b.override_strength = true; b.strength = 0.0f; });

		PostProcessResolveInputs inputs{};
		inputs.base = &base;
		inputs.scene = &feature;
		inputs.hasPosition = true;
		inputs.position = Vector3f{};
		PostProcessSnapshot resolved{};
		ResolvePostProcess(inputs, resolved);
		// 0 → A(1, α0.5) = 0.5 → B(0, α0.5) = 0.25(PostProcessVolume.md §6 の例)。Priority 逆順なら 0.5 になる。
		EXPECT_FLOAT_EQ(resolved.Get<BloomParams>().strength, 0.25f);

		// カメラを Volume の外へ: どちらも効かず基底のまま。
		inputs.position = Vector3f{ 100.0f, 0.0f, 0.0f };
		ResolvePostProcess(inputs, resolved);
		EXPECT_FLOAT_EQ(resolved.Get<BloomParams>().strength, 0.0f);

		// 位置の無い view(hasPosition=false)には Local は効かない。Global は効く。
		inputs.hasPosition = false;
		ResolvePostProcess(inputs, resolved);
		EXPECT_FLOAT_EQ(resolved.Get<BloomParams>().strength, 0.0f);
		PostProcessVolumeDesc global{ BoxAt(Vector3f{}, Vector3f{ 1.0f, 1.0f, 1.0f }, 0.0f, -10) };
		global.global = true;
		feature.UpsertVolume(3, global);
		AddBloomEffect(feature, 3, 0.7f);
		ResolvePostProcess(inputs, resolved);
		EXPECT_FLOAT_EQ(resolved.Get<BloomParams>().strength, 0.7f);
	}

	TEST(PostProcessResolve, CameraLayerAppliesAfterVolumesOnlyForItsView)
	{
		RegisterBuiltIns registered{};
		PostProcessVolumeFeature feature{};
		feature.UpsertVolume(1, BoxAt(Vector3f{}, Vector3f{ 5.0f, 5.0f, 5.0f }, 0.0f, 100)); // 高 Priority でもカメラ層には勝てない
		AddBloomEffect(feature, 1, 0.2f);
		feature.UpsertCamera(7, 1.0f);
		AddBloomEffect(feature, 7, 0.1f);
		feature.LayerFor(7).Edit<ExposureParams>([](ExposureParams& e) { e.override_mode = true; e.mode = ExposureMode::Manual; });

		PostProcessResolveInputs inputs{};
		inputs.scene = &feature;
		inputs.hasPosition = true;
		inputs.cameraEntityRaw = 7;
		PostProcessSnapshot resolved{};
		ResolvePostProcess(inputs, resolved);
		EXPECT_FLOAT_EQ(resolved.Get<BloomParams>().strength, 0.1f);            // カメラが勝つ
		EXPECT_EQ(resolved.Get<ExposureParams>().mode, ExposureMode::Manual);   // カメラだけが主張した項目
		EXPECT_FLOAT_EQ(resolved.Get<BloomParams>().radius, BloomParams{}.radius); // 誰も主張しない項目は既定

		// 別のカメラ(出どころが違う view)にはカメラ層は効かない。
		inputs.cameraEntityRaw = 8;
		ResolvePostProcess(inputs, resolved);
		EXPECT_FLOAT_EQ(resolved.Get<BloomParams>().strength, 0.2f);
		EXPECT_EQ(resolved.Get<ExposureParams>().mode, ExposureMode::Auto);

		// カメラの Weight 0.5 = Volume の値との中間。
		feature.UpsertCamera(7, 0.5f);
		inputs.cameraEntityRaw = 7;
		ResolvePostProcess(inputs, resolved);
		EXPECT_NEAR(resolved.Get<BloomParams>().strength, 0.15f, 1e-6f);
	}

	TEST(PostProcessVolumeFeature, RecordsDropWhenNothingRemains)
	{
		RegisterBuiltIns registered{};
		PostProcessVolumeFeature feature{};
		feature.UpsertVolume(1, BoxAt(Vector3f{}, Vector3f{ 1.0f, 1.0f, 1.0f }, 0.0f));
		AddBloomEffect(feature, 1, 0.5f);
		EXPECT_EQ(feature.RecordCount(), 1u);
		EXPECT_EQ(feature.Volumes().size(), 1u);

		feature.RemoveVolume(1);
		EXPECT_EQ(feature.Volumes().size(), 0u);
		EXPECT_EQ(feature.RecordCount(), 1u); // Effect が残っている
		feature.ReleaseEffectRef(1);
		EXPECT_EQ(feature.RecordCount(), 0u);
		EXPECT_EQ(feature.Find(1), nullptr);
	}
}
