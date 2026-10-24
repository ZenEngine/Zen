using System;
using System.IO;
using System.Linq;
using Xunit;
using ZenEditor.Core.Assets;

namespace ZenEditor.Tests
{
    /// <summary>
    /// AssetCookDriver の product 封筒一元処理の不変条件:
    /// 「product の ImportMap ⊇ source の実行時参照(EditorOnly 除く)」かつ
    /// 「Dependencies は product の Hard ImportMap から導出される」。
    /// これが崩れると ReferenceViewer(source)とランタイム(product)の依存がズレる。
    /// </summary>
    public class AssetCookDriverTests : IDisposable
    {
        private readonly string _root;

        public AssetCookDriverTests()
        {
            _root = Path.Combine(Path.GetTempPath(), "zen-cookdriver-" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(_root);
        }

        public void Dispose()
        {
            try { Directory.Delete(_root, recursive: true); } catch (IOException) { }
        }

        private sealed class EnvelopeTestAsset : Asset
        {
        }

        /// <summary>payload/bulk だけ書く cooker(封筒はドライバの責務、の契約どおりの最小実装)。</summary>
        private sealed class BareCooker : IInProcessAssetCooker
        {
            public required Func<AssetCookContext, AssetCookResult> OnCook { get; init; }
            public Type AssetType => typeof(EnvelopeTestAsset);
            public string CacheStamp => "test1";
            public object? CreateDefaultOptions() => null;
            public AssetCookResult Cook(AssetCookContext context) => OnCook(context);
        }

        private static readonly AssetId HardA = new(0xA1, 0xA2);
        private static readonly AssetId HardB = new(0xB1, 0xB2);
        private static readonly AssetId EditorOnlyC = new(0xC1, 0xC2);

        private (string SourcePath, string OutputPath) WriteSource(byte[]? registryMeta = null)
        {
            string sourcePath = Path.Combine(_root, "source.znasset");
            var header = new AssetFileHeader
            {
                AssetId = new AssetId(0x1111, 0x2222),
                AssetTypeId = new AssetTypeId(0x_C00C_0002),
                SchemaVersion = 1,
                RegistryMeta = registryMeta,
            };
            header.Imports.Add(new AssetImport(HardA, AssetRefKind.Hard));
            header.Imports.Add(new AssetImport(HardB, AssetRefKind.Hard));
            header.Imports.Add(new AssetImport(EditorOnlyC, AssetRefKind.EditorOnly));
            AssetFile.Save(sourcePath, header, new byte[] { 1, 2, 3 });
            return (sourcePath, Path.Combine(_root, "product.znasset"));
        }

        private static AssetCookResult WriteBareProduct(AssetCookContext context)
        {
            var header = new AssetFileHeader
            {
                AssetId = new AssetId(0x1111, 0x2222),
                AssetTypeId = new AssetTypeId(0x_C00C_0003),
                SchemaVersion = 1,
            };
            AssetFile.Save(context.OutputPath, header, new byte[] { 9, 9, 9 });
            return AssetCookResult.Ok();
        }

        [Fact]
        public void 封筒転写_ImportMapとRegistryMetaがsourceからproductへ引き継がれる()
        {
            byte[] meta = { 0x5A, 0x54, 0x46, 0x53, 0x01, 0x00 }; // 中身は不透明でよい(転写のみ検証)
            (string sourcePath, string outputPath) = WriteSource(meta);
            var cooker = new BareCooker { OnCook = WriteBareProduct };

            AssetCookResult result = AssetCookDriver.Cook(
                cooker, new AssetCookContext { AssetFilePath = sourcePath, OutputPath = outputPath });

            Assert.True(result.Success);
            Assert.True(AssetFile.TryReadHeader(outputPath, out AssetFileHeader product));
            // 実行時参照(Hard)は転写、EditorOnly は product に出ない(設計 §2)。
            Assert.Contains(product.Imports, import => import.Id == HardA && import.Kind == AssetRefKind.Hard);
            Assert.Contains(product.Imports, import => import.Id == HardB && import.Kind == AssetRefKind.Hard);
            Assert.DoesNotContain(product.Imports, import => import.Id == EditorOnlyC);
            Assert.Equal(meta, product.RegistryMeta);
            // 依存は product の Hard ImportMap から導出される。
            Assert.Contains(HardA, result.Dependencies);
            Assert.Contains(HardB, result.Dependencies);
            Assert.DoesNotContain(EditorOnlyC, result.Dependencies);
        }

        [Fact]
        public void 封筒転写_cookerが書いたImportMapは保持されsourceと合流する()
        {
            (string sourcePath, string outputPath) = WriteSource();
            var cookerWritten = new AssetId(0xD1, 0xD2);
            var cooker = new BareCooker
            {
                OnCook = context =>
                {
                    var header = new AssetFileHeader
                    {
                        AssetId = new AssetId(0x1111, 0x2222),
                        AssetTypeId = new AssetTypeId(0x_C00C_0003),
                        SchemaVersion = 1,
                    };
                    header.Imports.Add(new AssetImport(cookerWritten, AssetRefKind.Hard));
                    // source と同じ id を cooker が別 kind で書いた場合は cooker 行が勝つ(重複追加しない)。
                    header.Imports.Add(new AssetImport(HardA, AssetRefKind.Soft));
                    AssetFile.Save(context.OutputPath, header, new byte[] { 9 });
                    return AssetCookResult.Ok();
                },
            };

            AssetCookResult result = AssetCookDriver.Cook(
                cooker, new AssetCookContext { AssetFilePath = sourcePath, OutputPath = outputPath });

            Assert.True(result.Success);
            Assert.True(AssetFile.TryReadHeader(outputPath, out AssetFileHeader product));
            Assert.Contains(product.Imports, import => import.Id == cookerWritten && import.Kind == AssetRefKind.Hard);
            Assert.Contains(product.Imports, import => import.Id == HardB); // source から補完
            Assert.Single(product.Imports, import => import.Id == HardA); // 合流は id で dedupe
            Assert.Equal(AssetRefKind.Soft, product.Imports.Single(import => import.Id == HardA).Kind);
            Assert.Contains(cookerWritten, result.Dependencies);
        }

        [Fact]
        public void 封筒転写_ZNASでない出力はそのまま通す()
        {
            (string sourcePath, string outputPath) = WriteSource();
            var cooker = new BareCooker
            {
                OnCook = context =>
                {
                    File.WriteAllBytes(context.OutputPath, new byte[] { 0xFF, 0xFF }); // 封筒なし出力
                    return AssetCookResult.Ok();
                },
            };

            AssetCookResult result = AssetCookDriver.Cook(
                cooker, new AssetCookContext { AssetFilePath = sourcePath, OutputPath = outputPath });

            Assert.True(result.Success);
            Assert.Equal(new byte[] { 0xFF, 0xFF }, File.ReadAllBytes(outputPath));
        }
    }
}
