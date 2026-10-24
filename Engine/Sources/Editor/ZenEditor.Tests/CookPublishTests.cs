using System;
using System.IO;
using System.Text;
using Xunit;
using ZenEditor.Core.Assets;

namespace ZenEditor.Tests
{
    /// <summary>
    /// AssetSystemV2 N0: cook 成果物のアトミック公開と、cook 決定性(原則 7)のゲート。
    /// </summary>
    public class CookPublishTests
    {
        private static string TempFile(string? content = null)
        {
            string path = Path.Combine(Path.GetTempPath(), "zen-cooktest-" + Guid.NewGuid().ToString("N"));
            if (content != null)
            {
                File.WriteAllText(path, content);
            }
            return path;
        }

        [Fact]
        public void Publish_ReplacesExistingOutput()
        {
            string finalPath = TempFile("old generation");
            string tempPath = AtomicAssetPublisher.MakeTempPath(finalPath);
            File.WriteAllText(tempPath, "new generation");
            try
            {
                Assert.True(AtomicAssetPublisher.TryPublish(tempPath, finalPath, out string? error), error);
                Assert.Equal("new generation", File.ReadAllText(finalPath));
                Assert.False(File.Exists(tempPath)); // temp は消えている(rename 済み)
            }
            finally
            {
                AtomicAssetPublisher.TryDelete(finalPath);
                AtomicAssetPublisher.TryDelete(tempPath);
            }
        }

        [Fact]
        public void Publish_MissingTempFails_AndKeepsOldGeneration()
        {
            // cook がクラッシュして temp が生まれなかったケース: 公開は失敗し、旧成果物は無傷で残る。
            string finalPath = TempFile("old generation");
            string tempPath = AtomicAssetPublisher.MakeTempPath(finalPath);
            try
            {
                Assert.False(AtomicAssetPublisher.TryPublish(tempPath, finalPath, out string? error));
                Assert.NotNull(error);
                Assert.Equal("old generation", File.ReadAllText(finalPath));
            }
            finally
            {
                AtomicAssetPublisher.TryDelete(finalPath);
            }
        }

        [Fact]
        public void Publish_TempIsAdjacentToFinal()
        {
            // atomic rename は同一ボリューム前提 → temp は必ず final の隣に作られる。
            string finalPath = Path.Combine(Path.GetTempPath(), "Cooked", "abc.znasset");
            string tempPath = AtomicAssetPublisher.MakeTempPath(finalPath);
            Assert.Equal(Path.GetDirectoryName(finalPath), Path.GetDirectoryName(tempPath));
            Assert.StartsWith(finalPath, tempPath, StringComparison.Ordinal);
        }

        //--- 決定性ゲート(原則 7): 同一入力からの cook はバイト同一であること。 ---

        private sealed class BytesAsset : Asset
        {
            public byte[] Data { get; set; } = Array.Empty<byte>();
        }

        /// <summary>決定的な cooker(入力のみから出力が決まる)。実 cooker が守るべき規約の見本。</summary>
        private sealed class DeterministicCooker : AssetCooker<BytesAsset>
        {
            public DeterministicCooker(IAssetTypeRegistry types) : base(types) { }

            public override AssetCookResult Cook(BytesAsset asset, AssetCookContext context)
            {
                File.WriteAllBytes(context.OutputPath, asset.Data);
                return AssetCookResult.Ok();
            }
        }

        /// <summary>原則 7 の禁止事項(タイムスタンプ等の混入)を意図的に犯す cooker。ゲートの陽性対照。</summary>
        private sealed class NondeterministicCooker : AssetCooker<BytesAsset>
        {
            public NondeterministicCooker(IAssetTypeRegistry types) : base(types) { }

            public override AssetCookResult Cook(BytesAsset asset, AssetCookContext context)
            {
                File.WriteAllBytes(context.OutputPath,
                    Encoding.UTF8.GetBytes(Guid.NewGuid().ToString())); // 禁止: 実行ごとに変わる値
                return AssetCookResult.Ok();
            }
        }

        /// <summary>同一アセットを 2 回 cook してバイト列を返す(決定性ゲートの共通ハーネス)。</summary>
        private static (byte[] First, byte[] Second) CookTwice<TAsset>(
            AssetCooker<TAsset> cooker, TAsset asset) where TAsset : Asset
        {
            string firstPath = TempFile();
            string secondPath = TempFile();
            try
            {
                Assert.True(cooker.Cook(asset, new AssetCookContext
                {
                    AssetFilePath = "ignored.znasset",
                    OutputPath = firstPath,
                }).Success);
                Assert.True(cooker.Cook(asset, new AssetCookContext
                {
                    AssetFilePath = "ignored.znasset",
                    OutputPath = secondPath,
                }).Success);
                return (File.ReadAllBytes(firstPath), File.ReadAllBytes(secondPath));
            }
            finally
            {
                AtomicAssetPublisher.TryDelete(firstPath);
                AtomicAssetPublisher.TryDelete(secondPath);
            }
        }

        [Fact]
        public void CookTwice_DeterministicCooker_IsByteIdentical()
        {
            var cooker = new DeterministicCooker(new AssetTypeRegistry());
            var asset = new BytesAsset { Data = Encoding.UTF8.GetBytes("stable payload") };
            (byte[] first, byte[] second) = CookTwice(cooker, asset);
            Assert.Equal(first, second);
        }

        [Fact]
        public void CookTwice_HarnessCatchesNondeterminism()
        {
            // ゲート自体が非決定性を検出できることの陽性対照(これが通らないならゲートは飾り)。
            var cooker = new NondeterministicCooker(new AssetTypeRegistry());
            var asset = new BytesAsset { Data = Array.Empty<byte>() };
            (byte[] first, byte[] second) = CookTwice(cooker, asset);
            Assert.NotEqual(first, second);
        }
    }
}
