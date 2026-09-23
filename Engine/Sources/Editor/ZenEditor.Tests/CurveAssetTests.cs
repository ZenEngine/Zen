using System;
using System.Buffers.Binary;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using Xunit;
using ZenEditor.Controls.Curves;
using ZenEditor.Controls.Timeline;
using ZenEditor.Core.Assets;
using ZenEditor.Curve;
using ZenEditor.Curve.Cook;

namespace ZenEditor.Tests
{
    /// <summary>
    /// カーブ資産(CurveFloat / CurveVector / CurveLinearColor)の往復と cook: ZTFS で 3 型が保存・復元されること、
    /// cook が共有 CurveProduct(ZPRB)を書き schema.json のレイアウトで読み戻せること、キーの正規化。
    /// 言語境界: <see cref="GoldenHex"/> と <see cref="GoldenSamples"/> は C++ 側(EngineTests/CurveAssetTest.cpp)と同一。
    /// </summary>
    public class CurveAssetTests
    {
        private static AssetSerializer MakeSerializer(out AssetTypeRegistry types)
        {
            types = new AssetTypeRegistry();
            CurveContribution.Register(types);
            return new AssetSerializer(types);
        }

        [Fact]
        public void Factories_CreateTypedDefaults()
        {
            CurveFloatAsset f = CurveFloatAsset.CreateDefault();
            Assert.Single(f.Channels);
            Assert.Equal(new long[] { 0, 1000 }, f.Channels[0].Keys.Select(k => k.Tick));
            Assert.Equal(1f, f.Channels[0].Keys[0].OutSlope); // 2 キーの Auto 傾き = 割線(1 / 秒)

            CurveVectorAsset v = CurveVectorAsset.CreateDefault();
            Assert.Equal(3, v.Channels.Count);
            Assert.Equal(new[] { "X", "Y", "Z" }, Enumerable.Range(0, 3).Select(v.ChannelName));

            CurveLinearColorAsset c = CurveLinearColorAsset.CreateDefault();
            Assert.Equal(4, c.Channels.Count);
            Assert.Equal(1f, c.Channels[3].Keys[0].Value); // A は不透明のまま
            Assert.Equal(0f, c.Channels[3].Keys[0].OutSlope);
        }

        [Fact]
        public void EnsureShape_PadsAndTrimsChannels()
        {
            var v = new CurveVectorAsset();
            v.EnsureShape();
            Assert.Equal(3, v.Channels.Count);
            v.Channels.Add(new CurveAssetChannel());
            v.EnsureShape();
            Assert.Equal(3, v.Channels.Count);
        }

        [Theory]
        [InlineData(typeof(CurveFloatAsset))]
        [InlineData(typeof(CurveVectorAsset))]
        [InlineData(typeof(CurveLinearColorAsset))]
        public void Serialize_RoundTrips_EachType(Type type)
        {
            AssetSerializer serializer = MakeSerializer(out _);
            var asset = (CurveAssetBase)Activator.CreateInstance(type)!;
            asset.RateNumerator = 60;
            asset.EnsureShape();
            for (int c = 0; c < asset.ChannelCount; c++)
            {
                asset.Channels[c].Keys.Add(new CurveAssetKey { Tick = 5 * c, Value = c + 0.5f, InSlope = -1, OutSlope = 2, Interpolation = CurveAssetInterpolation.Linear, TangentMode = CurveAssetTangentMode.Broken });
                asset.Channels[c].PreExtrapolation = CurveAssetExtrapolation.Cycle;
                asset.Channels[c].PostExtrapolation = CurveAssetExtrapolation.Oscillate;
            }
            string path = Path.Combine(Path.GetTempPath(), "ZenCurve_" + Guid.NewGuid().ToString("N") + ".znasset");
            CurveAssetBase back;
            try
            {
                File.WriteAllBytes(path, serializer.Write(asset, AssetId.New(), editorMetadata: null));
                back = Assert.IsAssignableFrom<CurveAssetBase>(serializer.Read(path));
            }
            finally
            {
                if (File.Exists(path)) { File.Delete(path); }
            }
            Assert.IsType(type, back);
            Assert.Equal(60u, back.RateNumerator);
            Assert.Equal(asset.ChannelCount, back.Channels.Count);
            for (int c = 0; c < asset.ChannelCount; c++)
            {
                CurveAssetKey k = Assert.Single(back.Channels[c].Keys);
                Assert.Equal(5 * c, k.Tick);
                Assert.Equal(c + 0.5f, k.Value);
                Assert.Equal(-1f, k.InSlope);
                Assert.Equal(2f, k.OutSlope);
                Assert.Equal(CurveAssetInterpolation.Linear, k.Interpolation);
                Assert.Equal(CurveAssetTangentMode.Broken, k.TangentMode);
                Assert.Equal(CurveAssetExtrapolation.Cycle, back.Channels[c].PreExtrapolation);
                Assert.Equal(CurveAssetExtrapolation.Oscillate, back.Channels[c].PostExtrapolation);
            }
        }

        [Fact]
        public void Build_SortsKeys_LastWins_AndPadsMissingChannels()
        {
            var asset = new CurveVectorAsset();
            asset.Channels.Add(new CurveAssetChannel
            {
                Keys =
                {
                    new CurveAssetKey { Tick = 200, Value = 2 },
                    new CurveAssetKey { Tick = 0, Value = 0 },
                    new CurveAssetKey { Tick = 200, Value = 3 }, // 同時刻 → 後勝ち
                },
            });
            var warnings = new List<string>();
            var w = CurveCooker.Build(asset, warnings);
            Assert.Equal(3, w.Channels.Count); // 足りないチャンネルは空で焼く
            Assert.Equal(2u, w.Channels[0].KeyCount);
            Assert.Equal(0u, w.Channels[1].KeyCount);
            Assert.Equal(new long[] { 0, 200 }, w.Keys.Select(k => k.Tick));
            Assert.Equal(3f, w.Keys[1].Value);
            Assert.Contains(warnings, m => m.Contains("重複"));
            Assert.Single(asset.Channels); // Build は資産を書き換えない
        }

        [Fact]
        public void Build_ZeroRate_FallsBackToDefault()
        {
            var asset = new CurveFloatAsset { RateNumerator = 0 };
            var warnings = new List<string>();
            var w = CurveCooker.Build(asset, warnings);
            Assert.Equal(1000u, w.RateNumerator);
            Assert.Equal(1u, w.RateDenominator);
            Assert.NotEmpty(warnings);
        }

        [Theory]
        [InlineData(typeof(CurveFloatAsset), "Zen.CurveFloat", 1u)]
        [InlineData(typeof(CurveVectorAsset), "Zen.CurveVector", 3u)]
        [InlineData(typeof(CurveLinearColorAsset), "Zen.CurveLinearColor", 4u)]
        public void Cook_WritesProductEnvelope_ReadableByLayout(Type type, string typeName, uint channels)
        {
            AssetSerializer serializer = MakeSerializer(out AssetTypeRegistry types);
            var asset = (CurveAssetBase)type.GetMethod("CreateDefault")!.Invoke(null, null)!;
            AssetId id = AssetId.New();
            string src = Path.Combine(Path.GetTempPath(), "ZenCurveSrc_" + Guid.NewGuid().ToString("N") + ".znasset");
            string dst = Path.Combine(Path.GetTempPath(), "ZenCurveCooked_" + Guid.NewGuid().ToString("N") + ".znasset");
            try
            {
                File.WriteAllBytes(src, serializer.Write(asset, id, editorMetadata: null));
                Assert.True(types.TryGetType(type, out AssetTypeDescriptor descriptor));
                var cooker = Assert.IsAssignableFrom<IInProcessAssetCooker>(descriptor.Cooker);
                AssetCookResult result = cooker.Cook(new AssetCookContext { AssetFilePath = src, OutputPath = dst });
                Assert.True(result.Success, string.Join("\n", result.Errors));

                Assert.True(AssetFile.TryReadHeader(dst, out AssetFileHeader header));
                Assert.True(header.IsProduct);
                Assert.Equal(id, header.AssetId);
                Assert.Equal(AssetTypeId.Hash(typeName), header.AssetTypeId);
                Assert.Equal(ZenEditor.Generated.Cpp.CurveProductWriter.ProductVersion, header.SchemaVersion);
                Assert.Empty(header.Imports);

                byte[] payload = AssetFile.ReadPayload(dst, header);
                Assert.Equal(0x42525A50u, BinaryPrimitives.ReadUInt32LittleEndian(payload.AsSpan(0, 4)));
                SequenceAssetTests.ProductLayout layout = SequenceAssetTests.ProductLayout.Load("zen::CurveProduct");
                if (layout.IsAvailable)
                {
                    Assert.Equal(1000u, layout.ReadU32(payload, "rateNumerator"));
                    Assert.Equal(channels, layout.SpanCount(payload, "channels"));
                    Assert.Equal(channels * 2, layout.SpanCount(payload, "keys"));
                }
            }
            finally
            {
                if (File.Exists(src)) { File.Delete(src); }
                if (File.Exists(dst)) { File.Delete(dst); }
            }
        }

        // ---- 言語境界の golden(C++ EngineTests/CurveAssetTest.cpp と同一) ----

        /// <summary>
        /// golden 資産: CurveFloat・1000/1。Cubic(傾き 0/2・出側に重み 0.3 秒)→ Linear → Constant の 3 キー、pre = CycleWithOffset / post = Oscillate。
        /// </summary>
        internal static CurveFloatAsset MakeGoldenAsset() => new()
        {
            Channels =
            {
                new CurveAssetChannel
                {
                    PreExtrapolation = CurveAssetExtrapolation.CycleWithOffset,
                    PostExtrapolation = CurveAssetExtrapolation.Oscillate,
                    Keys =
                    {
                        new CurveAssetKey { Tick = 0, Value = 0, InSlope = 0, OutSlope = 2, Interpolation = CurveAssetInterpolation.Cubic, Weights = CurveAssetTangentWeight.Out, OutWeight = 0.3f },
                        new CurveAssetKey { Tick = 400, Value = 1, InSlope = -0.5f, OutSlope = 0, Interpolation = CurveAssetInterpolation.Linear },
                        new CurveAssetKey { Tick = 1000, Value = 0.25f, Interpolation = CurveAssetInterpolation.Constant },
                    },
                },
            },
        };

        /// <summary>生成 CurveProductWriter の実出力(割れたらレイアウト変更 = ProductVersion も変わっているはず)。</summary>
        internal const string GoldenHex = "505A52421C5FD79B1800000098000000E8030000010000002800000001000000380000000300000000000000030000000304000000000000000000000000000000000000000000000000004002020000000000009A99993E90010000000000000000803F000000BF00000000010000000000000000000000E8030000000000000000803E0000000000000000000000000000000000000000";

        /// <summary>(秒, 期待値)。期待値は参照実装 <see cref="CookedFloatCurve"/> の評価結果。</summary>
        internal static readonly (double Seconds, float Value)[] GoldenSamples =
        {
            (-0.3, 0.375f), (0.1, 0.22334747f), (0.25, 0.7001986f), (0.7, 0.625f), (1.0, 0.25f), (1.3, 0.625f), (2.2, 0.51513886f),
        };

        [Fact]
        public void Golden_BlobMatchesCppFixture()
        {
            byte[] blob = CurveCooker.Build(MakeGoldenAsset(), new List<string>()).Build();
            string hex = Convert.ToHexString(blob);
            Assert.True(GoldenHex == hex, hex);
        }

        [Fact]
        public void Golden_SamplesMatchReferenceEvaluator()
        {
            CurveAssetChannel ch = MakeGoldenAsset().Channels[0];
            var rate = new TimeRate(1000, 1);
            CookedFloatCurve cooked = CookedFloatCurve.FromKeys(rate,
                ch.Keys.Select((k, i) => new CurveKey((uint)i + 1, k.Tick, k.Value, (CurveInterpolation)k.Interpolation, TangentMode.User, k.InSlope, k.OutSlope,
                    (TangentWeight)k.Weights, k.InWeight, k.OutWeight)).ToList(),
                (CurveExtrapolation)ch.PreExtrapolation, (CurveExtrapolation)ch.PostExtrapolation);
            string actual = string.Join(", ", GoldenSamples.Select(s => $"({s.Seconds}, {cooked.Evaluate(rate.SecondsToTicks(s.Seconds)):R}f)"));
            foreach ((double seconds, float expected) in GoldenSamples)
            {
                Assert.True(expected == cooked.Evaluate(rate.SecondsToTicks(seconds)), actual);
            }
        }
    }
}
