using System;
using System.Collections.Generic;
using Xunit;
using ZenEditor.Mathematics;
using ZenEditor.Terrain;

namespace ZenEditor.Tests
{
    /// <summary>
    /// C# 移植の <see cref="SplineCurveEval"/> が C++ SplineCurve(Docs/Design/Spline.md §3)と同じ規則で評価すること:
    /// 2 点 Auto = 等速の直線・Linear 区間・Constant 区間は長さ 0・閉曲線の巻き戻り・折れ線化は制御点を含み等間隔。
    /// </summary>
    public sealed class SplineCurveEvalTests
    {
        private static SplineControlPoint P(float x, float y, float z, SplinePointKind kind = SplinePointKind.Auto) =>
            new() { Position = new Vector3(x, y, z), Kind = kind };

        [Fact]
        public void TwoAutoPoints_IsUniformStraightLine()
        {
            var curve = new SplineCurveEval(new[] { P(0, 0, 0), P(4, 0, 0) }, false);
            Assert.Equal(1, curve.NumSegments);
            Assert.Equal(4.0f, curve.Length, 3);
            Vector3 mid = curve.GetPositionAtKey(0.5f);
            Assert.Equal(2.0f, mid.X, 3);
            Assert.Equal(0.0f, mid.Y, 3);
            Assert.Equal(0.5f, curve.GetKeyAtDistance(2.0f), 3);
            Assert.Equal(4.0f, curve.GetTangentAtKey(0.25f).X, 3); // dP/dkey = 区間長
        }

        [Fact]
        public void AutoTangent_IsCatmullRomOfNeighbours()
        {
            // 内側の点の接線 = (next − prev) / 2。区間 0→1 の中点は Hermite で prev/next に引かれる。
            var curve = new SplineCurveEval(new[] { P(0, 0, 0), P(1, 0, 1), P(2, 0, 0) }, false);
            Vector3 mid = curve.GetPositionAtKey(0.5f);
            // 対称形なので x はちょうど 0.5、z は直線補間(0.5)より高い(曲線が外へ膨らむ)。
            Assert.Equal(0.5f, mid.X, 3);
            Assert.True(mid.Z > 0.5f, $"z={mid.Z}");
        }

        [Fact]
        public void LinearAndConstantSegments()
        {
            var curve = new SplineCurveEval(new[] { P(0, 0, 0, SplinePointKind.Linear), P(2, 0, 0, SplinePointKind.Constant), P(2, 0, 3) }, false);
            Assert.Equal(2, curve.NumSegments);
            Assert.Equal(2.0f, curve.Length, 3); // Constant 区間は長さ 0
            Assert.Equal(1.0f, curve.GetPositionAtKey(0.5f).X, 3);
            Assert.Equal(2.0f, curve.GetPositionAtKey(1.5f).X, 3); // 点 1 に留まる
            Assert.Equal(0.0f, curve.GetPositionAtKey(1.5f).Z, 3);
            Assert.Equal(3.0f, curve.GetPositionAtKey(2.0f).Z, 3); // 終端は次の点
        }

        [Fact]
        public void ClosedLoop_HasSegmentBackToStart()
        {
            var curve = new SplineCurveEval(new[] { P(0, 0, 0, SplinePointKind.Linear), P(2, 0, 0, SplinePointKind.Linear), P(2, 0, 2, SplinePointKind.Linear), P(0, 0, 2, SplinePointKind.Linear) }, true);
            Assert.Equal(4, curve.NumSegments);
            Assert.Equal(8.0f, curve.Length, 3);
            Vector3 back = curve.GetPositionAtKey(3.5f);
            Assert.Equal(0.0f, back.X, 3);
            Assert.Equal(1.0f, back.Z, 3);
            List<Vector3> polyline = curve.Polyline(1.0f);
            Assert.Equal(8, polyline.Count); // 始点へ戻る点は含めない(Closed が別に伝わる)
        }

        [Fact]
        public void Polyline_IncludesControlPointsAndIsEvenlySpaced()
        {
            var curve = new SplineCurveEval(new[] { P(0, 0, 0, SplinePointKind.Linear), P(3, 0, 0, SplinePointKind.Linear), P(3, 0, 1) }, false);
            List<Vector3> polyline = curve.Polyline(1.0f);
            // 区間 0: 3 m → 3 分割(0,1,2)、区間 1: 1 m → 1 分割(3,0,0)、末尾 = 終点。
            Assert.Equal(5, polyline.Count);
            Assert.Equal(0.0f, polyline[0].X, 3);
            Assert.Equal(1.0f, polyline[1].X, 3);
            Assert.Equal(2.0f, polyline[2].X, 3);
            Assert.Equal(3.0f, polyline[3].X, 3);
            Assert.Equal(0.0f, polyline[3].Z, 3);
            Assert.Equal(1.0f, polyline[4].Z, 3);
        }

        [Fact]
        public void SinglePoint_PolylineIsThatPoint()
        {
            var curve = new SplineCurveEval(new[] { P(5, 1, 2) }, false);
            Assert.Equal(0, curve.NumSegments);
            List<Vector3> polyline = curve.Polyline(1.0f);
            Assert.Single(polyline);
            Assert.Equal(5.0f, polyline[0].X);
            Assert.Empty(new SplineCurveEval(Array.Empty<SplineControlPoint>(), false).Polyline(1.0f));
        }
    }
}
