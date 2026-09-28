// 焼き recipe('PLRC')のシリアライザ。焼きホスト(native)はこのレイアウトをバイト単位で読む。
//
// レイアウト(すべて little-endian。列挙した以外のアラインメント/パディングは無い):
//   magic u32 = 'PLRC'(0x43524C50)
//   version u32 = 2(v2 = exclusionGroup の後ろの pad の先頭 u8 が biomeLayer。native は v1 も読む)
//   layerCount u32
//   per layer:
//     layerGuid    16 B = low u64 LE, high u64 LE(= native zen::Guid { low, high }。C# Guid → AssetId と同じ写像:
//                         Guid.TryWriteBytes の先頭 8 B を LE u64 = low、後半 8 B を LE u64 = high)
//     latticeVersion u32
//     tier u8, essential u8, footprintLog2 u8, biomeId u8
//     density i32(Q16.16)
//     exclusionGroup u16, biomeLayer u8(バイオームの格納層 = PlacementWorldDataLayer。14 = BiomeId / 10..13 = Id 属性), pad u8 = 0
//     priorityRadius i32(Q16.16), priority i32
//     speciesCount u32
//     per species(40 B):
//       meshGuid 16 B(low u64, high u64 = AssetId.Low/High)
//       weight i32(Q16.16)
//       collider u8, pad u8×3 = 0
//       colliderRadius i32, colliderHalfHeight i32, sizeMin i32, sizeMax i32(Q16.16)
//     rules(28 B):
//       alignToNormal i32(Q16.16)
//       yaw u8, collision u8, attempts u8, pad u8 = 0
//       scaleMin i32, scaleMax i32, sink i32, maxProtrusion i32, slopeLimitTan i32(Q16.16。0 = 制限なし)
//     budget(8 B):
//       maxPerSector u32(0xFFFFFFFF = 無制限), qualityTier u8, pad u8×3 = 0
//     childCount u32, child layer indices u32[childCount](同じ recipe 内の layer index)
//     childCountPerParent u8, pad u8×3 = 0
//     childOffsetMax i32, rootPatchRadius i32, rootPatchHeight i32(Q16.16)
//     instrCount u32
//     per instruction(24 B):
//       op u8, dst u8, a u8, b u8, c u8, layer u8, pad u16 = 0
//       p0 i32, p1 i32, p2 i32, p3 i32
//     curvePointCount u32, curvePoints i32[curvePointCount](Q16.16。(x, y) 対の平坦列)
using System;
using System.Collections.Generic;
using System.IO;
using ZenEditor.Core.Assets;
using ZenEditor.Primitives;
using ZenEditor.Placement.Compile;
using ZenEditor.Placement.Model;
using ZenEditor.Placement.Reference;
using ZenEditor.Terrain;

namespace ZenEditor.Placement.Recipe
{
    /// <summary>C# Guid ⇄ native Guid { low, high } の写像(AssetId と同じ)。</summary>
    public static class PlacementGuid
    {
        public static (ulong Low, ulong High) ToLowHigh(Guid guid)
        {
            Span<byte> bytes = stackalloc byte[16];
            guid.TryWriteBytes(bytes);
            return (System.Buffers.Binary.BinaryPrimitives.ReadUInt64LittleEndian(bytes),
                System.Buffers.Binary.BinaryPrimitives.ReadUInt64LittleEndian(bytes[8..]));
        }

        public static Guid FromLowHigh(ulong low, ulong high)
        {
            Span<byte> bytes = stackalloc byte[16];
            System.Buffers.Binary.BinaryPrimitives.WriteUInt64LittleEndian(bytes, low);
            System.Buffers.Binary.BinaryPrimitives.WriteUInt64LittleEndian(bytes[8..], high);
            return new Guid(bytes);
        }
    }

    /// <summary>recipe の書き手。レイヤーの viability はグラフ(解決できたとき)かプリセットを命令列に落として同梱する。</summary>
    public static class PlacementRecipeWriter
    {
        public const uint Magic = 0x43524C50u; // 'PLRC'
        public const uint Version = 2;
        public const uint UnlimitedPerSector = 0xFFFFFFFFu;

        /// <summary>
        /// <paramref name="layers"/> の順が recipe の layer index。子参照(LayerGuid)は同じ列の中で解決する(見つからなければ例外)。
        /// <paramref name="resolveGraph"/> = グラフ参照の解決(null を返すとプリセットへフォールバック)。
        /// <paramref name="biome"/> = 植生セットのバイオーム(<see cref="TerrainBiomeTable.Resolve"/> 済み。null = どこでも)を全レイヤーへ。
        /// </summary>
        public static byte[] Write(IReadOnlyList<PlacementLayerDefinition> layers, Func<AssetId, PlacementGraphAsset?>? resolveGraph,
            BiomeBinding? biome = null)
        {
            var bindings = new BiomeBinding[layers.Count];
            Array.Fill(bindings, biome ?? BiomeBinding.Any);
            return Write(layers, resolveGraph, bindings);
        }

        /// <summary>複数の植生セットを連結した列(焼き)用: レイヤーごとのバイオーム(<paramref name="biomes"/>[i] = layers[i] のセットのもの)。</summary>
        public static byte[] Write(IReadOnlyList<PlacementLayerDefinition> layers, Func<AssetId, PlacementGraphAsset?>? resolveGraph,
            IReadOnlyList<BiomeBinding> biomes)
        {
            if (biomes.Count != layers.Count)
            {
                throw new ArgumentException($"biome bindings ({biomes.Count}) must match layers ({layers.Count}).", nameof(biomes));
            }
            var indexOf = new Dictionary<Guid, int>();
            for (int i = 0; i < layers.Count; i++)
            {
                indexOf[layers[i].LayerGuid] = i;
            }
            using var stream = new MemoryStream();
            using var w = new BinaryWriter(stream);
            w.Write(Magic);
            w.Write(Version);
            w.Write((uint)layers.Count);
            for (int i = 0; i < layers.Count; i++)
            {
                WriteLayer(w, layers[i], indexOf, ResolveProgram(layers[i], resolveGraph), biomes[i]);
            }
            w.Flush();
            return stream.ToArray();
        }

        /// <summary>レイヤーの viability 命令列(グラフ優先、無ければプリセット)。</summary>
        public static PlacementProgram ResolveProgram(PlacementLayerDefinition layer, Func<AssetId, PlacementGraphAsset?>? resolveGraph)
        {
            if (layer.Graph.IsValid && resolveGraph != null)
            {
                PlacementGraphAsset? graph = resolveGraph(layer.Graph);
                if (graph != null)
                {
                    return PlacementGraphCompiler.Compile(graph);
                }
            }
            return PlacementProgramQuantizer.Quantize(layer.Preset);
        }

        private static void WriteGuid(BinaryWriter w, Guid guid)
        {
            (ulong low, ulong high) = PlacementGuid.ToLowHigh(guid);
            w.Write(low);
            w.Write(high);
        }

        private static void WriteLayer(BinaryWriter w, PlacementLayerDefinition layer, Dictionary<Guid, int> indexOf, PlacementProgram program,
            BiomeBinding biome)
        {
            // 格納層は u8 の層だけ(専用 BiomeId か Id 属性 = Paint0..3)。ID は 1..254、255 = 指定なし。
            bool paintLayer = biome.Layer >= (int)PlacementWorldDataLayer.Paint0 && biome.Layer <= (int)PlacementWorldDataLayer.Paint3;
            if (biome.Layer != (int)PlacementWorldDataLayer.BiomeId && !paintLayer)
            {
                throw new InvalidOperationException($"Biome storage layer {biome.Layer} is not BiomeId or Paint0..3.");
            }
            if (biome.Id < 1 || biome.Id > 255)
            {
                throw new InvalidOperationException($"Biome id {biome.Id} is out of range 1..255.");
            }
            WriteGuid(w, layer.LayerGuid);
            w.Write((uint)layer.LatticeVersion);
            w.Write((byte)layer.Tier);
            w.Write((byte)(layer.Essential ? 1 : 0));
            w.Write(PlacementQuantize.ToU8(layer.FootprintLog2));
            w.Write((byte)biome.Id);
            w.Write(PlacementQuantize.ToFixed(layer.Density));
            w.Write(PlacementQuantize.ToU16(layer.ExclusionGroup));
            w.Write((byte)biome.Layer);
            w.Write((byte)0);
            w.Write(PlacementQuantize.ToFixed(layer.PriorityRadius));
            w.Write(layer.Priority);

            w.Write((uint)layer.Species.Count);
            foreach (PlacementSpeciesDefinition s in layer.Species)
            {
                w.Write(s.Mesh.Value.Low);
                w.Write(s.Mesh.Value.High);
                w.Write(PlacementQuantize.ToFixed(s.Weight));
                w.Write((byte)s.Collider);
                w.Write((byte)0); w.Write((byte)0); w.Write((byte)0);
                w.Write(PlacementQuantize.ToFixed(s.ColliderRadius));
                w.Write(PlacementQuantize.ToFixed(s.ColliderHalfHeight));
                w.Write(PlacementQuantize.ToFixed(s.SizeByViabilityMin));
                w.Write(PlacementQuantize.ToFixed(s.SizeByViabilityMax));
            }

            PlacementRulesDefinition r = layer.Rules;
            w.Write(PlacementQuantize.ToFixed(r.AlignToNormal));
            w.Write((byte)r.Yaw);
            w.Write((byte)r.Collision);
            w.Write((byte)Math.Clamp(r.Attempts, 1, 8));
            w.Write((byte)0);
            w.Write(PlacementQuantize.ToFixed(r.ScaleMin));
            w.Write(PlacementQuantize.ToFixed(r.ScaleMax));
            w.Write(PlacementQuantize.ToFixed(r.Sink));
            w.Write(PlacementQuantize.ToFixed(r.MaxProtrusion));
            w.Write(SlopeLimitTan(r.SlopeLimitDeg));

            w.Write(layer.Budget.MaxPerSector <= 0 ? UnlimitedPerSector : (uint)layer.Budget.MaxPerSector);
            w.Write((byte)Math.Clamp(layer.Budget.QualityTier, 0, 2));
            w.Write((byte)0); w.Write((byte)0); w.Write((byte)0);

            w.Write((uint)layer.Children.Count);
            foreach (Guid child in layer.Children)
            {
                if (!indexOf.TryGetValue(child, out int index))
                {
                    throw new InvalidOperationException($"Layer '{layer.Name}' refers to child layer {child} that is not in the recipe.");
                }
                w.Write((uint)index);
            }
            w.Write(PlacementQuantize.ToU8(layer.ChildCount));
            w.Write((byte)0); w.Write((byte)0); w.Write((byte)0);
            w.Write(PlacementQuantize.ToFixed(layer.ChildOffsetMax));
            w.Write(PlacementQuantize.ToFixed(layer.RootPatchRadius));
            w.Write(PlacementQuantize.ToFixed(layer.RootPatchHeight));

            w.Write((uint)program.Instructions.Count);
            foreach (PlacementInstruction i in program.Instructions)
            {
                w.Write((byte)i.Op);
                w.Write(i.Dst);
                w.Write(i.A);
                w.Write(i.B);
                w.Write(i.C);
                w.Write(i.Layer);
                w.Write((ushort)0);
                w.Write(i.P0);
                w.Write(i.P1);
                w.Write(i.P2);
                w.Write(i.P3);
            }
            w.Write((uint)program.CurvePoints.Count);
            foreach (int p in program.CurvePoints)
            {
                w.Write(p);
            }
        }

        /// <summary>傾斜上限(度)→ tan(Q16.16)。0 以下 = 制限なし(0)。90 以上は飽和。</summary>
        public static int SlopeLimitTan(float degrees)
        {
            if (degrees <= 0.0f) return 0;
            if (degrees >= 89.9f) return PlacementFixed.Max;
            return PlacementQuantize.ToFixed((float)Math.Tan(degrees * Math.PI / 180.0));
        }
    }
}
