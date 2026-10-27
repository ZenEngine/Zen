using System;
using System.Collections.Generic;
using System.Linq;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Mesh;

namespace ZenEditor.Tests
{
    /// <summary>
    /// ブレンドスペース資産の cook(Docs/Design/AnimBlendSpace.md §3・§6): 位置の昇順への並べ替え・検査(クリップ未設定・
    /// 同じ位置・rate)・安全な値への補正・Hard の依存。
    /// 言語境界: <see cref="GoldenHex"/> は C++ 側(EngineTests/AnimBlendSpaceTest.cpp の kBlendSpaceGoldenHex)と同一。
    /// </summary>
    public class AnimBlendSpaceAssetTests
    {
        private static readonly AssetId Idle = new(0xA1, 1);
        private static readonly AssetId Walk = new(0xB1, 1);
        private static readonly AssetId Run = new(0xC1, 1);

        private static AnimBlendSpaceSampleEntry Sample(float position, AssetId clip, float rate = 1.0f) =>
            new() { Position = position, Clip = new HardAssetId<AnimClipAsset>(clip), Rate = rate };

        /// <summary>golden の入力: 並びは位置の順ではない(cook が並べ替える)。</summary>
        private static AnimBlendSpaceAsset MakeGoldenAsset() => new()
        {
            Samples = { Sample(4.5f, Run), Sample(0.0f, Idle), Sample(1.6f, Walk, 1.25f) },
            ParameterSmoothing = 0.15f,
            ScaleRateToMatchSpeed = true,
            RateScaleMin = 0.5f,
            RateScaleMax = 2.0f,
        };

        /// <summary>生成 AnimBlendSpaceProductWriter の実出力(割れたらレイアウト変更 = ProductVersion も変わっているはず)。</summary>
        internal const string GoldenHex = "505A52427D3CFE911C00000078000000010000009A99193E010000000000003F00000040300000000300000000000000A1000000000000000100000000000000000000000000803FB1000000000000000100000000000000CDCCCC3F0000A03FC1000000000000000100000000000000000090400000803F";

        [Fact]
        public void Golden_BlobMatchesCppFixture()
        {
            var errors = new List<string>();
            byte[] blob = AnimBlendSpaceCooker.Build(MakeGoldenAsset(), errors, new List<string>())!.Build();
            Assert.Empty(errors);
            string hex = Convert.ToHexString(blob);
            Assert.True(GoldenHex == hex, hex);
        }

        [Fact]
        public void Build_SortsSamplesByPosition()
        {
            var errors = new List<string>();
            var writer = AnimBlendSpaceCooker.Build(MakeGoldenAsset(), errors, new List<string>());
            Assert.NotNull(writer);
            Assert.Equal(new[] { 0.0f, 1.6f, 4.5f }, writer!.Samples.Select(s => s.Position));
            Assert.Equal(new[] { Idle, Walk, Run }, writer.Samples.Select(s => s.Clip));
            Assert.Equal(1.25f, writer.Samples[1].Rate);
            Assert.Equal((byte)1, writer.Flags);
        }

        [Fact]
        public void Build_RejectsMissingClipDuplicatePositionAndBadRate()
        {
            var errors = new List<string>();
            Assert.Null(AnimBlendSpaceCooker.Build(new AnimBlendSpaceAsset(), errors, new List<string>()));
            Assert.Contains(errors, e => e.Contains("サンプルがありません"));

            errors.Clear();
            var missingClip = new AnimBlendSpaceAsset { Samples = { new AnimBlendSpaceSampleEntry { Position = 1.0f } } };
            Assert.Null(AnimBlendSpaceCooker.Build(missingClip, errors, new List<string>()));
            Assert.Contains(errors, e => e.Contains("クリップが設定されていません"));

            errors.Clear();
            var duplicate = new AnimBlendSpaceAsset { Samples = { Sample(1.0f, Idle), Sample(1.0f, Walk) } };
            Assert.Null(AnimBlendSpaceCooker.Build(duplicate, errors, new List<string>()));
            Assert.Contains(errors, e => e.Contains("複数あります"));

            errors.Clear();
            var badRate = new AnimBlendSpaceAsset { Samples = { Sample(0.0f, Idle, 0.0f) } };
            Assert.Null(AnimBlendSpaceCooker.Build(badRate, errors, new List<string>()));
            Assert.Contains(errors, e => e.Contains("Rate は正の値"));
        }

        [Fact]
        public void Build_ClampsInvalidPlaybackSettingsWithWarnings()
        {
            var asset = new AnimBlendSpaceAsset
            {
                Samples = { Sample(0.0f, Idle) },
                ParameterSmoothing = -1.0f,
                RateScaleMin = 3.0f,
                RateScaleMax = 1.0f,
            };
            var warnings = new List<string>();
            var writer = AnimBlendSpaceCooker.Build(asset, new List<string>(), warnings);
            Assert.NotNull(writer);
            Assert.Equal(0.0f, writer!.ParameterSmoothing);
            Assert.Equal(0.5f, writer.RateScaleMin);
            Assert.Equal(2.0f, writer.RateScaleMax);
            Assert.Equal(2, warnings.Count);
        }

        [Fact]
        public void Dependencies_AreTheSampleClipsWithoutDuplicates()
        {
            var asset = new AnimBlendSpaceAsset { Samples = { Sample(0.0f, Idle), Sample(1.0f, Walk), Sample(2.0f, Walk) } };
            Assert.Equal(new[] { Idle, Walk }, AnimBlendSpaceCooker.Dependencies(asset));
        }
    }
}
