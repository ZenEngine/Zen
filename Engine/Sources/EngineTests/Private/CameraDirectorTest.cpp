// CameraDirector(視点の唯一の書き手)の契約テスト。Docs/Design/CameraModel.md §6-1 / §9-2 / §12 の本体部分:
//   解決順(override > target > 自動 > fallback)・同 source 再指定は再遷移しない・Live 出側・割込みは合成値から再遷移・
//   出側消失は凍結/入側消失は Cut・Cut は不連続番号を進め連続ブレンドは進めない・出力は番号を一度だけ消費する。
#include <ZnEngine/Camera/CameraDirector.h>
#include <ZnEngine/Camera/CameraTransition.h>
#include <ZnEngine/Camera/WorldCameraAttachment.h>
#include <ZnEngine/GameViewportClient.h>
#include <ZnEngine/RenderViewBuilder.h>
#include <ZnEngine/ViewportContext.h>
#include <ZnEngine/Components/CameraComponent.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/World.h>
#include <ZnCore/Math/MathUtility.h>

#include <gtest/gtest.h>
#include <cmath>

namespace
{
	using namespace zen;

	EntityHandle MakeCamera(World& world, const char* name, const Vector3f& position, const float fovDegrees = 60.0f)
	{
		const EntityHandle id{ world.CreateEntity(name) };
		Entity* const entity{ world.GetEntity(id) };
		TransformComponent* const transform{ new TransformComponent{} };
		transform->SetLocalTransform(position, Quaternion::Identity, Vector3f{ 1.0f, 1.0f, 1.0f });
		entity->AddComponent(transform);
		CameraComponent* const camera{ new CameraComponent{} };
		camera->SetFieldOfView(fovDegrees);
		entity->AddComponent(camera);
		return id;
	}

	void MoveEntity(World& world, const EntityHandle id, const Vector3f& position)
	{
		TransformComponent* const transform{ world.GetEntity(id)->FindComponentByType<TransformComponent>() };
		transform->SetLocalTransform(position, Quaternion::Identity, Vector3f{ 1.0f, 1.0f, 1.0f });
	}

	CameraState MakeFallback()
	{
		CameraState state{};
		state.position = Vector3f{ 1.0f, 2.0f, 3.0f };
		state.nearPlane = 0.25f;
		state.fovYRadians = 1.0f;
		return state;
	}

	void ExpectPosition(const CameraState& state, const float x, const float y, const float z)
	{
		EXPECT_NEAR(state.position.GetX(), x, 1e-4f);
		EXPECT_NEAR(state.position.GetY(), y, 1e-4f);
		EXPECT_NEAR(state.position.GetZ(), z, 1e-4f);
	}
}

TEST(CameraDirectorTest, NoSourceOutputsFallbackWithoutCameraCut)
{
	World world{};
	CameraDirector director{};
	director.SetFallback(MakeFallback());
	director.Advance(world, 0.016f);

	EXPECT_FALSE(director.Frame().hasSource);
	ExpectPosition(director.Frame().state, 1.0f, 2.0f, 3.0f);
	EXPECT_EQ(director.Frame().cameraCutSerial, 0u);
	EXPECT_FALSE(director.IsBlending());
}

TEST(CameraDirectorTest, AutoPicksFirstCameraWithWorldPoseFovAndInheritsLensFromFallback)
{
	World world{};
	const EntityHandle parent{ world.CreateEntity("Parent") };
	{
		TransformComponent* const transform{ new TransformComponent{} };
		transform->SetLocalTransform(Vector3f{ 10.0f, 0.0f, 0.0f }, Quaternion::Identity, Vector3f{ 1.0f, 1.0f, 1.0f });
		world.GetEntity(parent)->AddComponent(transform);
	}
	const EntityHandle camera{ MakeCamera(world, "Cam", Vector3f{ 0.0f, 1.0f, 0.0f }, 90.0f) };
	ASSERT_TRUE(world.SetParent(camera, parent));

	CameraDirector director{};
	director.SetFallback(MakeFallback());
	director.Advance(world, 0.016f);

	const CameraFrame& frame{ director.Frame() };
	EXPECT_TRUE(frame.hasSource);
	EXPECT_TRUE(frame.sourceEntity == camera);
	ExpectPosition(frame.state, 10.0f, 1.0f, 0.0f); // 親子合成
	EXPECT_NEAR(frame.state.fovYRadians, Math::DegreesToRadians(90.0f), 1e-5f);
	EXPECT_NEAR(frame.state.nearPlane, 0.25f, 1e-6f); // near/far は fallback から
	EXPECT_EQ(frame.state.sourceEntityRaw, static_cast<uint64_t>(camera));
	EXPECT_EQ(frame.cameraCutSerial, 1u); // 最初の source 出現 = カット(fallback から飛ぶ)
}

TEST(CameraDirectorTest, SetTargetBlendsLinearlyAndArrivesExactly)
{
	World world{};
	const EntityHandle a{ MakeCamera(world, "A", Vector3f{ 0.0f, 0.0f, 0.0f }) };
	const EntityHandle b{ MakeCamera(world, "B", Vector3f{ 10.0f, 0.0f, 0.0f }) };

	CameraDirector director{};
	director.Advance(world, 0.016f); // 自動 = A
	EXPECT_TRUE(director.Current() == a);
	const uint32_t serial{ director.Frame().cameraCutSerial };

	director.SetTarget(b, CameraTransitionSpec::Blend(1.0f, CameraBlendCurve::Linear));
	director.Advance(world, 0.5f);
	EXPECT_TRUE(director.IsBlending());
	ExpectPosition(director.Frame().state, 5.0f, 0.0f, 0.0f);
	EXPECT_EQ(director.Frame().cameraCutSerial, serial); // 連続ブレンド = 不連続ではない
	EXPECT_TRUE(director.Frame().sourceEntity == b);         // 入側が選択中

	director.Advance(world, 0.5f);
	EXPECT_FALSE(director.IsBlending());
	ExpectPosition(director.Frame().state, 10.0f, 0.0f, 0.0f); // 到着で厳密一致
	EXPECT_EQ(director.Frame().cameraCutSerial, serial);
}

TEST(CameraDirectorTest, SameTargetDoesNotRetransition)
{
	World world{};
	const EntityHandle a{ MakeCamera(world, "A", Vector3f{ 0.0f, 0.0f, 0.0f }) };
	CameraDirector director{};
	director.Advance(world, 0.016f);
	const uint32_t serial{ director.Frame().cameraCutSerial };

	director.SetTarget(a, CameraTransitionSpec::Blend(1.0f));
	director.Advance(world, 0.1f);
	EXPECT_FALSE(director.IsBlending());
	EXPECT_EQ(director.Frame().cameraCutSerial, serial);

	director.SetTarget(a, CameraTransitionSpec::Cut());
	director.Advance(world, 0.1f);
	EXPECT_EQ(director.Frame().cameraCutSerial, serial); // Cut 指定でも winner 不変なら不連続にしない
}

TEST(CameraDirectorTest, CutSpecSwitchesImmediatelyAndAdvancesSerial)
{
	World world{};
	(void)MakeCamera(world, "A", Vector3f{ 0.0f, 0.0f, 0.0f });
	const EntityHandle b{ MakeCamera(world, "B", Vector3f{ 10.0f, 0.0f, 0.0f }) };
	CameraDirector director{};
	director.Advance(world, 0.016f);
	const uint32_t serial{ director.Frame().cameraCutSerial };

	director.SetTarget(b, CameraTransitionSpec::Cut());
	director.Advance(world, 0.016f);
	EXPECT_FALSE(director.IsBlending());
	ExpectPosition(director.Frame().state, 10.0f, 0.0f, 0.0f);
	EXPECT_EQ(director.Frame().cameraCutSerial, serial + 1u);
}

TEST(CameraDirectorTest, InterruptRebasesFromCompositeWithoutRewindingClock)
{
	World world{};
	const EntityHandle a{ MakeCamera(world, "A", Vector3f{ 0.0f, 0.0f, 0.0f }) };
	const EntityHandle b{ MakeCamera(world, "B", Vector3f{ 10.0f, 0.0f, 0.0f }) };
	CameraDirector director{};
	director.Advance(world, 0.016f);
	const uint32_t serial{ director.Frame().cameraCutSerial };

	director.SetTarget(b, CameraTransitionSpec::Blend(1.0f, CameraBlendCurve::Linear));
	director.Advance(world, 0.5f);
	ExpectPosition(director.Frame().state, 5.0f, 0.0f, 0.0f);

	// 途中で A へ戻す: 現在の合成値(x=5)から A へ、新しい 1 秒で再遷移(値の連続性 C0)。
	director.SetTarget(a, CameraTransitionSpec::Blend(1.0f, CameraBlendCurve::Linear));
	director.Advance(world, 0.0f);
	ExpectPosition(director.Frame().state, 5.0f, 0.0f, 0.0f);
	EXPECT_TRUE(director.IsBlending());
	director.Advance(world, 0.5f);
	ExpectPosition(director.Frame().state, 2.5f, 0.0f, 0.0f);
	EXPECT_EQ(director.Frame().cameraCutSerial, serial);
	director.Advance(world, 0.5f);
	ExpectPosition(director.Frame().state, 0.0f, 0.0f, 0.0f);
	EXPECT_FALSE(director.IsBlending());
}

TEST(CameraDirectorTest, OutgoingIsLiveWhileSourceExistsAndFreezesWhenItDisappears)
{
	World world{};
	const EntityHandle a{ MakeCamera(world, "A", Vector3f{ 0.0f, 0.0f, 0.0f }) };
	const EntityHandle b{ MakeCamera(world, "B", Vector3f{ 10.0f, 0.0f, 0.0f }) };
	CameraDirector director{};
	director.Advance(world, 0.016f);

	director.SetTarget(b, CameraTransitionSpec::Blend(1.0f, CameraBlendCurve::Linear));
	MoveEntity(world, a, Vector3f{ 2.0f, 0.0f, 0.0f }); // 出側が動く
	director.Advance(world, 0.5f);
	ExpectPosition(director.Frame().state, 6.0f, 0.0f, 0.0f); // (2 + 10) / 2

	world.DestroyEntity(a);
	world.FlushPendingDestroys();
	director.Advance(world, 0.25f); // 出側消失 → 最後の値(x=2)で凍結して継続。alpha=0.75
	ExpectPosition(director.Frame().state, 8.0f, 0.0f, 0.0f); // 2 + (10-2)*0.75
	EXPECT_TRUE(director.IsBlending());
	director.Advance(world, 0.25f);
	ExpectPosition(director.Frame().state, 10.0f, 0.0f, 0.0f);
	EXPECT_FALSE(director.IsBlending());
}

TEST(CameraDirectorTest, IncomingLostFallsBackToAutoWithCut)
{
	World world{};
	const EntityHandle a{ MakeCamera(world, "A", Vector3f{ 0.0f, 0.0f, 0.0f }) };
	const EntityHandle b{ MakeCamera(world, "B", Vector3f{ 10.0f, 0.0f, 0.0f }) };
	CameraDirector director{};
	director.SetTarget(b, CameraTransitionSpec::Cut());
	director.Advance(world, 0.016f);
	EXPECT_TRUE(director.Current() == b);
	const uint32_t serial{ director.Frame().cameraCutSerial };

	world.DestroyEntity(b);
	world.FlushPendingDestroys();
	director.Advance(world, 0.016f);
	EXPECT_TRUE(director.Current() == a); // 自動へ降格(ターゲット指定は残るが解決不能)
	EXPECT_TRUE(director.HasTarget());
	ExpectPosition(director.Frame().state, 0.0f, 0.0f, 0.0f);
	EXPECT_EQ(director.Frame().cameraCutSerial, serial + 1u);
	EXPECT_FALSE(director.IsBlending());
}

TEST(CameraDirectorTest, OverrideBeatsTargetAndClearingReturnsAutomatically)
{
	World world{};
	const EntityHandle a{ MakeCamera(world, "A", Vector3f{ 0.0f, 0.0f, 0.0f }) };
	const EntityHandle cine{ MakeCamera(world, "Cine", Vector3f{ 0.0f, 0.0f, 20.0f }) };
	CameraDirector director{};
	director.SetTarget(a, CameraTransitionSpec::Cut());
	director.Advance(world, 0.016f);
	const uint32_t serial{ director.Frame().cameraCutSerial };

	director.SetOverride(cine, CameraTransitionSpec::Blend(0.5f, CameraBlendCurve::Linear));
	director.Advance(world, 0.25f);
	EXPECT_TRUE(director.HasOverride());
	EXPECT_TRUE(director.Current() == cine);
	ExpectPosition(director.Frame().state, 0.0f, 0.0f, 10.0f);
	director.Advance(world, 0.25f);
	ExpectPosition(director.Frame().state, 0.0f, 0.0f, 20.0f);
	EXPECT_EQ(director.Frame().cameraCutSerial, serial);

	// Sequence のカット区間終了 = override 解除。復元処理なしでターゲット(A)へ自動で戻る。
	director.ClearOverride(CameraTransitionSpec::Cut());
	director.Advance(world, 0.016f);
	EXPECT_FALSE(director.HasOverride());
	EXPECT_TRUE(director.Current() == a);
	ExpectPosition(director.Frame().state, 0.0f, 0.0f, 0.0f);
	EXPECT_EQ(director.Frame().cameraCutSerial, serial + 1u);
}

TEST(CameraDirectorTest, ExplicitCutDropsBlendAndAdvancesSerial)
{
	World world{};
	(void)MakeCamera(world, "A", Vector3f{ 0.0f, 0.0f, 0.0f });
	const EntityHandle b{ MakeCamera(world, "B", Vector3f{ 10.0f, 0.0f, 0.0f }) };
	CameraDirector director{};
	director.Advance(world, 0.016f);
	const uint32_t serial{ director.Frame().cameraCutSerial };

	director.SetTarget(b, CameraTransitionSpec::Blend(1.0f, CameraBlendCurve::Linear));
	director.Advance(world, 0.5f);
	EXPECT_TRUE(director.IsBlending());
	director.Cut();
	director.Advance(world, 0.0f);
	EXPECT_FALSE(director.IsBlending());
	ExpectPosition(director.Frame().state, 10.0f, 0.0f, 0.0f);
	EXPECT_EQ(director.Frame().cameraCutSerial, serial + 1u);
}

TEST(CameraDirectorTest, ProjectionAndOrthographicLensComeFromCameraNotFallback)
{
	World world{};
	const EntityHandle perspective{ MakeCamera(world, "Perspective", Vector3f{ 0.0f, 0.0f, 0.0f }) };
	const EntityHandle orthographic{ MakeCamera(world, "Orthographic", Vector3f{ 0.0f, 40.0f, 0.0f }) };
	{
		CameraComponent* const camera{ world.GetEntity(orthographic)->FindComponentByType<CameraComponent>() };
		camera->SetProjection(CameraProjection::Orthographic);
		camera->SetOrthographicHeight(12.0f);
		camera->SetOrthographicNearPlane(-5.0f);
		camera->SetOrthographicFarPlane(60.0f);
	}

	// fallback が正射影(エディタの従ビューから Play)でも、透視のカメラは透視で映す。
	CameraState fallback{ MakeFallback() };
	fallback.projection = CameraProjection::Orthographic;
	fallback.orthoHalfHeight = 3.0f;
	CameraDirector director{};
	director.SetFallback(fallback);
	director.Advance(world, 0.016f); // 自動 = 最初のカメラ(透視)
	ASSERT_TRUE(director.Current() == perspective);
	EXPECT_EQ(director.Frame().state.projection, CameraProjection::Perspective);
	EXPECT_NEAR(director.Frame().state.nearPlane, 0.25f, 1e-6f); // 透視の near は fallback から

	director.SetTarget(orthographic, CameraTransitionSpec::Cut());
	director.Advance(world, 0.016f);
	const CameraState& state{ director.Frame().state };
	EXPECT_EQ(state.projection, CameraProjection::Orthographic);
	EXPECT_FLOAT_EQ(state.orthoHalfHeight, 6.0f); // 全体の高さ 12 → 半高 6
	EXPECT_FLOAT_EQ(state.nearPlane, -5.0f);
	EXPECT_FLOAT_EQ(state.farPlane, 60.0f);
}

TEST(CameraDirectorTest, BlendAcrossProjectionsBecomesCut)
{
	World world{};
	(void)MakeCamera(world, "Perspective", Vector3f{ 0.0f, 0.0f, 0.0f });
	const EntityHandle orthographic{ MakeCamera(world, "Orthographic", Vector3f{ 10.0f, 0.0f, 0.0f }) };
	world.GetEntity(orthographic)->FindComponentByType<CameraComponent>()->SetProjection(CameraProjection::Orthographic);
	CameraDirector director{};
	director.Advance(world, 0.016f);
	const uint32_t serial{ director.Frame().cameraCutSerial };

	// 投影の種類をまたぐブレンドは対応外 = 頼まれてもその場でカット(途中の値を作らない)。
	director.SetTarget(orthographic, CameraTransitionSpec::Blend(1.0f, CameraBlendCurve::Linear));
	director.Advance(world, 0.5f);
	EXPECT_FALSE(director.IsBlending());
	ExpectPosition(director.Frame().state, 10.0f, 0.0f, 0.0f);
	EXPECT_EQ(director.Frame().state.projection, CameraProjection::Orthographic);
	EXPECT_EQ(director.Frame().cameraCutSerial, serial + 1u);

	director.Advance(world, 0.5f);
	EXPECT_EQ(director.Frame().cameraCutSerial, serial + 1u); // 変わらなければ進めない
}

TEST(CameraDirectorTest, ProjectionChangeOnSameCameraAdvancesSerialOnce)
{
	World world{};
	const EntityHandle camera{ MakeCamera(world, "Cam", Vector3f{ 0.0f, 0.0f, 0.0f }) };
	CameraDirector director{};
	director.Advance(world, 0.016f);
	const uint32_t serial{ director.Frame().cameraCutSerial };

	world.GetEntity(camera)->FindComponentByType<CameraComponent>()->SetProjection(CameraProjection::Orthographic);
	director.Advance(world, 0.016f);
	EXPECT_EQ(director.Frame().state.projection, CameraProjection::Orthographic);
	EXPECT_EQ(director.Frame().cameraCutSerial, serial + 1u); // 深度・速度の意味が変わる = 履歴を切る
	director.Advance(world, 0.016f);
	EXPECT_EQ(director.Frame().cameraCutSerial, serial + 1u);
}

TEST(CameraDirectorTest, OutgoingProjectionChangeMidBlendCutsAndAdvancesSerial)
{
	World world{};
	const EntityHandle a{ MakeCamera(world, "A", Vector3f{ 0.0f, 0.0f, 0.0f }) };
	const EntityHandle b{ MakeCamera(world, "B", Vector3f{ 10.0f, 0.0f, 0.0f }) };
	CameraDirector director{};
	director.Advance(world, 0.016f);
	const uint32_t serial{ director.Frame().cameraCutSerial };

	director.SetTarget(b, CameraTransitionSpec::Blend(1.0f, CameraBlendCurve::Linear));
	director.Advance(world, 0.5f);
	ASSERT_TRUE(director.IsBlending());
	ASSERT_EQ(director.Frame().cameraCutSerial, serial);

	// 出側だけが正射影になる = 出力の投影(入側 = 透視)は変わらないが、視点は x=5 → 10 へ飛ぶ。
	world.GetEntity(a)->FindComponentByType<CameraComponent>()->SetProjection(CameraProjection::Orthographic);
	director.Advance(world, 0.1f);
	EXPECT_FALSE(director.IsBlending());
	ExpectPosition(director.Frame().state, 10.0f, 0.0f, 0.0f);
	EXPECT_EQ(director.Frame().state.projection, CameraProjection::Perspective);
	EXPECT_EQ(director.Frame().cameraCutSerial, serial + 1u);
}

TEST(CameraDirectorTest, ExplicitCutWithProjectionChangeAdvancesSerialOnce)
{
	World world{};
	const EntityHandle camera{ MakeCamera(world, "Cam", Vector3f{ 0.0f, 0.0f, 0.0f }) };
	CameraDirector director{};
	director.Advance(world, 0.016f);
	const uint32_t serial{ director.Frame().cameraCutSerial };

	world.GetEntity(camera)->FindComponentByType<CameraComponent>()->SetProjection(CameraProjection::Orthographic);
	director.Cut(); // 同じフレームの明示 Cut と投影の変化 = 不連続は 1 つ
	director.Advance(world, 0.016f);
	EXPECT_EQ(director.Frame().cameraCutSerial, serial + 1u);
}

namespace
{
	// view 空間で前方 distance(z_view = -distance)の点の reverse-Z 深度(正射影は w=1)。
	float OrthoDepthAt(const RenderView& view, const float distance)
	{
		const Vector4f clip{ view.GetViewToClip() * Vector4f{ 0.0f, 0.0f, -distance, 1.0f } };
		return clip.GetZ() / clip.GetW();
	}
}

TEST(RenderViewBuilderTest, OrthographicUsesCameraDepthRangeWhenFarIsSet)
{
	CameraState camera{};
	camera.projection = CameraProjection::Orthographic;
	camera.orthoHalfHeight = 6.0f;
	camera.nearPlane = 0.5f;
	camera.farPlane = 100.0f;
	const RenderView view{ BuildRenderView(camera, 200, 100) };
	ASSERT_TRUE(view.IsOrthographic());
	EXPECT_NEAR(OrthoDepthAt(view, 0.5f), 1.0f, 1e-5f);   // near = 1(reverse-Z)
	EXPECT_NEAR(OrthoDepthAt(view, 100.0f), 0.0f, 1e-5f); // far = 0
	// 縦は半高 6 = 画面の上端、横は縦横比 2 で半幅 12。
	const Vector4f corner{ view.GetViewToClip() * Vector4f{ 12.0f, 6.0f, -10.0f, 1.0f } };
	EXPECT_NEAR(corner.GetX(), 1.0f, 1e-5f);
	EXPECT_NEAR(corner.GetY(), 1.0f, 1e-5f);
	EXPECT_FLOAT_EQ(view.GetNearPlane(), 0.5f);

	// near は負でもよい(カメラ平面の背後も映す)。距離として読む NearPlane は 0 で止める。
	camera.nearPlane = -10.0f;
	const RenderView behind{ BuildRenderView(camera, 200, 100) };
	EXPECT_NEAR(OrthoDepthAt(behind, -10.0f), 1.0f, 1e-5f);
	EXPECT_FLOAT_EQ(behind.GetNearPlane(), 0.0f);

	// 範囲が成り立たない値でも行列は有限(最小の幅へ寄せる)。
	camera.nearPlane = 5.0f;
	camera.farPlane = 1.0f;
	const RenderView inverted{ BuildRenderView(camera, 200, 100) };
	EXPECT_TRUE(std::isfinite(OrthoDepthAt(inverted, 5.0f)));
	EXPECT_NEAR(OrthoDepthAt(inverted, 5.0f), 1.0f, 1e-3f);

	// 大きな near では最小の幅が丸めで消える(1e5 + 1e-3 == 1e5)。それでも幅は正・行列は有限。
	camera.nearPlane = 1.0e5f;
	camera.farPlane = 1.0e3f;
	const RenderView largeNear{ BuildRenderView(camera, 200, 100) };
	const Matrix44f& m{ largeNear.GetViewToClip() };
	for (int32_t column{ 0 }; column < 4; ++column)
	{
		const Vector4f c{ m.GetColumn(column) };
		EXPECT_TRUE(std::isfinite(c.GetX()) && std::isfinite(c.GetY()) && std::isfinite(c.GetZ()) && std::isfinite(c.GetW()))
			<< "column " << column;
	}
	EXPECT_NEAR(OrthoDepthAt(largeNear, 1.0e5f), 1.0f, 1e-3f);
}

TEST(RenderViewBuilderTest, OrthographicWithoutFarKeepsSymmetricEditorRange)
{
	// エディタの従ビュー(farPlane=0): カメラ平面の背後も描く(near は far と対称に負)。
	CameraState camera{};
	camera.projection = CameraProjection::Orthographic;
	camera.nearPlane = 0.1f;
	const RenderView view{ BuildRenderView(camera, 100, 100) };
	const float behind{ OrthoDepthAt(view, -50.0f) };
	const float ahead{ OrthoDepthAt(view, 50.0f) };
	EXPECT_GT(behind, 0.0f);
	EXPECT_LT(behind, 1.0f);
	EXPECT_GT(ahead, 0.0f);
	EXPECT_LT(ahead, behind); // reverse-Z: 遠いほど小さい
	EXPECT_NEAR(OrthoDepthAt(view, 0.0f), 0.5f, 1e-5f);
}

TEST(CameraTransitionTest, CurvesHitEndpointsAndStayMonotonic)
{
	for (const CameraBlendCurve curve : { CameraBlendCurve::Linear, CameraBlendCurve::SmoothStep, CameraBlendCurve::EaseIn, CameraBlendCurve::EaseOut })
	{
		EXPECT_FLOAT_EQ(EvaluateCameraBlendCurve(curve, 0.0f), 0.0f);
		EXPECT_FLOAT_EQ(EvaluateCameraBlendCurve(curve, 1.0f), 1.0f);
		EXPECT_FLOAT_EQ(EvaluateCameraBlendCurve(curve, -1.0f), 0.0f); // クランプ
		EXPECT_FLOAT_EQ(EvaluateCameraBlendCurve(curve, 2.0f), 1.0f);
		float previous{ 0.0f };
		for (int i{ 1 }; i <= 20; ++i)
		{
			const float value{ EvaluateCameraBlendCurve(curve, static_cast<float>(i) / 20.0f) };
			EXPECT_GE(value, previous);
			EXPECT_LE(value, 1.0f);
			previous = value;
		}
	}
	EXPECT_FLOAT_EQ(EvaluateCameraBlendCurve(CameraBlendCurve::SmoothStep, 0.5f), 0.5f);
	EXPECT_LT(EvaluateCameraBlendCurve(CameraBlendCurve::EaseIn, 0.5f), 0.5f);
	EXPECT_GT(EvaluateCameraBlendCurve(CameraBlendCurve::EaseOut, 0.5f), 0.5f);
}

TEST(CameraTransitionTest, BlendCameraStatesInterpolatesPoseAndTakesDiscreteValuesFromIncoming)
{
	CameraState from{};
	from.position = Vector3f{ 0.0f, 0.0f, 0.0f };
	from.rotation = Quaternion::Identity;
	from.fovYRadians = 1.0f;
	from.projection = CameraProjection::Perspective;
	from.sourceEntityRaw = 1;
	CameraState to{};
	to.position = Vector3f{ 4.0f, 0.0f, 0.0f };
	to.rotation = Quaternion::FromRotationY(Math::DegreesToRadians(90.0f));
	to.fovYRadians = 2.0f;
	to.projection = CameraProjection::Orthographic;
	to.orthoHalfHeight = 6.0f;
	to.sourceEntityRaw = 2;

	const CameraState start{ BlendCameraStates(from, to, 0.0f) };
	ExpectPosition(start, 0.0f, 0.0f, 0.0f);
	EXPECT_NEAR(start.rotation.GetW(), 1.0f, 1e-5f);
	EXPECT_FLOAT_EQ(start.fovYRadians, 1.0f);

	const CameraState end{ BlendCameraStates(from, to, 1.0f) };
	ExpectPosition(end, 4.0f, 0.0f, 0.0f);
	EXPECT_NEAR(std::abs(end.rotation.Dot(to.rotation)), 1.0f, 1e-5f); // 同じ回転
	EXPECT_FLOAT_EQ(end.fovYRadians, 2.0f);

	const CameraState half{ BlendCameraStates(from, to, 0.5f) };
	ExpectPosition(half, 2.0f, 0.0f, 0.0f);
	EXPECT_FLOAT_EQ(half.fovYRadians, 1.5f);
	// 中間の回転は 45 度(nlerp は最短経路。正規化済み)。
	const Vector3f forward{ half.rotation.RotateVector(Vector3f{ 0.0f, 0.0f, -1.0f }) };
	EXPECT_NEAR(forward.GetX(), -std::sqrt(0.5f), 1e-4f);
	EXPECT_NEAR(forward.GetZ(), -std::sqrt(0.5f), 1e-4f);
	EXPECT_NEAR(half.rotation.Dot(half.rotation), 1.0f, 1e-5f);
	// 離散値は入側から(補間しない)。
	EXPECT_EQ(half.projection, CameraProjection::Orthographic);
	EXPECT_EQ(half.sourceEntityRaw, 2u);
}

TEST(ViewportContextTest, ConsumesCameraCutOncePerSerialChange)
{
	ViewportContext context{};
	const uint32_t epoch0{ context.History().epoch };
	context.ConsumeCameraCut(0);
	EXPECT_EQ(context.History().epoch, epoch0); // 初期値 0 と同じ = 何もしない
	context.ConsumeCameraCut(1);
	EXPECT_EQ(context.History().epoch, epoch0 + 1u);
	context.ConsumeCameraCut(1);
	EXPECT_EQ(context.History().epoch, epoch0 + 1u); // 同じ番号の再通知は無視
	context.ConsumeCameraCut(2);
	EXPECT_EQ(context.History().epoch, epoch0 + 2u);
}

namespace
{
	/** 視点と不連続番号だけを持つテスト用の client。 */
	class StubViewClient final : public IViewportClient
	{
	public:
		[[nodiscard]] CameraState& Camera() override { return camera; }
		[[nodiscard]] const CameraState& Camera() const override { return camera; }
		[[nodiscard]] uint32_t CameraCutSerial() const override { return serial; }
		[[nodiscard]] ViewportId Viewport() const override { return viewport; }
		void SetViewport(const ViewportId id) override { viewport = id; }

		CameraState camera{};
		uint32_t serial{ 0 };
		ViewportId viewport{ ViewportId::invalid() };
	};
}

// 視点の持ち主は client。viewport は「視点を答える client」を覚えるだけで、視点の値も値へのポインタも持たない。
TEST(ViewportContextTest, AsksItsViewClientForTheCamera)
{
	// フレーム駆動側(ExtractFrame)が viewport ごとに行う手順: client に番号を聞いて、viewport に消費させる。
	const auto consumeCameraCut = [](ViewportContext& target)
	{
		if (const IViewportClient* const viewClient{ target.ViewClient() })
		{
			target.ConsumeCameraCut(viewClient->CameraCutSerial());
		}
	};

	ViewportContext context{};
	EXPECT_EQ(context.Camera(), nullptr) << "client が無い = 視点なし";
	EXPECT_EQ(context.ViewClient(), nullptr);
	const uint32_t epoch0{ context.History().epoch };

	StubViewClient client{};
	client.camera.position = Vector3f{ 1.0f, 2.0f, 3.0f };
	context.SetViewClient(&client);
	ASSERT_NE(context.Camera(), nullptr);
	EXPECT_FLOAT_EQ(context.Camera()->position.GetX(), 1.0f);

	// client が視点を動かせば、viewport へ写し直さなくても、聞いた時の値が返る(写しを持っていない)。
	client.camera.position = Vector3f{ 7.0f, 2.0f, 3.0f };
	EXPECT_FLOAT_EQ(context.Camera()->position.GetX(), 7.0f);

	// カメラカットの番号も同じ client に聞く。変わった時に一度だけ履歴を切る。
	consumeCameraCut(context);
	EXPECT_EQ(context.History().epoch, epoch0) << "番号が変わっていない";
	client.serial = 1;
	consumeCameraCut(context);
	consumeCameraCut(context);
	EXPECT_EQ(context.History().epoch, epoch0 + 1u) << "同じ番号では 2 回切らない";

	// 1 つの client を 2 つの viewport が指してよい。どちらも同じ視点を返し、カメラカットは各自で一度ずつ切る。
	ViewportContext second{};
	const uint32_t secondEpoch0{ second.History().epoch };
	second.SetViewClient(&client);
	EXPECT_EQ(second.Camera(), context.Camera());
	consumeCameraCut(second);
	EXPECT_EQ(second.History().epoch, secondEpoch0 + 1u);
	EXPECT_EQ(context.History().epoch, epoch0 + 1u);

	// 視点の主の付け替え(play / stop): 別の client を指せば、視点も番号もその client の物になる。
	StubViewClient other{};
	other.camera.position = Vector3f{ -5.0f, 0.0f, 0.0f };
	other.serial = 9;
	context.SetViewClient(&other);
	EXPECT_FLOAT_EQ(context.Camera()->position.GetX(), -5.0f);
	consumeCameraCut(context);
	EXPECT_EQ(context.History().epoch, epoch0 + 2u);

	context.SetViewClient(nullptr);
	EXPECT_EQ(context.Camera(), nullptr);
}

TEST(GameViewportClientTest, ReadsDirectorFrameFromWorldCameraAttachment)
{
	World world{};
	world.Subsystems().Register<WorldCameraAttachment>();
	ASSERT_TRUE(world.Subsystems().Initialize());
	const EntityHandle camera{ MakeCamera(world, "Cam", Vector3f{ 3.0f, 4.0f, 5.0f }, 70.0f) };

	GameViewportClient client{};
	CameraState fallback{ MakeFallback() };
	client.SetWorld(&world);
	client.SetFallbackCamera(fallback);
	EXPECT_FALSE(client.HasActiveCamera());
	ExpectPosition(client.Camera(), 1.0f, 2.0f, 3.0f); // LateUpdate 前は fallback
	ASSERT_NE(client.Director(), nullptr);
	EXPECT_EQ(client.Director(), &world.Subsystems().Get<WorldCameraAttachment>()->MainDirector());

	client.LateUpdate(0.016f);
	EXPECT_TRUE(client.HasActiveCamera());
	ExpectPosition(client.Camera(), 3.0f, 4.0f, 5.0f);
	EXPECT_NEAR(client.Camera().fovYRadians, Math::DegreesToRadians(70.0f), 1e-5f);
	EXPECT_NEAR(client.Camera().nearPlane, 0.25f, 1e-6f); // fallback の near を引き継ぐ
	EXPECT_EQ(client.CameraCutSerial(), 1u);   // 最初の source 出現 = カット
	EXPECT_EQ(client.Camera().sourceEntityRaw, static_cast<uint64_t>(camera));

	// 添付の無い World(ヘッドレス)では fallback のまま・不連続も申告しない。
	World bare{};
	GameViewportClient bareClient{};
	bareClient.SetWorld(&bare);
	bareClient.SetFallbackCamera(fallback);
	bareClient.LateUpdate(0.016f);
	EXPECT_FALSE(bareClient.HasActiveCamera());
	EXPECT_EQ(bareClient.Director(), nullptr);
	ExpectPosition(bareClient.Camera(), 1.0f, 2.0f, 3.0f);
	EXPECT_EQ(bareClient.CameraCutSerial(), 0u);

	world.Subsystems().Deinitialize();
}
