using System;
using System.IO;
using System.Linq;
using System.Threading;
using System.Threading.Tasks;
using Xunit;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Material.Cook;

namespace ZenEditor.Tests
{
    /// <summary>
    /// CookService(cook の唯一の手順)の契約: 記録と product の一致・出力単位の排他・temp 経由の公開。
    /// キャッシュ監査(2026-09-27)の設計指摘 2/3 に対する固定。
    /// </summary>
    [Collection("EditorPaths")]
    public class CookServiceTests : IDisposable
    {
        private readonly string _root;

        public CookServiceTests()
        {
            _root = Path.Combine(Path.GetTempPath(), "zen-cooksvc-" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(_root);
            string projectFile = Path.Combine(_root, "Test.znproj");
            File.WriteAllText(projectFile, "{}");
            EditorPaths.ConfigureForProject(_root, projectFile);
        }

        public void Dispose()
        {
            try { Directory.Delete(_root, recursive: true); } catch (IOException) { }
        }

        private sealed class TestAsset : Asset
        {
        }

        private sealed class SlowCooker : IInProcessAssetCooker
        {
            public int Count;
            public int DelayMs;
            public Type AssetType => typeof(TestAsset);
            public string CacheStamp => "svc1";
            public object? CreateDefaultOptions() => null;
            public AssetCookResult Cook(AssetCookContext context)
            {
                Interlocked.Increment(ref Count);
                Assert.Contains(".cooking-", context.OutputPath); // cooker は temp へ書く(最終パスへ直接ではない)
                Thread.Sleep(DelayMs);
                var header = new AssetFileHeader { AssetId = new AssetId(7, 7), AssetTypeId = new AssetTypeId(0x_C00C_0002), SchemaVersion = 1 };
                AssetFile.Save(context.OutputPath, header, new byte[] { 9, 9, 9 });
                return AssetCookResult.Ok();
            }
        }

        private static CookService MakeService() => new(() => CookDependencyLocator.Unrooted);

        [Fact]
        public void EnsureCooked_PublishesProductAndRecordThatAgree_ThenReusesFresh()
        {
            string source = Path.Combine(_root, "src.znasset");
            File.WriteAllText(source, "src");
            string output = Path.Combine(_root, "Cooked", "out.znasset");
            var cooker = new SlowCooker();
            CookService service = MakeService();

            CookServiceResult first = service.EnsureCooked(new AssetId(7, 7), source, cooker, null, output);
            Assert.True(first.Success);
            Assert.Equal(CookReuse.Cooked, first.Reuse);
            Assert.Empty(Directory.GetFiles(Path.GetDirectoryName(output)!, "*.cooking-*")); // temp は残らない
            CookManifest record = CookManifest.TryLoad(output + CookManifest.Extension)!;
            Assert.Equal(CookManifest.HashFileHex(output), record.ProductHash); // 記録は product を指す

            CookServiceResult second = service.EnsureCooked(new AssetId(7, 7), source, cooker, null, output);
            Assert.Equal(CookReuse.Fresh, second.Reuse);
            Assert.Equal(1, cooker.Count);

            // 記録だけ古い世代(product が別の書き手に差し替えられた)→ 新鮮ではない → 実体から復元(cook しない)
            File.WriteAllBytes(output, new byte[] { 1, 2, 3 });
            CookServiceResult third = service.EnsureCooked(new AssetId(7, 7), source, cooker, null, output);
            Assert.Equal(CookReuse.DerivedCache, third.Reuse);
            Assert.Equal(record.ProductHash, CookManifest.HashFileHex(output));
            Assert.Equal(1, cooker.Count);
        }

        [Fact]
        public void EnsureCooked_IdMismatch_KeepsOldGeneration()
        {
            string source = Path.Combine(_root, "src.znasset");
            File.WriteAllText(source, "src");
            string output = Path.Combine(_root, "Cooked", "out.znasset");
            var cooker = new SlowCooker();
            CookService service = MakeService();
            Assert.True(service.EnsureCooked(new AssetId(7, 7), source, cooker, null, output).Success);
            byte[] good = File.ReadAllBytes(output);

            File.WriteAllText(source, "src-v2"); // stale にする
            CookServiceResult wrongId = service.EnsureCooked(new AssetId(8, 8), source, cooker, null, output);
            Assert.False(wrongId.Success);
            Assert.Contains(wrongId.Errors, e => e.Contains("id mismatch"));
            Assert.Equal(good, File.ReadAllBytes(output)); // 旧世代が残る
        }

        [Fact]
        public async Task EnsureCooked_SameOutputFromTwoServices_IsSerialized_CooksOnce()
        {
            string source = Path.Combine(_root, "src.znasset");
            File.WriteAllText(source, "src");
            string output = Path.Combine(_root, "Cooked", "out.znasset");
            var cooker = new SlowCooker { DelayMs = 150 };
            // 別プロセス(CLI とエディタ)を模擬: サービスもメモリ状態も別。共有するのは出力パスだけ。
            CookService a = MakeService();
            CookService b = MakeService();
            var start = new ManualResetEventSlim(false);
            Task<CookServiceResult> ta = Task.Run(() => { start.Wait(); return a.EnsureCooked(new AssetId(7, 7), source, cooker, null, output); });
            Task<CookServiceResult> tb = Task.Run(() => { start.Wait(); return b.EnsureCooked(new AssetId(7, 7), source, cooker, null, output); });
            start.Set();
            CookServiceResult[] results = await Task.WhenAll(ta, tb);
            Assert.All(results, r => Assert.True(r.Success));
            Assert.Equal(1, cooker.Count); // 後着は出力単位ロックで待ち、記録の照合で Fresh になる
            Assert.Contains(results, r => r.Reuse == CookReuse.Cooked);
            Assert.Contains(results, r => r.Reuse == CookReuse.Fresh);
        }

        [Fact]
        public void AssetCas_ReplacesBlobWhoseSizeDisagreesWithItsName()
        {
            string dir = Path.Combine(_root, "Cooked");
            Directory.CreateDirectory(dir);
            byte[] bytes = { 1, 2, 3, 4, 5, 6, 7, 8 };
            ContentHash hash = AssetCas.Store(dir, bytes);
            string path = AssetCas.ResolvePath(Path.Combine(dir, "x.znasset"), hash);
            File.WriteAllBytes(path, new byte[] { 1 }); // 名前は正しいが中身が違う(破損)
            AssetCas.Store(dir, bytes);
            Assert.Equal(bytes, File.ReadAllBytes(path)); // 修復された
        }

        [Fact]
        public void ShaderSourceSignature_ChangesWhenAModuleChanges()
        {
            string shaders = Path.Combine(_root, "Shaders");
            string modules = Path.Combine(shaders, "ZnShaders", "Core");
            Directory.CreateDirectory(modules);
            string file = Path.Combine(modules, "Math.slang");
            File.WriteAllText(file, "// v1");
            string before = MaterialCooker.ComputeShaderSourceSignature(shaders, null);
            Assert.Equal(before, MaterialCooker.ComputeShaderSourceSignature(shaders, null)); // 決定的

            File.WriteAllText(file, "// v2 longer");
            string after = MaterialCooker.ComputeShaderSourceSignature(shaders, null);
            Assert.NotEqual(before, after);

            File.WriteAllText(Path.Combine(modules, "New.slang"), "// added");
            Assert.NotEqual(after, MaterialCooker.ComputeShaderSourceSignature(shaders, null)); // 追加も検知
        }
    }
}
