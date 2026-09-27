using System;
using System.Collections.Generic;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Mathematics;
using ZenEditor.Terrain;

namespace ZenEditor.Tests
{
    /// <summary>
    /// 地形ボリューム(TerrainPatchComponent → TerrainAsset.Patches。ProceduralLandscape.md §13.15)の純ロジック:
    /// 座標の換算(原点・回転・スケール)、属性名 → スロット、Patches 層の自動追加、手置きの温存、無変更 = false。
    /// </summary>
    public sealed class TerrainPatchSyncTests
    {
        private static TerrainAsset NewTerrain(int samples = 257) =>
            new TerrainAsset { SourceWidth = samples, SourceHeight = samples, OriginX = 100.0f, OriginY = 10.0f, OriginZ = -50.0f };

        private static TerrainAttributeTable Attributes()
        {
            TerrainAttributeTable table = TerrainAttributeTable.CreateDefault();
            return table; // Density = slot 0
        }

        [Fact]
        public void Apply_ConvertsTransformResolvesAttributeAndAddsPatchesLayer()
        {
            TerrainAsset terrain = NewTerrain();
            var source = new TerrainPatchSource
            {
                Tag = TerrainPatchSync.TagOf(7, 9),
                Shape = TerrainPatchShape.RoundedRect,
                HalfSizeX = 10.0f,
                HalfSizeZ = 5.0f,
                CornerRadius = 2.0f,
                Falloff = 0.3f,
                Priority = 2,
                AffectHeight = true,
                HeightBlend = TerrainPatchBlend.Alpha,
                MaterialId = 3,
                PaintAttribute = "Density",
                PaintValue = 0,
                PaintBlend = TerrainPatchBlend.Alpha,
                World = new TerrainEntityTransform(new Vector3(1130.0f, 25.0f, 20.0f), Quaternion.FromRotationY(MathF.PI / 2.0f), new Vector3(2.0f, 1.0f, 1.0f)),
            };
            Assert.True(TerrainPatchSync.Apply(terrain, new Vector3(1000.0f, 0.0f, 0.0f), new[] { source }, Attributes()));
            TerrainPatch patch = Assert.Single(terrain.Patches);
            Assert.Equal(30.0f, patch.CenterX, 3);   // 1130 − (1000 + 100)
            Assert.Equal(70.0f, patch.CenterZ, 3);   // 20 − (−50)
            Assert.Equal(20.0f, patch.HalfSizeX, 3); // 10 × scale 2
            Assert.Equal(5.0f, patch.HalfSizeZ, 3);
            Assert.Equal(15.0f, patch.HeightValue, 3); // 25 − (0 + 10)
            Assert.Equal(TerrainPatchBlend.Alpha, patch.Blend);
            Assert.Equal(3, patch.MaterialId);
            Assert.Equal(0, patch.PaintSlot);
            Assert.Equal(0, patch.PaintValue);
            Assert.Equal(TerrainPatchShape.RoundedRect, patch.Shape);
            Assert.True(patch.IsComponentGenerated);
            Assert.True(Math.Abs(Math.Abs(patch.RotationDeg) - 90.0f) < 0.5f, $"rotation={patch.RotationDeg}");
            TerrainEditLayer layer = Assert.Single(terrain.EditLayers);
            Assert.Equal(TerrainEditLayerKind.Patches, layer.Kind);
            Assert.Equal(TerrainPatchSync.VolumesLayerName, layer.Name);
            // 無変更 = false。
            Assert.False(TerrainPatchSync.Apply(terrain, new Vector3(1000.0f, 0.0f, 0.0f), new[] { source }, Attributes()));
        }

        [Fact]
        public void Apply_PaintOnlyVolumeDoesNotAddLayerAndKeepsHandPlacedPatches()
        {
            TerrainAsset terrain = NewTerrain();
            terrain.Patches.Add(new TerrainPatch { CenterX = 1, CenterZ = 1, Tag = "hand" });
            terrain.Patches.Add(new TerrainPatch { CenterX = 2, CenterZ = 2, Tag = TerrainPatch.ComponentTagPrefix + "stale" });
            var paintOnly = new TerrainPatchSource
            {
                Tag = TerrainPatchSync.TagOf(1, 2),
                PaintAttribute = "Density",
                PaintValue = 255,
                PaintBlend = TerrainPatchBlend.Max,
                World = new TerrainEntityTransform(new Vector3(150.0f, 0.0f, 0.0f), Quaternion.Identity, Vector3.One),
            };
            Assert.True(TerrainPatchSync.Apply(terrain, Vector3.Zero, new[] { paintOnly }, Attributes()));
            Assert.Empty(terrain.EditLayers); // 高さ/マテリアルに触らない = Patches 層は要らない
            Assert.Equal(2, terrain.Patches.Count);
            Assert.Equal("hand", terrain.Patches[0].Tag);
            TerrainPatch generated = terrain.Patches[1];
            Assert.Equal(TerrainPatchBlend.Additive, generated.Blend); // 高さは Additive 0 = 変えない
            Assert.Equal(0.0f, generated.HeightValue);
            Assert.Equal(255, generated.MaterialId);
            Assert.Equal(TerrainPatchBlend.Max, generated.PaintBlend);
            Assert.Equal(255, generated.PaintValue);
            // 無い属性名は塗らない。
            var unknown = new TerrainPatchSource { Tag = TerrainPatchSync.TagOf(1, 3), PaintAttribute = "NoSuch", PaintValue = 9 };
            Assert.True(TerrainPatchSync.Apply(terrain, Vector3.Zero, new[] { unknown }, Attributes()));
            Assert.Equal(-1, terrain.Patches[1].PaintSlot);
            // 空にすると生成分だけ消える。
            Assert.True(TerrainPatchSync.Apply(terrain, Vector3.Zero, Array.Empty<TerrainPatchSource>(), Attributes()));
            Assert.Single(terrain.Patches);
            Assert.Equal("hand", terrain.Patches[0].Tag);
        }

        /// <summary>塗るだけ / 高さだけのボリュームはセクタ差分で出せる = cook 専用の指紋を変えない。マテリアル ID を持つものは変える。</summary>
        [Fact]
        public void CookOnlySignatureIgnoresDiffablePatchChanges()
        {
            TerrainAsset terrain = NewTerrain();
            string before = TerrainLiveCook.ComputeCookOnlySignature(terrain);
            terrain.Patches.Add(new TerrainPatch { CenterX = 10, CenterZ = 10, HalfSizeX = 5, HalfSizeZ = 5, PaintSlot = 0, PaintValue = 255, Tag = TerrainPatch.ComponentTagPrefix + "1/2" });
            terrain.Patches.Add(new TerrainPatch { CenterX = 40, CenterZ = 40, HalfSizeX = 5, HalfSizeZ = 5, HeightValue = 12.0f, Tag = TerrainPatch.ComponentTagPrefix + "1/3" });
            Assert.Equal(before, TerrainLiveCook.ComputeCookOnlySignature(terrain));
            terrain.Patches[0].MaterialId = 4;
            Assert.NotEqual(before, TerrainLiveCook.ComputeCookOnlySignature(terrain));
        }

        [Fact]
        public void CloneListCopiesPaintFields()
        {
            var patch = new TerrainPatch { PaintSlot = 2, PaintValue = 77, PaintBlend = TerrainPatchBlend.Min, Tag = "x" };
            List<TerrainPatch> clones = TerrainPatch.CloneList(new[] { patch });
            Assert.NotSame(patch, clones[0]);
            Assert.Equal(2, clones[0].PaintSlot);
            Assert.Equal(77, clones[0].PaintValue);
            Assert.Equal(TerrainPatchBlend.Min, clones[0].PaintBlend);
        }
    }
}
