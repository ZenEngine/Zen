#include <ZnEngine/Components/SplineComponent.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Spline/SplineCurve.h>

#include <gtest/gtest.h>

#include <cmath>
#include <cstddef>
#include <vector>

// スプラインの評価器(SplineCurve)とコンポーネント(SplineComponent)の契約:
//  - 区間の形は始点の種類で決まる(Linear = 直線 / Constant = 留まる / それ以外 = Hermite)
//  - Auto の接線は Catmull-Rom(開いた端は隣への差)= 2 点の Auto は等速の直線
//  - 弧長表 + Newton で距離 ⇔ キーが往復する / 円弧の近似の長さが解析値に合う
//  - World 空間の問い合わせはエンティティの TRS を合成する
//  - reflection 経由の書き込み(setter を通らない)でも評価用の曲線は古いまま残らない
namespace zen::test
{
	namespace
	{
		constexpr float kEps{ 1.0e-4f };

		SplinePoint MakePoint(const Vector3f& position, SplinePointType type = SplinePointType::Auto,
			const Vector3f& arrive = Vector3f{ 0.0f, 0.0f, 0.0f }, const Vector3f& leave = Vector3f{ 0.0f, 0.0f, 0.0f })
		{
			SplinePoint point{};
			point.position = position;
			point.type = type;
			point.arriveTangent = arrive;
			point.leaveTangent = leave;
			return point;
		}

		void ExpectNear(const Vector3f& actual, const Vector3f& expected, const float tolerance = kEps)
		{
			EXPECT_NEAR(actual.GetX(), expected.GetX(), tolerance);
			EXPECT_NEAR(actual.GetY(), expected.GetY(), tolerance);
			EXPECT_NEAR(actual.GetZ(), expected.GetZ(), tolerance);
		}

		SplineCurve Build(const std::vector<SplinePoint>& points, const bool closed = false)
		{
			SplineCurve curve{};
			curve.Build(Span<const SplinePoint>{ points.data(), points.size() }, closed);
			return curve;
		}

		TEST(SplineCurveTest, TwoAutoPointsAreAUniformStraightLine)
		{
			const SplineCurve curve{ Build({ MakePoint({ 0.0f, 0.0f, 0.0f }), MakePoint({ 4.0f, 0.0f, 0.0f }) }) };
			ASSERT_EQ(curve.NumSegments(), 1u);
			EXPECT_FLOAT_EQ(curve.GetMaxInputKey(), 1.0f);
			ExpectNear(curve.GetPositionAtKey(0.5f), Vector3f{ 2.0f, 0.0f, 0.0f });
			ExpectNear(curve.GetTangentAtKey(0.25f), Vector3f{ 4.0f, 0.0f, 0.0f });
			EXPECT_NEAR(curve.GetLength(), 4.0f, kEps);
			EXPECT_NEAR(curve.GetKeyAtDistance(1.0f), 0.25f, kEps);
			EXPECT_NEAR(curve.GetDistanceAtKey(0.75f), 3.0f, kEps);
			// 範囲外のキーはクランプ。
			ExpectNear(curve.GetPositionAtKey(-1.0f), Vector3f{ 0.0f, 0.0f, 0.0f });
			ExpectNear(curve.GetPositionAtKey(5.0f), Vector3f{ 4.0f, 0.0f, 0.0f });
		}

		TEST(SplineCurveTest, EmptyAndSinglePointCurvesAreDegenerateButSafe)
		{
			const SplineCurve empty{ Build({}) };
			EXPECT_EQ(empty.NumSegments(), 0u);
			EXPECT_FLOAT_EQ(empty.GetLength(), 0.0f);
			ExpectNear(empty.GetPositionAtKey(0.5f), Vector3f{ 0.0f, 0.0f, 0.0f });
			EXPECT_FLOAT_EQ(empty.GetKeyAtDistance(1.0f), 0.0f);

			const SplineCurve single{ Build({ MakePoint({ 1.0f, 2.0f, 3.0f }) }) };
			EXPECT_EQ(single.NumSegments(), 0u);
			ExpectNear(single.GetPositionAtKey(0.7f), Vector3f{ 1.0f, 2.0f, 3.0f });
			ExpectNear(single.GetTangentAtKey(0.7f), Vector3f{ 0.0f, 0.0f, 0.0f });
			EXPECT_FLOAT_EQ(single.FindNearestKey(Vector3f{ 9.0f, 9.0f, 9.0f }), 0.0f);
		}

		TEST(SplineCurveTest, LinearSegmentsAndClosedLoopHaveExactLengths)
		{
			// 1m 四方の正方形(Linear)。開いた曲線は 3 辺、閉じると 4 辺目(最後 → 最初)が足される。
			const std::vector<SplinePoint> square{
				MakePoint({ 0.0f, 0.0f, 0.0f }, SplinePointType::Linear),
				MakePoint({ 1.0f, 0.0f, 0.0f }, SplinePointType::Linear),
				MakePoint({ 1.0f, 0.0f, 1.0f }, SplinePointType::Linear),
				MakePoint({ 0.0f, 0.0f, 1.0f }, SplinePointType::Linear) };
			const SplineCurve open{ Build(square) };
			EXPECT_EQ(open.NumSegments(), 3u);
			EXPECT_NEAR(open.GetLength(), 3.0f, kEps);
			EXPECT_NEAR(open.GetDistanceAtPoint(2), 2.0f, kEps);

			const SplineCurve closed{ Build(square, true) };
			EXPECT_EQ(closed.NumSegments(), 4u);
			EXPECT_FLOAT_EQ(closed.GetMaxInputKey(), 4.0f);
			EXPECT_NEAR(closed.GetLength(), 4.0f, kEps);
			ExpectNear(closed.GetPositionAtKey(3.5f), Vector3f{ 0.0f, 0.0f, 0.5f });
			ExpectNear(closed.GetPositionAtKey(4.0f), Vector3f{ 0.0f, 0.0f, 0.0f }); // 終端 = 始点へ戻る
		}

		TEST(SplineCurveTest, ConstantSegmentHoldsThenJumps)
		{
			const SplineCurve curve{ Build({
				MakePoint({ 0.0f, 0.0f, 0.0f }, SplinePointType::Constant),
				MakePoint({ 2.0f, 0.0f, 0.0f }, SplinePointType::Linear),
				MakePoint({ 3.0f, 0.0f, 0.0f }) }) };
			ExpectNear(curve.GetPositionAtKey(0.5f), Vector3f{ 0.0f, 0.0f, 0.0f });
			ExpectNear(curve.GetPositionAtKey(1.0f), Vector3f{ 2.0f, 0.0f, 0.0f });
			// Constant 区間は長さ 0 = 距離は次の区間から数える。
			EXPECT_NEAR(curve.GetLength(), 1.0f, kEps);
			EXPECT_NEAR(curve.GetKeyAtDistance(0.5f), 1.5f, kEps);
		}

		TEST(SplineCurveTest, HermiteQuarterCircleLengthMatchesArc)
		{
			// 半径 1 の 1/4 円を 3 次で近似する定番の接線長(ベジエの 0.5523 × 3)。
			constexpr float kHandle{ 0.5522847f * 3.0f };
			const SplineCurve curve{ Build({
				MakePoint({ 1.0f, 0.0f, 0.0f }, SplinePointType::CurveBreak, {}, { 0.0f, kHandle, 0.0f }),
				MakePoint({ 0.0f, 1.0f, 0.0f }, SplinePointType::CurveBreak, { -kHandle, 0.0f, 0.0f }, {}) }) };
			constexpr float kQuarterArc{ 1.5707963f };
			EXPECT_NEAR(curve.GetLength(), kQuarterArc, 1.0e-3f);
			// 中点はほぼ円周上(近似誤差は 3e-4 程度)。
			const Vector3f mid{ curve.GetPositionAtKey(curve.GetKeyAtDistance(curve.GetLength() * 0.5f)) };
			EXPECT_NEAR(mid.Length(), 1.0f, 1.0e-3f);
			EXPECT_NEAR(mid.GetX(), mid.GetY(), 1.0e-3f); // 45 度
		}

		TEST(SplineCurveTest, DistanceAndKeyRoundTripOnCurvedSpline)
		{
			const SplineCurve curve{ Build({
				MakePoint({ 0.0f, 0.0f, 0.0f }),
				MakePoint({ 3.0f, 1.0f, 2.0f }),
				MakePoint({ 5.0f, -1.0f, 6.0f }),
				MakePoint({ 9.0f, 0.0f, 7.0f }) }) };
			ASSERT_GT(curve.GetLength(), 0.0f);
			for (int32_t i{ 0 }; i <= 20; ++i)
			{
				const float distance{ curve.GetLength() * static_cast<float>(i) / 20.0f };
				const float key{ curve.GetKeyAtDistance(distance) };
				EXPECT_NEAR(curve.GetDistanceAtKey(key), distance, 2.0e-3f) << "i=" << i;
			}
			// 点の位置での距離は累積表の値と一致する。
			EXPECT_NEAR(curve.GetDistanceAtKey(2.0f), curve.GetDistanceAtPoint(2), 1.0e-4f);
		}

		TEST(SplineCurveTest, AutoTangentsAreCatmullRom)
		{
			const SplineCurve curve{ Build({
				MakePoint({ 0.0f, 0.0f, 0.0f }),
				MakePoint({ 2.0f, 2.0f, 0.0f }),
				MakePoint({ 4.0f, 0.0f, 0.0f }) }) };
			ExpectNear(curve.GetLeaveTangentAtPoint(1), Vector3f{ 2.0f, 0.0f, 0.0f });  // (P2 - P0) / 2
			ExpectNear(curve.GetArriveTangentAtPoint(1), Vector3f{ 2.0f, 0.0f, 0.0f });
			ExpectNear(curve.GetLeaveTangentAtPoint(0), Vector3f{ 2.0f, 2.0f, 0.0f });  // 開いた端 = P1 - P0
			ExpectNear(curve.GetArriveTangentAtPoint(2), Vector3f{ 2.0f, -2.0f, 0.0f }); // P2 - P1
			// 通過点(曲線は制御点を通る)。
			ExpectNear(curve.GetPositionAtKey(1.0f), Vector3f{ 2.0f, 2.0f, 0.0f });
		}

		TEST(SplineCurveTest, CurveTypeMirrorsLeaveTangentAndBreakKeepsBoth)
		{
			const SplineCurve curve{ Build({
				MakePoint({ 0.0f, 0.0f, 0.0f }, SplinePointType::Curve, { 9.0f, 9.0f, 9.0f }, { 1.0f, 0.0f, 0.0f }),
				MakePoint({ 1.0f, 0.0f, 0.0f }, SplinePointType::CurveBreak, { 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }) }) };
			ExpectNear(curve.GetArriveTangentAtPoint(0), Vector3f{ 1.0f, 0.0f, 0.0f }); // Curve: 入 = 出
			ExpectNear(curve.GetArriveTangentAtPoint(1), Vector3f{ 0.0f, 1.0f, 0.0f }); // CurveBreak: そのまま
			ExpectNear(curve.GetLeaveTangentAtPoint(1), Vector3f{ 0.0f, 0.0f, 1.0f });
		}

		TEST(SplineCurveTest, FindNearestKeyProjectsOntoCurve)
		{
			const SplineCurve curve{ Build({
				MakePoint({ 0.0f, 0.0f, 0.0f }, SplinePointType::Linear),
				MakePoint({ 10.0f, 0.0f, 0.0f }, SplinePointType::Linear),
				MakePoint({ 10.0f, 0.0f, 10.0f }) }) };
			EXPECT_NEAR(curve.FindNearestKey(Vector3f{ 3.7f, 5.0f, -1.0f }), 0.37f, 1.0e-3f);
			EXPECT_NEAR(curve.FindNearestKey(Vector3f{ 12.0f, 0.0f, 4.0f }), 1.4f, 1.0e-3f);
			// 角(点 1)の近く: 両側の区間を見て近い方を返す。
			ExpectNear(curve.GetPositionAtKey(curve.FindNearestKey(Vector3f{ 11.0f, 0.0f, -1.0f })), Vector3f{ 10.0f, 0.0f, 0.0f }, 1.0e-3f);
		}

		//------------------------------------------------------------------
		// SplineComponent
		//------------------------------------------------------------------

		struct SplineEntity final
		{
			EntityHandle id{};
			TransformComponent* transform{ nullptr };
			SplineComponent* spline{ nullptr };
		};

		SplineEntity MakeSplineEntity(World& world, const Vector3f& translation, const Quaternion& rotation,
			const Vector3f& scale)
		{
			SplineEntity result{};
			result.id = world.CreateEntity("Spline");
			Entity* entity{ world.GetEntity(result.id) };
			result.transform = new TransformComponent{};
			result.transform->SetLocalTransform(translation, rotation, scale);
			entity->AddComponent(result.transform);
			result.spline = new SplineComponent{};
			entity->AddComponent(result.spline);
			return result;
		}

		TEST(SplineComponentTest, DefaultIsAFourMeterLineAlongX)
		{
			const SplineComponent spline{};
			ASSERT_EQ(spline.NumPoints(), 2u);
			EXPECT_FALSE(spline.IsClosedLoop());
			EXPECT_NEAR(spline.GetLength(), 4.0f, kEps);
			ExpectNear(spline.GetDirectionAtKey(0.5f), Vector3f{ 1.0f, 0.0f, 0.0f });
		}

		TEST(SplineComponentTest, EditingApiRebuildsTheCurve)
		{
			SplineComponent spline{};
			spline.AddPoint(MakePoint({ 4.0f, 0.0f, 4.0f }, SplinePointType::Linear));
			EXPECT_EQ(spline.NumPoints(), 3u);
			const float before{ spline.GetLength() };
			spline.SetPointPosition(2, Vector3f{ 4.0f, 0.0f, 8.0f });
			EXPECT_GT(spline.GetLength(), before);

			spline.InsertPoint(1, MakePoint({ 2.0f, 1.0f, 0.0f }));
			EXPECT_EQ(spline.NumPoints(), 4u);
			ExpectNear(spline.GetLocationAtKey(1.0f), Vector3f{ 2.0f, 1.0f, 0.0f });
			spline.RemovePoint(1);
			EXPECT_EQ(spline.NumPoints(), 3u);
			spline.RemovePoint(99); // 範囲外は無視
			EXPECT_EQ(spline.NumPoints(), 3u);

			spline.SetClosedLoop(true);
			EXPECT_FLOAT_EQ(spline.MaxInputKey(), 3.0f);
		}

		TEST(SplineComponentTest, SetPointTypeFromAutoKeepsTheShape)
		{
			SplineComponent spline{};
			spline.InsertPoint(1, MakePoint({ 2.0f, 2.0f, 0.0f }));
			const Vector3f before{ spline.GetLocationAtKey(0.4f) };
			spline.SetPointType(1, SplinePointType::Curve);
			EXPECT_EQ(spline.Point(1).type, SplinePointType::Curve);
			ExpectNear(spline.GetLocationAtKey(0.4f), before); // 計算済みの接線を書き写してから種類を変える

			// 接線を与えると Curve のまま入 = 出にそろう。
			spline.SetPointTangents(1, Vector3f{ 0.0f, 0.0f, 5.0f }, Vector3f{ 1.0f, 0.0f, 0.0f });
			ExpectNear(spline.Point(1).arriveTangent, Vector3f{ 1.0f, 0.0f, 0.0f });
			spline.SetPointType(1, SplinePointType::CurveBreak);
			spline.SetPointTangents(1, Vector3f{ 0.0f, 0.0f, 5.0f }, Vector3f{ 1.0f, 0.0f, 0.0f });
			ExpectNear(spline.Point(1).arriveTangent, Vector3f{ 0.0f, 0.0f, 5.0f });
		}

		TEST(SplineComponentTest, WorldSpaceQueriesComposeTheEntityTransform)
		{
			World world{};
			// 90 度 Y 回転: ローカル +X → ワールド -Z。スケール 2 倍・平行移動 (10, 0, 0)。
			const Quaternion rotation{ Quaternion::FromRotationY(1.5707963f) };
			const SplineEntity entity{ MakeSplineEntity(world, Vector3f{ 10.0f, 0.0f, 0.0f }, rotation,
				Vector3f{ 2.0f, 2.0f, 2.0f }) };
			SplineComponent& spline{ *entity.spline };

			const Vector3f localEnd{ spline.GetLocationAtKey(1.0f) };
			ExpectNear(localEnd, Vector3f{ 4.0f, 0.0f, 0.0f });
			const Vector3f worldEnd{ spline.GetLocationAtKey(1.0f, SplineSpace::World) };
			ExpectNear(worldEnd, Vector3f{ 10.0f, 0.0f, 0.0f } + rotation.RotateVector(Vector3f{ 8.0f, 0.0f, 0.0f }), 1.0e-3f);
			ExpectNear(spline.GetDirectionAtKey(0.5f, SplineSpace::World), rotation.RotateVector(Vector3f{ 1.0f, 0.0f, 0.0f }), 1.0e-4f);
			// 長さはローカル(点の保存空間)で測る。
			EXPECT_NEAR(spline.GetLength(), 4.0f, kEps);

			// ワールド座標で置く ⇔ ローカルへ戻る。
			const Vector3f target{ 10.0f, 3.0f, -6.0f };
			spline.SetPointPosition(1, target, SplineSpace::World);
			ExpectNear(spline.GetLocationAtKey(1.0f, SplineSpace::World), target, 1.0e-3f);
			EXPECT_NEAR(spline.FindKeyClosestTo(target, SplineSpace::World), 1.0f, 1.0e-3f);

			// 回転: 進行方向が +Z に来る。
			const Quaternion along{ spline.GetRotationAtKey(0.5f, SplineSpace::World) };
			ExpectNear(along.RotateVector(Vector3f{ 0.0f, 0.0f, 1.0f }), spline.GetDirectionAtKey(0.5f, SplineSpace::World), 1.0e-4f);
		}

		// reflection 経由の書き込み(エディタ同期・C#)は setter を通らず、MarkChanged だけを通る。
		// 同じフレーム内の 2 度目の書き込み(tick が動かない)でも古い曲線を返さないこと。
		TEST(SplineComponentTest, ReflectedWritesInvalidateTheCachedCurve)
		{
			World world{};
			const SplineEntity entity{ MakeSplineEntity(world, Vector3f{}, Quaternion::Identity, Vector3f{ 1.0f, 1.0f, 1.0f }) };
			SplineComponent& spline{ *entity.spline };
			const ReflectedField* field{ SplineComponent::StaticTypeInfo().FindField(HashReflectedName(u8"_points")) };
			ASSERT_NE(field, nullptr);
			auto& points{ *reinterpret_cast<TArray<SplinePoint>*>(reinterpret_cast<std::byte*>(&spline) + field->offset) };

			EXPECT_NEAR(spline.GetLength(), 4.0f, kEps); // 曲線を組み立てさせる

			points[1].position = Vector3f{ 6.0f, 0.0f, 0.0f };
			spline.MarkChanged();
			EXPECT_NEAR(spline.GetLength(), 6.0f, kEps);

			// 同じフレーム(tick は動かない)にもう一度。
			points[1].position = Vector3f{ 8.0f, 0.0f, 0.0f };
			spline.MarkChanged();
			EXPECT_NEAR(spline.GetLength(), 8.0f, kEps);

			// 次のフレームに入ってから読む(組み立てたのが最後の書き込みと同じフレーム = 中身で確かめる)。
			points[1].position = Vector3f{ 9.0f, 0.0f, 0.0f };
			spline.MarkChanged();
			world.AdvanceChangeTick();
			EXPECT_NEAR(spline.GetLength(), 9.0f, kEps);

			// その後の書き込みは tick が動く。
			points[1].position = Vector3f{ 3.0f, 0.0f, 0.0f };
			spline.MarkChanged();
			EXPECT_NEAR(spline.GetLength(), 3.0f, kEps);
		}
	}
}
