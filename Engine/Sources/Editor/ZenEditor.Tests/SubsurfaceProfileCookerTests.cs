using System;
using System.Collections.Generic;
using System.IO;
using Xunit;
using ZenEditor.Generated.Cpp;
using ZenEditor.Material;
using ZenEditor.Mathematics;

namespace ZenEditor.Tests
{
    /// <summary>
    /// サブサーフェスのプロファイル資産の cook(Docs/Design/SubsurfaceScattering.md §8.1 / §8.6)。
    /// 編集表現(cm・指定方法 2 通り)→ product(m・拡散距離だけ)の変換を確かめる。
    /// </summary>
    public class SubsurfaceProfileCookerTests
    {
        private static byte[] BuildBytes(SubsurfaceProfileAsset asset, List<string>? warnings = null)
        {
            return SubsurfaceProfileCooker.Build(asset, warnings ?? new List<string>()).Build();
        }

        [Fact]
        public void DefaultAsset_MatchesTheBuiltInSkinProfile()
        {
            // 既定値 = r.SSS.* の既定(赤 0.3cm・緑/青は 0.35 / 0.2 倍・厚み 2cm …)。資産を作った直後は既定の肌と同じ見え方になる。
            var warnings = new List<string>();
            SubsurfaceProfileProductWriter writer = SubsurfaceProfileCooker.Build(new SubsurfaceProfileAsset(), warnings);
            Assert.Empty(warnings);
            Assert.Equal(0.003f, writer.DiffusionDistanceR, 6);
            Assert.Equal(0.00105f, writer.DiffusionDistanceG, 6);
            Assert.Equal(0.0006f, writer.DiffusionDistanceB, 6);
            Assert.Equal(1.0f, writer.Transmission);
            Assert.Equal(0.02f, writer.ThicknessScale, 6);
            Assert.Equal(1.0f, writer.ShadowThickness);
            Assert.Equal(0.75f, writer.Roughness0);
            Assert.Equal(1.3f, writer.Roughness1);
            Assert.Equal(0.85f, writer.LobeMix);
            Assert.Equal(0.0f, writer.BoundaryBleedR); // 0 = 有効な重みだけで正規化(v1 と同じ)
            Assert.Equal(0.0f, writer.BoundaryBleedG);
            Assert.Equal(0.0f, writer.BoundaryBleedB);
            Assert.Equal(1.0f, writer.TransmissionTintR);
            Assert.Equal(0.3f, writer.TransmissionNormalScale);
            Assert.Equal(0, writer.AlbedoMode);
        }

        [Fact]
        public void ScatterColor_IsNormalizedByItsLargestChannel()
        {
            // 色は比。最大成分が Scatter Radius の距離になる(色の明るさを変えても最大チャネルの距離は変わらない)。
            var asset = new SubsurfaceProfileAsset
            {
                ScatterRadiusCm = 2.0f,
                ScatterColor = new LinearColor(0.5f, 0.25f, 0.125f, 1.0f),
            };
            SubsurfaceProfileProductWriter writer = SubsurfaceProfileCooker.Build(asset, new List<string>());
            Assert.Equal(0.02f, writer.DiffusionDistanceR, 6);
            Assert.Equal(0.01f, writer.DiffusionDistanceG, 6);
            Assert.Equal(0.005f, writer.DiffusionDistanceB, 6);

            // 緑が最大でもよい(最も深いチャネルは赤とは限らない)。
            asset.ScatterColor = new LinearColor(0.5f, 1.0f, 0.25f, 1.0f);
            writer = SubsurfaceProfileCooker.Build(asset, new List<string>());
            Assert.Equal(0.01f, writer.DiffusionDistanceR, 6);
            Assert.Equal(0.02f, writer.DiffusionDistanceG, 6);
        }

        [Fact]
        public void BlackScatterColor_FallsBackToWhiteWithWarning()
        {
            var warnings = new List<string>();
            var asset = new SubsurfaceProfileAsset { ScatterColor = new LinearColor(0.0f, 0.0f, 0.0f, 1.0f) };
            SubsurfaceProfileProductWriter writer = SubsurfaceProfileCooker.Build(asset, warnings);
            Assert.Single(warnings);
            Assert.Equal(0.003f, writer.DiffusionDistanceR, 6);
            Assert.Equal(0.003f, writer.DiffusionDistanceG, 6);
            Assert.Equal(0.003f, writer.DiffusionDistanceB, 6);
        }

        [Fact]
        public void MeanFreePath_FollowsTheDiffusionFit()
        {
            // d = ℓ / s(A)、s(A) = 3.5 + 100 (A − 0.33)^4。C++ の SubsurfaceKernelTest と同じ数値で確かめる(両側の式が同じ)。
            Assert.Equal(0.01f, SubsurfaceProfileCooker.DiffusionDistanceFromMeanFreePath(0.035f, 0.33f), 6);
            Assert.Equal(0.01f, SubsurfaceProfileCooker.DiffusionDistanceFromMeanFreePath(0.0975f, 0.83f), 6);
            Assert.Equal(0.02f, SubsurfaceProfileCooker.DiffusionDistanceFromMeanFreePath(0.07f, 0.33f), 6);
            Assert.Equal(0.0f, SubsurfaceProfileCooker.DiffusionDistanceFromMeanFreePath(-1.0f, 0.5f));

            // 既定値の平均自由行程(1.05cm × 色)と代表アルベド 0.33 は、既定の拡散距離(0.3cm × 色)と同じ結果になる。
            var asset = new SubsurfaceProfileAsset { ScatterMode = SubsurfaceScatterMode.MeanFreePath };
            SubsurfaceProfileProductWriter writer = SubsurfaceProfileCooker.Build(asset, new List<string>());
            Assert.Equal(0.003f, writer.DiffusionDistanceR, 6);
            Assert.Equal(0.00105f, writer.DiffusionDistanceG, 6);
            Assert.Equal(0.0006f, writer.DiffusionDistanceB, 6);

            // 代表アルベドが明るいチャネルほど拡散距離が短くなる(s が大きい)。
            asset.SurfaceAlbedo = new LinearColor(0.83f, 0.33f, 0.33f, 1.0f);
            writer = SubsurfaceProfileCooker.Build(asset, new List<string>());
            Assert.Equal(0.0105f / 9.75f, writer.DiffusionDistanceR, 6);
            Assert.Equal(0.00105f, writer.DiffusionDistanceG, 6);
        }

        [Fact]
        public void InvalidNumbers_FallBackToDefaultsWithWarnings_NeverWriteNaN()
        {
            // ランタイム(ResSubsurfaceProfile)は有限の非負だけを受け付ける。cook は NaN や負を黙って通さない。
            var warnings = new List<string>();
            var asset = new SubsurfaceProfileAsset
            {
                ScatterRadiusCm = float.NaN,
                Transmission = -1.0f,
                ThicknessScaleCm = float.PositiveInfinity,
                LobeMix = 3.0f, // 範囲外は丸める(警告なし)
                TransmissionTint = new LinearColor(float.NaN, -2.0f, 0.5f, 1.0f),
            };
            SubsurfaceProfileProductWriter writer = SubsurfaceProfileCooker.Build(asset, warnings);
            Assert.Equal(3, warnings.Count);
            Assert.Equal(0.003f, writer.DiffusionDistanceR, 6);
            Assert.Equal(1.0f, writer.Transmission);
            Assert.Equal(0.02f, writer.ThicknessScale, 6);
            Assert.Equal(1.0f, writer.LobeMix);
            Assert.Equal(0.0f, writer.TransmissionTintR);
            Assert.Equal(0.0f, writer.TransmissionTintG);
            Assert.Equal(0.5f, writer.TransmissionTintB);
        }

        [Fact]
        public void Build_IsDeterministic_AndMatchesGolden()
        {
            // 既定以外の値を一通り入れた product。C++ EngineTests の SubsurfaceProfileProductTest が同じバイト列を読む
            // (言語境界の交換契約。割れたらレイアウト変更 = ProductVersion も変わっているはず。両側を同時に更新する)。
            var asset = new SubsurfaceProfileAsset
            {
                ScatterRadiusCm = 2.0f,
                ScatterColor = new LinearColor(1.0f, 0.5f, 0.25f, 1.0f),
                Transmission = 0.5f,
                ThicknessScaleCm = 4.0f,
                ShadowThickness = 0.75f,
                Roughness0 = 0.5f,
                Roughness1 = 1.5f,
                LobeMix = 0.25f,
                BoundaryColorBleed = new LinearColor(0.25f, 0.5f, 1.0f, 1.0f),
                TransmissionTint = new LinearColor(1.0f, 0.5f, 0.25f, 1.0f),
                TransmissionNormalScale = 0.125f,
                AlbedoMode = SubsurfaceAlbedoMode.PrePost,
            };
            byte[] bytes = BuildBytes(asset);
            Assert.Equal(bytes, BuildBytes(asset));

            string hex = Convert.ToHexString(bytes);
            try
            {
                File.WriteAllText(Path.Combine(Path.GetTempPath(), "ZenSubsurfaceProfileGolden.actual.hex"), hex);
            }
            catch (IOException) { }
            Assert.Equal(GoldenHex, hex);
        }

        // SubsurfaceProfileProduct の golden(C++ 側 SubsurfaceProfileProductTest.cpp の kGoldenHex と同一)。
        private const string GoldenHex =
            "505A5242DC9D566244000000540000000AD7A33C0AD7233C0AD7A33B0000003F0AD7233D0000403F0000003F0000C03F0000803E0000803E0000003F0000803F0000803F0000003F0000803E0000003E01000000";
    }
}
