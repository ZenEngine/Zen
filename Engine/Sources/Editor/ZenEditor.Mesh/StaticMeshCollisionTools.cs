using System;
using System.Runtime.InteropServices;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// StaticMesh の simple コリジョン(凸包)生成。エディタの明示操作(メッシュプレビューの
    /// Generate ボタン)から呼ばれ、CoACD(Zen-MeshCookHost.dll)で分解した結果を
    /// <see cref="StaticMeshAsset"/> のオーサリングプロパティへ書き戻す(保存は呼び出し側)。
    /// cook はこの結果を product へ詰め替えるだけ(生成はここが唯一の入口)。
    /// </summary>
    public static class StaticMeshCollisionTools
    {
        /// <summary>生成結果(Apply でアセットへ書き戻す)。</summary>
        public sealed record ConvexHullResult(
            float[] Points, uint[] HullPointCounts, uint[] Indices, uint[] HullIndexCounts);

        /// <summary>
        /// source .znasset のジオメトリから凸包を生成する(**スレッド自由**=ワーカー実行推奨。数秒〜)。
        /// 結果は <see cref="Apply"/> で UI スレッドからアセットへ書き戻す(編集 UI との競合回避)。
        /// </summary>
        public static bool TryGenerate(string assetFilePath, bool useDecomposition,
            float threshold, int maxHulls, int hullVertexLimit,
            out ConvexHullResult? result, out string? error)
        {
            result = null;
            if (!NativeMeshCook.IsAvailable(out error))
            {
                return false;
            }
            int code = NativeMeshCook.ZenGenerateConvexHulls(
                assetFilePath, useDecomposition ? 1 : 0, Math.Clamp(threshold, 0.01f, 1.0f),
                maxHulls <= 0 ? -1 : maxHulls, Math.Clamp(hullVertexLimit, 4, 256),
                seed: 0, out NativeMeshCook.ZenConvexHullSet set);
            if (code != 0)
            {
                error = code switch
                {
                    2 => "ジオメトリが読めません(旧形式/破損。FBX 再 import が必要)",
                    3 => "空メッシュです",
                    5 => "凸包生成に失敗しました(SingleHull: 体積ゼロの平板等は Use CoACD を試してください / CoACD: 分解不能な入力)",
                    _ => $"凸包生成に失敗しました(code {code})",
                };
                return false;
            }
            try
            {
                var points = new float[set.PointCount * 3];
                var counts = new int[set.HullCount];
                if (set.PointCount > 0)
                {
                    Marshal.Copy(set.Points, points, 0, points.Length);
                }
                if (set.HullCount > 0)
                {
                    Marshal.Copy(set.HullPointCounts, counts, 0, counts.Length);
                }
                var hullCounts = new uint[counts.Length];
                for (int i = 0; i < counts.Length; i++)
                {
                    hullCounts[i] = (uint)counts[i];
                }
                var indices = new int[set.IndexCount];
                var indexCounts = new int[set.HullCount];
                if (set.IndexCount > 0)
                {
                    Marshal.Copy(set.Indices, indices, 0, indices.Length);
                }
                if (set.HullCount > 0)
                {
                    Marshal.Copy(set.HullIndexCounts, indexCounts, 0, indexCounts.Length);
                }
                var hullIndices = new uint[indices.Length];
                for (int i = 0; i < indices.Length; i++)
                {
                    hullIndices[i] = (uint)indices[i];
                }
                var hullIndexCounts = new uint[indexCounts.Length];
                for (int i = 0; i < indexCounts.Length; i++)
                {
                    hullIndexCounts[i] = (uint)indexCounts[i];
                }
                result = new ConvexHullResult(points, hullCounts, hullIndices, hullIndexCounts);
            }
            finally
            {
                NativeMeshCook.ZenFreeConvexHulls(ref set);
            }
            error = null;
            return true;
        }

        /// <summary>生成結果をアセットへ書き戻す(UI スレッドで呼ぶ。保存は呼び出し側)。</summary>
        public static void Apply(StaticMeshAsset asset, ConvexHullResult result)
        {
            asset.CollisionHullPoints.Clear();
            asset.CollisionHullPoints.AddRange(result.Points);
            asset.CollisionHullPointCounts.Clear();
            asset.CollisionHullPointCounts.AddRange(result.HullPointCounts);
            asset.CollisionHullIndices.Clear();
            asset.CollisionHullIndices.AddRange(result.Indices);
            asset.CollisionHullIndexCounts.Clear();
            asset.CollisionHullIndexCounts.AddRange(result.HullIndexCounts);
        }

        /// <summary>生成済みハルを破棄する(complex トライメッシュのみに戻す)。保存は呼び出し側。</summary>
        public static void ClearConvexHulls(StaticMeshAsset asset)
        {
            asset.CollisionHullPoints.Clear();
            asset.CollisionHullPointCounts.Clear();
            asset.CollisionHullIndices.Clear();
            asset.CollisionHullIndexCounts.Clear();
        }
    }
}
