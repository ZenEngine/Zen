using System;
using System.Collections.Generic;
using System.IO;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Placement.Compile;
using ZenEditor.Placement.Ledger;
using ZenEditor.Placement.Model;
using ZenEditor.Placement.Recipe;
using ZenEditor.Placement.Reference;
using ZenEditor.Primitives;

namespace ZenEditor.Tests.Placement
{
    /// <summary>
    /// Procedural placement の C# 参照実装(整数)が native PlacementCook と一致することの固定:
    /// 既知値(PlacementDeterminismTest.cpp)・命令の意味(PlacementViabilityTest.cpp)・プリセット命令列・
    /// recipe('PLRC')/台帳('PLOV')の往復・グラフのレジスタ割付。
    /// </summary>
    public class PlacementReferenceTests
    {
        /// <summary>native テストの F() = lround(v × 65536)。</summary>
        private static int F(float v) => PlacementQuantize.ToFixed(v);

        private static PlacementInstruction I(PlacementOpCode op, byte dst = 0, byte a = 0, byte b = 0, byte c = 0,
            int p0 = 0, int p1 = 0, int p2 = 0, int p3 = 0, byte layer = 0) =>
            new(op, dst, a, b, c, layer, p0, p1, p2, p3);

        // ---- 既知値(PlacementDeterminismTest.cpp GoldenHashesAreStable)----

        [Fact]
        public void GoldenConstants_MatchNative()
        {
            Assert.Equal(0xD74564DA8F0DE7FDul, PlacementHash.Mix64(0x1234567887654321ul));
            Assert.Equal(0x68FE5D227ADC5856ul, PlacementHash.MakeCandidateId(0x0123456789ABCDEFul, 0xFEDCBA9876543210ul, 3, 17, 251, 1, 0x55AAul));
            Assert.Equal(0x63E41F6Cu, PlacementHash.RandomU32(0xABCDEFul, 7));
            Assert.Equal(0x0000758C, PlacementHash.ValueNoise(F(3.7f), F(-1.2f), 42));
            // F() の丸めが native の lround と同じであること(値ノイズの既知値はこれに依存)。
            Assert.Equal(242483, F(3.7f));
            Assert.Equal(-78643, F(-1.2f));
        }

        [Fact]
        public void FixedPoint_HalfBitsAndTrig()
        {
            Assert.Equal((ushort)0x3C00, PlacementFixed.ToHalfBits(PlacementFixed.One));
            Assert.Equal((ushort)0x3800, PlacementFixed.ToHalfBits(PlacementFixed.Half));
            Assert.Equal((ushort)0xC000, PlacementFixed.ToHalfBits(PlacementFixed.FromInt(-2)));
            Assert.Equal((ushort)0x77FF, PlacementFixed.ToHalfBits(PlacementFixed.Max)); // 32767.99 = 正規化数(飽和は |v| ≥ 65536 だけ)
            Assert.Equal((ushort)0x0100, PlacementFixed.ToHalfBits(1));    // 1 LSB = 2^-16 = 非正規化(2^-24 単位で 256)
            Assert.Equal(0, PlacementFixed.ToHalfBits(0));
            Assert.InRange(PlacementFixed.Sin(PlacementFixed.HalfPi), PlacementFixed.One - 8, PlacementFixed.One);
            Assert.Equal(0, PlacementFixed.Sin(0));
            Assert.InRange(PlacementFixed.Cos(PlacementFixed.Pi), -PlacementFixed.One, -PlacementFixed.One + 8);
            Assert.InRange(PlacementFixed.Atan2(PlacementFixed.One, PlacementFixed.One), 51472 - 400, 51472 + 400);
            Assert.Equal(PlacementFixed.FromInt(3), PlacementFixed.Sqrt(PlacementFixed.FromInt(9)));
            Assert.Equal((ushort)65535, PlacementFixed.ToU16Norm(PlacementFixed.One));
            Assert.Equal((ushort)0, PlacementFixed.ToU16Norm(-5));
            Assert.Equal(PlacementFixed.Max, PlacementFixed.Div(1, 0));
            Assert.Equal(PlacementFixed.Min, PlacementFixed.Div(-1, 0));
        }

        // ---- 命令の意味(PlacementViabilityTest.cpp)----

        [Fact]
        public void EmptyProgramIsOne_AndInvalidIsZero()
        {
            var p = new PlacementProgram();
            PlacementViabilityContext ctx = PlacementViabilityContext.Default;
            Assert.Equal((ushort)65535, PlacementViabilityReference.Evaluate(p, ctx));
            Assert.True(PlacementViabilityReference.Validate(p));
            p.Instructions.Add(I(PlacementOpCode.Const, dst: 20));
            Assert.False(PlacementViabilityReference.Validate(p));
            Assert.Equal((ushort)0, PlacementViabilityReference.Evaluate(p, ctx));
            var noOut = new PlacementProgram();
            noOut.Instructions.Add(I(PlacementOpCode.Const, 0));
            Assert.False(PlacementViabilityReference.Validate(noOut));
            Assert.Equal((ushort)0, PlacementViabilityReference.Evaluate(noOut, ctx));
        }

        [Fact]
        public void ArithmeticOps_CoverEveryRegisterOp()
        {
            var p = new PlacementProgram();
            p.Instructions.Add(I(PlacementOpCode.Const, 0, p0: F(0.25f)));
            p.Instructions.Add(I(PlacementOpCode.Const, 1, p0: F(0.5f)));
            p.Instructions.Add(I(PlacementOpCode.Add, 2, 0, 1));                 // 0.75
            p.Instructions.Add(I(PlacementOpCode.Mul, 3, 2, 1));                 // 0.375
            p.Instructions.Add(I(PlacementOpCode.Max, 4, 3, 0));                 // 0.375
            p.Instructions.Add(I(PlacementOpCode.Min, 5, 4, 1));                 // 0.375
            p.Instructions.Add(I(PlacementOpCode.Invert, 6, 5));                 // 0.625
            p.Instructions.Add(I(PlacementOpCode.Remap, 7, 6, p0: F(0.5f), p1: F(1.0f), p2: 0, p3: PlacementFixed.One)); // 0.25
            p.Instructions.Add(I(PlacementOpCode.Lerp, 8, 0, 1, 7));             // lerp(0.25, 0.5, 0.25) = 0.3125
            p.Instructions.Add(I(PlacementOpCode.Threshold, 9, 8, p0: F(0.3f))); // 1
            p.Instructions.Add(I(PlacementOpCode.Mul, 10, 9, 8));                // 0.3125
            p.Instructions.Add(I(PlacementOpCode.Output, 0, 10));
            Assert.True(PlacementViabilityReference.Validate(p));
            ushort v = PlacementViabilityReference.Evaluate(p, PlacementViabilityContext.Default);
            // 0.3125 = 20480 Q16.16 → (20480 × 65535 + 32768) >> 16 = 20480
            Assert.Equal((ushort)20480, v);
            Assert.InRange(v / 65535.0f, 0.3125f - 1e-4f, 0.3125f + 1e-4f);
        }

        [Fact]
        public void RangeCurveNoiseAndInputs()
        {
            PlacementViabilityContext ctx = PlacementViabilityContext.Default;
            var p = new PlacementProgram();
            p.Instructions.Add(I(PlacementOpCode.Const, 0, p0: F(12.0f)));
            p.Instructions.Add(I(PlacementOpCode.Range, 1, 0, p0: 0, p1: F(10.0f), p2: F(4.0f))); // 12 は幅 4 の半分
            p.Instructions.Add(I(PlacementOpCode.Output, 0, 1));
            Assert.Equal((ushort)32768, PlacementViabilityReference.Evaluate(p, ctx));

            var cp = new PlacementProgram();
            cp.CurvePoints.AddRange(new[] { 0, 0, F(10.0f), PlacementFixed.One, F(20.0f), 0 });
            cp.Instructions.Add(I(PlacementOpCode.Const, 0, p0: F(15.0f)));
            cp.Instructions.Add(I(PlacementOpCode.Curve, 1, 0, p0: 0, p1: 3));
            cp.Instructions.Add(I(PlacementOpCode.Output, 0, 1));
            Assert.True(PlacementViabilityReference.Validate(cp));
            Assert.Equal((ushort)32768, PlacementViabilityReference.Evaluate(cp, ctx));
            cp.Instructions[1] = I(PlacementOpCode.Curve, 1, 0, p0: 0, p1: 4); // 範囲外
            Assert.False(PlacementViabilityReference.Validate(cp));

            var ip = new PlacementProgram();
            ip.Instructions.Add(I(PlacementOpCode.ParentDistance, 0));
            ip.Instructions.Add(I(PlacementOpCode.BiomeWeight, 1));
            ip.Instructions.Add(I(PlacementOpCode.Mul, 2, 0, 1));
            ip.Instructions.Add(I(PlacementOpCode.Output, 0, 2));
            ctx.ParentDistance = F(0.5f);
            ctx.BiomeWeight = F(0.5f);
            Assert.Equal((ushort)16384, PlacementViabilityReference.Evaluate(ip, ctx));

            var np = new PlacementProgram();
            np.Instructions.Add(I(PlacementOpCode.Noise, 0, p0: F(0.1f), p1: 3));
            np.Instructions.Add(I(PlacementOpCode.Output, 0, 0));
            ctx.X = F(37.0f);
            ctx.Z = F(11.0f);
            ctx.NoiseSeed = 1;
            ushort n1 = PlacementViabilityReference.Evaluate(np, ctx);
            ctx.NoiseSeed = 2;
            ushort n2 = PlacementViabilityReference.Evaluate(np, ctx);
            Assert.NotEqual(n1, n2);
            Assert.NotEqual(PlacementViabilityReference.Hash(np), PlacementViabilityReference.Hash(ip));
        }

        // ---- プリセット(量子化 == native BuildPresetPlacementViability)----

        private static PlacementPresetViability SamplePreset() => new()
        {
            SlopeMinDeg = 0.0f, SlopeMaxDeg = 35.0f, SlopeFalloffDeg = 5.0f,
            HeightMin = 10.0f, HeightMax = 30.0f, HeightFalloff = 2.0f,
            DensityLayer = PlacementWorldDataLayer.Paint0,
        };

        [Fact]
        public void PresetQuantizer_EmitsNativeInstructionList()
        {
            PlacementProgram p = PlacementProgramQuantizer.Quantize(SamplePreset());
            var expected = new List<PlacementInstruction>
            {
                I(PlacementOpCode.WorldData, 0, layer: 1),
                I(PlacementOpCode.Remap, 0, 0, p0: 0, p1: 65536, p2: 0, p3: 5898240),
                I(PlacementOpCode.Range, 1, 0, p0: 0, p1: 2293760, p2: 327680),
                I(PlacementOpCode.WorldData, 2, layer: 0),
                I(PlacementOpCode.Range, 3, 2, p0: 655360, p1: 1966080, p2: 131072),
                I(PlacementOpCode.Mul, 4, 1, 3),
                I(PlacementOpCode.WorldData, 5, layer: 10),
                I(PlacementOpCode.Mul, 6, 4, 5),
                I(PlacementOpCode.Output, 0, 6),
            };
            Assert.Equal(expected, p.Instructions);
            Assert.Empty(p.CurvePoints);
            Assert.True(PlacementViabilityReference.Validate(p));

            PlacementPresetViability noDensity = SamplePreset();
            noDensity.DensityLayer = PlacementWorldDataLayer.None;
            PlacementProgram p2 = PlacementProgramQuantizer.Quantize(noDensity);
            Assert.Equal(7, p2.Instructions.Count);
            Assert.Equal(I(PlacementOpCode.Output, 0, 4), p2.Instructions[6]);
        }

        [Fact]
        public void PresetOnSyntheticWorldData_SlopeHeightDensity()
        {
            // 2×1 セクタ、1 m テクセル(129×129 サンプル + 境界共有)。左半分は平ら・高さ 20 m、右半分は 56° の急斜面。
            const int w = 2 * 128 + 1, h = 128 + 1;
            var height = new ushort[w * h];
            var slope = new byte[w * h];
            var paint = new byte[w * h];
            for (int z = 0; z < h; z++)
            {
                for (int x = 0; x < w; x++)
                {
                    int i = z * w + x;
                    height[i] = (ushort)(x < 128 ? 13107 : 65535);        // 20 m / 100 m
                    slope[i] = (byte)(x < 128 ? 0 : 159);                 // 0° / 56°
                    paint[i] = (byte)(z < 64 ? 255 : 0);
                }
            }
            var world = new PlacementWorldDataArrays { HeightOffset = 0, HeightScale = F(100.0f) };
            world.SetLayer(PlacementWorldDataLayer.Height, new PlacementWorldDataLayerArray(w, h, 128, height));
            world.SetLayer(PlacementWorldDataLayer.Slope, new PlacementWorldDataLayerArray(w, h, 128, slope));
            world.SetLayer(PlacementWorldDataLayer.Paint0, new PlacementWorldDataLayerArray(w, h, 128, paint));

            PlacementProgram p = PlacementProgramQuantizer.Quantize(SamplePreset());
            var ctx = PlacementViabilityContext.Default;
            ctx.WorldData = world;
            ctx.X = F(40.0f);
            ctx.Z = F(20.0f); // 平ら・高さ 20・密度 255
            Assert.Equal((ushort)65535, PlacementViabilityReference.Evaluate(p, ctx));
            ctx.Z = F(100.0f); // 密度 0
            Assert.Equal((ushort)0, PlacementViabilityReference.Evaluate(p, ctx));
            ctx.X = F(200.0f);
            ctx.Z = F(20.0f); // 傾斜 56° → 0
            Assert.Equal((ushort)0, PlacementViabilityReference.Evaluate(p, ctx));

            // 高さの双一次: 20 m の場所は offset + u16/65535 × scale ≈ 20 m(固定小数の切り捨て分だけ下)。
            Assert.True(PlacementViabilityReference.SampleWorldData(world, PlacementWorldDataLayer.Height, F(40.5f), F(20.25f), out int metres));
            Assert.InRange(metres, F(19.99f), F(20.0f));

            PlacementPresetViability noDensity = SamplePreset();
            noDensity.DensityLayer = PlacementWorldDataLayer.None;
            ctx.X = F(40.0f);
            ctx.Z = F(100.0f);
            Assert.Equal((ushort)65535, PlacementViabilityReference.Evaluate(PlacementProgramQuantizer.Quantize(noDensity), ctx));
        }

        // ---- グラフ → 命令列 ----

        private static PlacementGraphNode Node(PlacementNodeKind kind, params float[] parameters)
        {
            var n = new PlacementGraphNode { Kind = kind };
            n.Parameters.AddRange(parameters);
            return n;
        }

        private static void Link(PlacementGraphNode consumer, int pin, PlacementGraphNode source) =>
            consumer.Inputs.Add(new PlacementGraphLink { Pin = pin, Source = source.Id });

        [Fact]
        public void GraphCompiler_AllocatesRegisters_AndEvaluatesLikeNative()
        {
            var graph = new PlacementGraphAsset();
            PlacementGraphNode a = Node(PlacementNodeKind.Const, 0.25f);
            PlacementGraphNode b = Node(PlacementNodeKind.Const, 0.5f);
            PlacementGraphNode add = Node(PlacementNodeKind.Add);
            PlacementGraphNode mul = Node(PlacementNodeKind.Multiply);
            PlacementGraphNode output = Node(PlacementNodeKind.Output);
            PlacementGraphNode orphan = Node(PlacementNodeKind.Noise, 0.1f, 3); // Output から到達不能 = 発行されない
            Link(add, 0, a); Link(add, 1, b);
            Link(mul, 0, add); Link(mul, 1, b);
            Link(output, 0, mul);
            graph.Nodes.AddRange(new[] { output, mul, add, b, a, orphan });

            PlacementProgram p = PlacementGraphCompiler.Compile(graph);
            var expected = new List<PlacementInstruction>
            {
                I(PlacementOpCode.Const, 0, p0: F(0.25f)),
                I(PlacementOpCode.Const, 1, p0: F(0.5f)),
                I(PlacementOpCode.Add, 0, 0, 1),   // a の最終使用 → r0 を再利用
                I(PlacementOpCode.Mul, 0, 0, 1),   // add/b の最終使用
                I(PlacementOpCode.Output, 0, 0),
            };
            Assert.Equal(expected, p.Instructions);
            Assert.True(PlacementViabilityReference.Validate(p));
            // (0.25 + 0.5) × 0.5 = 0.375 = 24576 Q16.16
            Assert.Equal(PlacementFixed.ToU16Norm(24576), PlacementViabilityReference.Evaluate(p, PlacementViabilityContext.Default));
        }

        [Fact]
        public void GraphCompiler_CurveWorldDataAndErrors()
        {
            var graph = new PlacementGraphAsset();
            PlacementGraphNode slope = Node(PlacementNodeKind.WorldData, (float)PlacementWorldDataLayer.Slope);
            PlacementGraphNode curve = Node(PlacementNodeKind.Curve);
            curve.CurvePoints.AddRange(new[] { 0.0f, 1.0f, 0.5f, 0.0f });
            PlacementGraphNode output = Node(PlacementNodeKind.Output);
            Link(curve, 0, slope);
            Link(output, 0, curve);
            graph.Nodes.AddRange(new[] { slope, curve, output });
            PlacementProgram p = PlacementGraphCompiler.Compile(graph);
            Assert.Equal(new[] { 0, 65536, 32768, 0 }, p.CurvePoints);
            Assert.Equal(I(PlacementOpCode.Curve, 0, 0, p0: 0, p1: 2), p.Instructions[1]);
            Assert.True(PlacementViabilityReference.Validate(p));

            // 未接続 Output
            var unconnected = new PlacementGraphAsset();
            unconnected.Nodes.Add(Node(PlacementNodeKind.Output));
            Assert.Throws<PlacementGraphCompileException>(() => PlacementGraphCompiler.Compile(unconnected));
            // Output なし
            var noOutput = new PlacementGraphAsset();
            noOutput.Nodes.Add(Node(PlacementNodeKind.Const, 1.0f));
            Assert.Throws<PlacementGraphCompileException>(() => PlacementGraphCompiler.Compile(noOutput));
            // 循環
            var cyclic = new PlacementGraphAsset();
            PlacementGraphNode x = Node(PlacementNodeKind.Invert);
            PlacementGraphNode y = Node(PlacementNodeKind.Invert);
            PlacementGraphNode o = Node(PlacementNodeKind.Output);
            Link(x, 0, y); Link(y, 0, x); Link(o, 0, x);
            cyclic.Nodes.AddRange(new[] { x, y, o });
            Assert.Throws<PlacementGraphCompileException>(() => PlacementGraphCompiler.Compile(cyclic));
        }

        // ---- recipe('PLRC')----

        private static PlacementLayerDefinition TreeLayer(string name, Guid guid)
        {
            var layer = new PlacementLayerDefinition
            {
                LayerGuid = guid, Name = name, LatticeVersion = 2, Tier = PlacementTier.Baked, Essential = true,
                FootprintLog2 = 4, Density = 4.0f, ExclusionGroup = 3, PriorityRadius = 6.0f, Priority = -2,
                Preset = SamplePreset(), ChildCount = 3, ChildOffsetMax = 4.0f, RootPatchRadius = 1.5f, RootPatchHeight = 0.25f,
            };
            layer.Species.Add(new PlacementSpeciesDefinition
            {
                Mesh = new HardAssetId<StaticMeshAsset>(new AssetId(0x1122334455667788ul, 0x99AABBCCDDEEFF00ul)),
                Weight = 2.0f, Collider = PlacementColliderShape.Capsule, ColliderRadius = 2.0f, ColliderHalfHeight = 6.0f,
                SizeByViabilityMin = 0.5f, SizeByViabilityMax = 1.5f,
            });
            layer.Rules = new PlacementRulesDefinition
            {
                AlignToNormal = 0.5f, Yaw = PlacementYawMode.Slope, Collision = PlacementCollision.Static, Attempts = 3,
                ScaleMin = 0.8f, ScaleMax = 1.2f, Sink = 0.1f, MaxProtrusion = 2.0f, SlopeLimitDeg = 45.0f,
            };
            layer.Budget = new PlacementBudgetDefinition { MaxPerSector = 30, QualityTier = 1 };
            return layer;
        }

        private static (ulong Low, ulong High) ReadGuid(BinaryReader r) => (r.ReadUInt64(), r.ReadUInt64());

        [Fact]
        public void Recipe_WritesDocumentedLayout_AndReadsBack()
        {
            var parentGuid = Guid.NewGuid();
            var childGuid = Guid.NewGuid();
            PlacementLayerDefinition parent = TreeLayer("Trees", parentGuid);
            parent.Children.Add(childGuid);
            PlacementLayerDefinition child = TreeLayer("Bushes", childGuid);
            child.Species.Clear();
            child.Budget.MaxPerSector = 0; // 無制限
            child.Preset.DensityLayer = PlacementWorldDataLayer.None;

            // 植生セットのバイオーム = 表が Id 属性(Paint1 = 層 11)を指し、ID 7(セット単位 = 全レイヤー同じ)。
            byte[] bytes = PlacementRecipeWriter.Write(new[] { parent, child }, resolveGraph: null, new ZenEditor.Terrain.BiomeBinding(11, 7));
            // 12 + Σ(108 + 40 × species + 4 × children + 24 × instr + 4 × curvePoints)
            Assert.Equal(12 + (108 + 40 + 4 + 24 * 9) + (108 + 0 + 0 + 24 * 7), bytes.Length);

            using var r = new BinaryReader(new MemoryStream(bytes));
            Assert.Equal(0x43524C50u, r.ReadUInt32()); // 'PLRC'
            Assert.Equal(2u, r.ReadUInt32());                          // version 2(biomeLayer)
            Assert.Equal(2u, r.ReadUInt32());

            // layer 0
            Assert.Equal(PlacementGuid.ToLowHigh(parentGuid), ReadGuid(r));
            Assert.Equal(2u, r.ReadUInt32());                          // latticeVersion
            Assert.Equal((byte)0, r.ReadByte());                       // tier
            Assert.Equal((byte)1, r.ReadByte());                       // essential
            Assert.Equal((byte)4, r.ReadByte());                       // footprintLog2
            Assert.Equal((byte)7, r.ReadByte());                       // biomeId
            Assert.Equal(F(4.0f), r.ReadInt32());                      // density
            Assert.Equal((ushort)3, r.ReadUInt16());                   // exclusionGroup
            Assert.Equal((byte)11, r.ReadByte());                      // biomeLayer = Paint1
            Assert.Equal((byte)0, r.ReadByte());                       // pad
            Assert.Equal(F(6.0f), r.ReadInt32());                      // priorityRadius
            Assert.Equal(-2, r.ReadInt32());                           // priority
            Assert.Equal(1u, r.ReadUInt32());                          // speciesCount
            Assert.Equal((0x1122334455667788ul, 0x99AABBCCDDEEFF00ul), ReadGuid(r));
            Assert.Equal(F(2.0f), r.ReadInt32());                      // weight
            Assert.Equal((byte)1, r.ReadByte());                       // collider = Capsule
            Assert.Equal(0, r.ReadByte() | r.ReadByte() | r.ReadByte());
            Assert.Equal(F(2.0f), r.ReadInt32());
            Assert.Equal(F(6.0f), r.ReadInt32());
            Assert.Equal(F(0.5f), r.ReadInt32());
            Assert.Equal(F(1.5f), r.ReadInt32());
            // rules
            Assert.Equal(F(0.5f), r.ReadInt32());                      // alignToNormal
            Assert.Equal((byte)1, r.ReadByte());                       // yaw = Slope
            Assert.Equal((byte)1, r.ReadByte());                       // collision = Static
            Assert.Equal((byte)3, r.ReadByte());                       // attempts
            Assert.Equal((byte)0, r.ReadByte());
            Assert.Equal(F(0.8f), r.ReadInt32());
            Assert.Equal(F(1.2f), r.ReadInt32());
            Assert.Equal(F(0.1f), r.ReadInt32());
            Assert.Equal(F(2.0f), r.ReadInt32());
            Assert.Equal(PlacementRecipeWriter.SlopeLimitTan(45.0f), r.ReadInt32());
            Assert.InRange(PlacementRecipeWriter.SlopeLimitTan(45.0f), F(0.999f), F(1.001f));
            // budget
            Assert.Equal(30u, r.ReadUInt32());
            Assert.Equal((byte)1, r.ReadByte());
            Assert.Equal(0, r.ReadByte() | r.ReadByte() | r.ReadByte());
            // children
            Assert.Equal(1u, r.ReadUInt32());
            Assert.Equal(1u, r.ReadUInt32());                          // child = layer index 1
            Assert.Equal((byte)3, r.ReadByte());                       // childCountPerParent
            Assert.Equal(0, r.ReadByte() | r.ReadByte() | r.ReadByte());
            Assert.Equal(F(4.0f), r.ReadInt32());
            Assert.Equal(F(1.5f), r.ReadInt32());
            Assert.Equal(F(0.25f), r.ReadInt32());
            // instructions = プリセット 9 命令
            Assert.Equal(9u, r.ReadUInt32());
            PlacementProgram preset = PlacementProgramQuantizer.Quantize(SamplePreset());
            for (int i = 0; i < 9; i++)
            {
                var instr = new PlacementInstruction((PlacementOpCode)r.ReadByte(), r.ReadByte(), r.ReadByte(), r.ReadByte(), r.ReadByte(), r.ReadByte());
                Assert.Equal((ushort)0, r.ReadUInt16());
                instr = instr with { P0 = r.ReadInt32(), P1 = r.ReadInt32(), P2 = r.ReadInt32(), P3 = r.ReadInt32() };
                Assert.Equal(preset.Instructions[i], instr);
            }
            Assert.Equal(0u, r.ReadUInt32());                          // curvePointCount

            // layer 1: 無制限予算・種なし・密度層なし(7 命令)
            Assert.Equal(PlacementGuid.ToLowHigh(childGuid), ReadGuid(r));
            r.BaseStream.Seek(4 + 4 + 4 + 4 + 4 + 4, SeekOrigin.Current); // latticeVersion..priority
            Assert.Equal(0u, r.ReadUInt32());                          // speciesCount
            r.BaseStream.Seek(28, SeekOrigin.Current);                 // rules
            Assert.Equal(0xFFFFFFFFu, r.ReadUInt32());                 // maxPerSector = 無制限
            r.BaseStream.Seek(4, SeekOrigin.Current);
            Assert.Equal(0u, r.ReadUInt32());                          // childCount
            r.BaseStream.Seek(4 + 12, SeekOrigin.Current);
            Assert.Equal(7u, r.ReadUInt32());
            r.BaseStream.Seek(24 * 7, SeekOrigin.Current);
            Assert.Equal(0u, r.ReadUInt32());
            Assert.Equal(r.BaseStream.Length, r.BaseStream.Position);
        }

        [Fact]
        public void Recipe_UnresolvedChild_Throws_AndGraphOverridesPreset()
        {
            PlacementLayerDefinition layer = TreeLayer("Trees", Guid.NewGuid());
            layer.Children.Add(Guid.NewGuid());
            Assert.Throws<InvalidOperationException>(() => PlacementRecipeWriter.Write(new[] { layer }, null));

            var graph = new PlacementGraphAsset();
            PlacementGraphNode c = Node(PlacementNodeKind.Const, 1.0f);
            PlacementGraphNode o = Node(PlacementNodeKind.Output);
            Link(o, 0, c);
            graph.Nodes.AddRange(new[] { c, o });
            var graphId = new HardAssetId<PlacementGraphAsset>(AssetId.New());
            PlacementLayerDefinition graphLayer = TreeLayer("Rocks", Guid.NewGuid());
            graphLayer.Graph = graphId;
            PlacementProgram resolved = PlacementRecipeWriter.ResolveProgram(graphLayer, id => id == graphId ? graph : null);
            Assert.Equal(2, resolved.Instructions.Count);
            // 解決できなければプリセットへフォールバック
            Assert.Equal(9, PlacementRecipeWriter.ResolveProgram(graphLayer, _ => null).Instructions.Count);
        }

        // ---- 台帳('PLOV')----

        [Fact]
        public void Ledger_BinaryRoundTrip_MatchesNativeRecordLayout()
        {
            var entries = new List<PlacementOverrideEntry>
            {
                new() { CandidateIdValue = 0xFEDCBA9876543210ul, Op = PlacementOverrideOp.Delete, SectorX = -1, SectorZ = 4 },
                new()
                {
                    CandidateIdValue = 0x0123456789ABCDEFul, Op = PlacementOverrideOp.Move, LayerIndex = 2, SpeciesIndex = 1,
                    SectorX = 3, SectorZ = -7, X = 400.5f, Y = 12.25f, Z = -900.75f, Scale = 1.25f, Rotation = 0xC0FFEE11u, Seed = 0xBEEF,
                },
            };
            byte[] bytes = PlacementOverridesLevelExtension.ToBinary(entries);
            Assert.Equal(12 + 48 * 2, bytes.Length);
            using (var r = new BinaryReader(new MemoryStream(bytes)))
            {
                Assert.Equal(0x564F4C50u, r.ReadUInt32()); // 'PLOV'
                Assert.Equal(1u, r.ReadUInt32());
                Assert.Equal(2u, r.ReadUInt32());
                r.BaseStream.Seek(12 + 48, SeekOrigin.Begin);
                Assert.Equal(0x0123456789ABCDEFul, r.ReadUInt64()); // @0
                Assert.Equal((byte)1, r.ReadByte());                 // op @8
                Assert.Equal((byte)0, r.ReadByte());                 // reserved @9
                Assert.Equal((ushort)0xBEEF, r.ReadUInt16());        // seed @10
                Assert.Equal(2u, r.ReadUInt32());                    // layerIndex @12
                Assert.Equal(1u, r.ReadUInt32());                    // speciesIndex @16
                Assert.Equal(3, r.ReadInt32());                      // sectorX @20
                Assert.Equal(-7, r.ReadInt32());                     // sectorZ @24
                Assert.Equal(F(400.5f), r.ReadInt32());              // x @28
                Assert.Equal(F(12.25f), r.ReadInt32());              // y @32
                Assert.Equal(F(-900.75f), r.ReadInt32());            // z @36
                Assert.Equal(F(1.25f), r.ReadInt32());               // scale @40
                Assert.Equal(0xC0FFEE11u, r.ReadUInt32());           // rotation @44
            }
            List<PlacementOverrideEntry>? back = PlacementOverridesLevelExtension.FromBinary(bytes);
            Assert.NotNull(back);
            Assert.Equal(2, back!.Count);
            Assert.Equal(0xFEDCBA9876543210ul, back[0].CandidateIdValue);
            Assert.Equal(PlacementOverrideOp.Delete, back[0].Op);
            Assert.Equal(-1, back[0].SectorX);
            Assert.Equal(PlacementOverrideOp.Move, back[1].Op);
            Assert.Equal(400.5f, back[1].X);
            Assert.Equal(-900.75f, back[1].Z);
            Assert.Equal(1.25f, back[1].Scale);
            Assert.Equal(0xC0FFEE11u, back[1].Rotation);
            Assert.Equal((ushort)0xBEEF, back[1].Seed);
            Assert.Null(PlacementOverridesLevelExtension.FromBinary(bytes.AsSpan(0, 40)));
            Assert.Null(PlacementOverridesLevelExtension.FromBinary(new byte[12]));
        }

        [Fact]
        public void Ledger_JsonBlob_RoundTrips_WithCandidateIdAsString()
        {
            var ledger = new PlacementOverridesLedger();
            ledger.Entries.Add(new PlacementOverrideEntry { CandidateIdValue = ulong.MaxValue, Op = PlacementOverrideOp.Pin, X = 1.5f, Seed = 9 });
            byte[] json = PlacementOverridesLevelExtension.Encode(ledger);
            string text = System.Text.Encoding.UTF8.GetString(json);
            Assert.Contains("\"candidateId\":\"18446744073709551615\"", text);
            Assert.Contains("\"op\":\"Pin\"", text);
            PlacementOverridesLedger? back = PlacementOverridesLevelExtension.Decode(json);
            Assert.NotNull(back);
            Assert.Single(back!.Entries);
            Assert.Equal(ulong.MaxValue, back.Entries[0].CandidateIdValue);
            Assert.Equal(PlacementOverrideOp.Pin, back.Entries[0].Op);
            Assert.Equal(1.5f, back.Entries[0].X);
            Assert.Null(PlacementOverridesLevelExtension.Decode(System.Text.Encoding.UTF8.GetBytes("{ broken")));
            Assert.Null(PlacementOverridesLevelExtension.Decode(null));
        }

        // ---- アセットの直列化(ネストしたリスト・Guid 列・型付き参照)----

        [Fact]
        public void VegetationSetAsset_SerializesThroughZtfs()
        {
            var types = new AssetTypeRegistry();
            types.RegisterType(new AssetTypeDescriptor { Type = typeof(VegetationSetAsset), DisplayName = "Vegetation Set" });
            types.RegisterType(new AssetTypeDescriptor { Type = typeof(PlacementGraphAsset), DisplayName = "Placement Graph" });
            var serializer = new AssetSerializer(types);
            var childGuid = Guid.NewGuid();
            var biome = new VegetationSetAsset { Name = "Forest Trees", Biome = "Forest", WindProfile = VegetationWindProfile.Plants };
            PlacementLayerDefinition parent = TreeLayer("Trees", Guid.NewGuid());
            parent.Children.Add(childGuid);
            parent.Graph = new HardAssetId<PlacementGraphAsset>(new AssetId(5, 6));
            biome.Layers.Add(parent);
            biome.Layers.Add(TreeLayer("Bushes", childGuid));

            string path = Path.Combine(Path.GetTempPath(), "ZenBiome_" + Guid.NewGuid().ToString("N") + ".znasset");
            try
            {
                File.WriteAllBytes(path, serializer.Write(biome, AssetId.New(), editorMetadata: null));
                var loaded = serializer.Read(path) as VegetationSetAsset;
                Assert.NotNull(loaded);
                Assert.Equal("Forest Trees", loaded!.Name);
                Assert.Equal("Forest", loaded.Biome);
                Assert.Equal(VegetationWindProfile.Plants, loaded.WindProfile);
                Assert.Equal(2, loaded.Layers.Count);
                Assert.Equal(parent.LayerGuid, loaded.Layers[0].LayerGuid);
                Assert.Equal(childGuid, Assert.Single(loaded.Layers[0].Children));
                Assert.Equal(new AssetId(5, 6), loaded.Layers[0].Graph.Value);
                Assert.True(loaded.Layers[0].UsesGraph);
                Assert.False(loaded.Layers[1].UsesGraph);
                Assert.Equal(PlacementColliderShape.Capsule, Assert.Single(loaded.Layers[0].Species).Collider);
                Assert.Equal(0x1122334455667788ul, loaded.Layers[0].Species[0].Mesh.Value.Low);
                Assert.Equal(PlacementYawMode.Slope, loaded.Layers[0].Rules.Yaw);
                Assert.Equal(35.0f, loaded.Layers[0].Preset.SlopeMaxDeg);
                Assert.Equal(PlacementWorldDataLayer.Paint0, loaded.Layers[0].Preset.DensityLayer);
                Assert.Equal(30, loaded.Layers[0].Budget.MaxPerSector);
            }
            finally
            {
                if (File.Exists(path)) { File.Delete(path); }
            }
        }
    }
}
