using System;
using System.Collections.Generic;
using System.IO;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Serialization;
using ZenEditor.Primitives;
using ZenEditor.Terrain;

namespace ZenEditor.Tests
{
    /// <summary>
    /// セクタ差分ライブ反映(ProceduralLandscape.md §13.10)の門: Zen-TerrainCookHost.dll の ZenTerrainLiveDiff が返す
    /// 「新 − 旧」のセクタ差分が、同じ 2 つのソースを ZenCookTerrain で焼いた product の物理高さの差と**バイト一致**し、
    /// 距離場の新しい場が product の DistanceRoad ノード(LOD0)と一致する。触っていないセクタは返らない。
    /// DLL が無い環境(tools 未ビルド)では skip。
    /// </summary>
    public sealed class TerrainLiveDiffTests : IDisposable
    {
        private const int Side = 513; // 2×2 セクタ
        private readonly string _dir = Path.Combine(Path.GetTempPath(), "ZenTerrainLiveDiff_" + Guid.NewGuid().ToString("N"));

        public TerrainLiveDiffTests()
        {
            Directory.CreateDirectory(_dir);
        }

        [Fact]
        public void LiveDiff_MatchesFullCookPhysicsAndDistanceRoad()
        {
            if (!TerrainLiveDiff.IsAvailable(out _))
            {
                return;
            }
            AssetId id = AssetId.New();
            var serializer = new AssetSerializer(Types());
            TerrainAsset oldAsset = MakeAsset();
            TerrainAsset newAsset = MakeAsset();
            TerrainEditLayer? road = newAsset.AddGeneratedLayer(TerrainEditLayerKind.Splines, "Road");
            Assert.NotNull(road);
            newAsset.Splines.Add(new TerrainSpline
            {
                Kind = TerrainSplineKind.Road,
                LayerId = road!.Id,
                Blend = TerrainPatchBlend.Alpha,
                Points =
                {
                    new TerrainSplinePoint { X = 40.0f, Z = 60.0f, HalfWidth = 4.0f, Shoulder = 3.0f, Height = 30.0f },
                    new TerrainSplinePoint { X = 200.0f, Z = 90.0f, HalfWidth = 4.0f, Shoulder = 3.0f, Height = 30.0f },
                },
            });
            // 旧にも同じ層(空)を持たせる = 層構成は同じで生成物だけ違う(実機の同期と同じ形)。
            TerrainEditLayer? oldRoad = oldAsset.AddGeneratedLayer(TerrainEditLayerKind.Splines, "Road");
            Assert.NotNull(oldRoad);
            oldRoad!.Id = road.Id;

            string oldSrc = Path.Combine(_dir, "old.znasset");
            string newSrc = Path.Combine(_dir, "new.znasset");
            File.WriteAllBytes(oldSrc, serializer.Write(oldAsset, id, editorMetadata: null));
            File.WriteAllBytes(newSrc, serializer.Write(newAsset, id, editorMetadata: null));

            // 全体 cook(DLL の同じ関数)。
            string oldCooked = Path.Combine(_dir, "old.cooked.znasset");
            string newCooked = Path.Combine(_dir, "new.cooked.znasset");
            var log = new List<string>();
            Assert.Equal(0, NativeTerrainCook.Cook(oldSrc, oldCooked, log));
            Assert.Equal(0, NativeTerrainCook.Cook(newSrc, newCooked, log));
            float[] oldPhysics = ReadPhysics(oldCooked, out _);
            float[] newPhysics = ReadPhysics(newCooked, out AssetFileHeader newHeader);
            Assert.Equal(4 * 257 * 257, oldPhysics.Length);

            TerrainLiveDiffResult diff = TerrainLiveDiff.Run(oldSrc, newSrc);
            Assert.True(diff.Success, string.Join("\n", diff.Log));

            // 高さ: 返ったセクタは物理高さの差と一致、返らなかったセクタは差 0。
            var returned = new HashSet<int>();
            foreach (TerrainLiveSectorOffsets s in diff.Sectors)
            {
                int ordinal = s.SectorZ * 2 + s.SectorX;
                returned.Add(ordinal);
                bool any = false;
                for (int i = 0; i < 257 * 257; i++)
                {
                    float expected = newPhysics[ordinal * 257 * 257 + i] - oldPhysics[ordinal * 257 * 257 + i];
                    Assert.Equal(expected, s.Offsets[i]);
                    any |= s.Offsets[i] != 0.0f;
                }
                Assert.True(any, "変化の無いセクタが返った");
            }
            Assert.NotEmpty(diff.Sectors);
            for (int ordinal = 0; ordinal < 4; ordinal++)
            {
                if (returned.Contains(ordinal))
                {
                    continue;
                }
                for (int i = 0; i < 257 * 257; i++)
                {
                    Assert.Equal(oldPhysics[ordinal * 257 * 257 + i], newPhysics[ordinal * 257 * 257 + i]);
                }
            }

            // 距離場: DistanceRoad(slot 7)が返り、触れるセクタの LOD0 ノード(257²)が product のいずれかの chunk とバイト一致する
            // (ノード record の並びは LOD0 先頭ではないので、全 257² chunk から探す)。道が通るセクタは 255 だけではない。
            TerrainLiveFieldUpdate? field = diff.Fields.Find(f => f.Slot == 7);
            Assert.True(field != null, "DistanceRoad が返らない: fields=" + diff.Fields.Count + " chunks=" + newHeader.BulkChunks.Count
                + Environment.NewLine + string.Join(Environment.NewLine, diff.Log));
            Assert.Equal(Side, field!.Width);
            Assert.True(field.X1 > field.X0 && field.Z1 > field.Z0);
            List<int> touched = field.TouchedSectors(2, 2);
            Assert.NotEmpty(touched);
            var productNodes = new List<byte[]>();
            foreach (BulkChunkRef chunk in newHeader.BulkChunks)
            {
                if (chunk.Size == 257UL * 257UL)
                {
                    productNodes.Add(AssetFile.ReadBulkChunk(newCooked, chunk));
                }
            }
            bool anyRoad = false;
            foreach (int sector in touched)
            {
                int sx = sector % 2, sz = sector / 2;
                byte[] node = TerrainPaintBrush.BuildNodeTexture(field.Field, field.Width, field.Height, 0, sx, sz);
                anyRoad |= Array.Exists(node, v => v < 255);
                Assert.Contains(productNodes, chunk => chunk.AsSpan().SequenceEqual(node));
            }
            Assert.True(anyRoad, "道の距離場が全部 255(種が無い)");
        }

        [Fact]
        public void LiveDiff_NoChange_ReturnsNothing()
        {
            if (!TerrainLiveDiff.IsAvailable(out _))
            {
                return;
            }
            var serializer = new AssetSerializer(Types());
            string a = Path.Combine(_dir, "a.znasset");
            string b = Path.Combine(_dir, "b.znasset");
            AssetId id = AssetId.New();
            File.WriteAllBytes(a, serializer.Write(MakeAsset(), id, editorMetadata: null));
            File.WriteAllBytes(b, serializer.Write(MakeAsset(), id, editorMetadata: null));
            TerrainLiveDiffResult diff = TerrainLiveDiff.Run(a, b);
            Assert.True(diff.Success, string.Join("\n", diff.Log));
            Assert.Empty(diff.Sectors);
            Assert.Empty(diff.Fields);
        }

        private static AssetTypeRegistry Types()
        {
            var types = new AssetTypeRegistry();
            types.RegisterType(new AssetTypeDescriptor { Type = typeof(TerrainAsset), DisplayName = "Terrain" });
            return types;
        }

        private static TerrainAsset MakeAsset()
        {
            byte[] raw = new byte[Side * Side * 2];
            for (int z = 0; z < Side; z++)
            {
                for (int x = 0; x < Side; x++)
                {
                    double v = 0.5 + 0.25 * Math.Sin(x * 0.03) * Math.Cos(z * 0.025);
                    ushort u = (ushort)Math.Clamp((int)(v * 65535.0), 0, 65535);
                    int i = (z * Side + x) * 2;
                    raw[i] = (byte)(u & 0xFF);
                    raw[i + 1] = (byte)(u >> 8);
                }
            }
            return new TerrainAsset
            {
                SourceFormat = TerrainSourceFormat.R16,
                SourceWidth = Side,
                SourceHeight = Side,
                HeightScale = 50.0f,
                HeightOffset = -10.0f,
                SourceFile = new AssetBulkData(raw),
            };
        }

        private static float[] ReadPhysics(string cooked, out AssetFileHeader header)
        {
            Assert.True(AssetFile.TryReadHeader(cooked, out header));
            byte[] bytes = AssetFile.ReadBulkChunk(cooked, header.BulkChunks[header.BulkChunks.Count - 1]);
            var floats = new float[bytes.Length / 4];
            Buffer.BlockCopy(bytes, 0, floats, 0, bytes.Length);
            return floats;
        }

        public void Dispose()
        {
            try { Directory.Delete(_dir, recursive: true); } catch { }
        }
    }
}
