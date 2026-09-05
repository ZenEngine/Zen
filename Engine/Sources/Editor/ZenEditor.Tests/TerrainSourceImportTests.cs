using System;
using Xunit;
using ZenEditor.Core.Assets;

namespace ZenEditor.Tests
{
    /// <summary>ハイトマップ取り込み(形式判定・寸法・セクタ自動)の単体検証。デコードは cook 側なので C# はヘッダのみ。</summary>
    public sealed class TerrainSourceImportTests
    {
        // 2×2 16bit グレー PNG(python で生成した最小 fixture。ImageTests の HeightmapDecodeTest と同一)。
        private static readonly byte[] Png16 =
        {
            0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0x00, 0x00, 0x00, 0x0D, 0x49, 0x48, 0x44, 0x52,
            0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x02, 0x10, 0x00, 0x00, 0x00, 0x00, 0x07, 0x4D, 0x8E,
            0xBB, 0x00, 0x00, 0x00, 0x12, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9C, 0x63, 0x60, 0x60, 0xF8, 0xFF,
            0x9F, 0xA1, 0x81, 0x81, 0x81, 0x11, 0x00, 0x0E, 0xFE, 0x02, 0x80, 0x07, 0x91, 0xDD, 0x9F, 0x00,
            0x00, 0x00, 0x00, 0x49, 0x45, 0x4E, 0x44, 0xAE, 0x42, 0x60, 0x82,
        };

        [Fact]
        public void Png16_IsDetectedWithDimensions()
        {
            var asset = new TerrainAsset();
            Assert.Null(TerrainSourceImport.ApplyHeightmapBytes(asset, Png16, "h.png"));
            Assert.Equal(TerrainSourceFormat.Png16, asset.SourceFormat);
            Assert.Equal(2, asset.SourceWidth);
            Assert.Equal(2, asset.SourceHeight);
            Assert.Equal(0, asset.SectorsX); // 自動
            Assert.NotNull(asset.SourceFile);
            Assert.True(asset.HasHeightmap);
            Assert.Equal("h.png", asset.SourceFileName);
        }

        [Fact]
        public void RawR16_SquareIsInferred_NonSquareIsRejected()
        {
            var asset = new TerrainAsset();
            Assert.Null(TerrainSourceImport.ApplyHeightmapBytes(asset, new byte[4 * 4 * 2], "h.r16"));
            Assert.Equal(TerrainSourceFormat.R16, asset.SourceFormat);
            Assert.Equal(4, asset.SourceWidth);
            Assert.NotNull(TerrainSourceImport.ApplyHeightmapBytes(new TerrainAsset(), new byte[4 * 3 * 2], "h.r16"));
        }

        [Fact]
        public void Exr_IsDetectedByMagic_DimensionsLeftToCook()
        {
            byte[] exr = new byte[64];
            exr[0] = 0x76; exr[1] = 0x2F; exr[2] = 0x31; exr[3] = 0x01;
            var asset = new TerrainAsset();
            Assert.Null(TerrainSourceImport.ApplyHeightmapBytes(asset, exr, "h.exr"));
            Assert.Equal(TerrainSourceFormat.Exr, asset.SourceFormat);
            Assert.Equal(0, asset.SourceWidth);
        }

        [Fact]
        public void MaterialIds_MustBePngAndMatchSize()
        {
            var asset = new TerrainAsset();
            Assert.Null(TerrainSourceImport.ApplyHeightmapBytes(asset, Png16, "h.png"));
            Assert.Null(TerrainSourceImport.ApplyMaterialIdBytes(asset, Png16, "ids.png"));
            Assert.NotNull(asset.MaterialIdFile);
            Assert.NotNull(TerrainSourceImport.ApplyMaterialIdBytes(asset, new byte[16], "ids.bin"));
            asset.SourceWidth = 3; // 寸法不一致
            Assert.NotNull(TerrainSourceImport.ApplyMaterialIdBytes(asset, Png16, "ids.png"));
        }
    }
}
