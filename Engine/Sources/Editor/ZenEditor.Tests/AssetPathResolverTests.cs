using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Threading;
using System.Threading.Tasks;
using Xunit;
using ZenEditor.App;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;

namespace ZenEditor.Tests
{
    /// <summary>
    /// AssetSystemV2 N0: cook-on-resolve 経路(AssetPathResolver)の統合検証。
    /// temp 経由の atomic publish / 出力検証 / 同一 id の直列化 / 循環ガード。
    /// </summary>
    [Collection("EditorPaths")]
    public class AssetPathResolverTests : IDisposable
    {
        private readonly string _root;

        public AssetPathResolverTests()
        {
            _root = Path.Combine(Path.GetTempPath(), "zen-resolver-" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(_root);
            // EditorPaths.IntermediateDir を一時プロジェクト配下へ(Cooked 出力先)。
            // ConfigureForProject は .znproj の実在を要求する(無ければプロジェクト無し扱い)。
            string projectFile = Path.Combine(_root, "Test.znproj");
            File.WriteAllText(projectFile, "{}");
            EditorPaths.ConfigureForProject(_root, projectFile);
        }

        public void Dispose()
        {
            try { Directory.Delete(_root, recursive: true); } catch (IOException) { }
        }

        //--- fakes ---------------------------------------------------------------------------

        private sealed class CookedTestAsset : Asset
        {
        }

        private sealed class FakeRegistry : IAssetRegistry
        {
            public readonly Dictionary<AssetId, AssetRecord> Records = new();
            public IEnumerable<AssetRecord> Enumerate() => Records.Values;
            public bool TryGetAsset(string virtualPath, out AssetRecord record)
            {
                record = Records.Values.FirstOrDefault(r => r.Path == virtualPath);
                return record.AssetId.IsValid;
            }
            public bool TryGetAsset(AssetId id, out AssetRecord record) => Records.TryGetValue(id, out record);
        }

        private sealed class FakeMount : IContentMount
        {
            public readonly Dictionary<string, string> Map = new();
            public IReadOnlyList<PathPair> Roots => Array.Empty<PathPair>();
            public bool TryResolve(string virtualPath, out string filePath) => Map.TryGetValue(virtualPath, out filePath!);
        }

        /// <summary>cook 本体を差し替えられる cooker(temp パスの観測・遅延・再入をテストが注入する)。</summary>
        private sealed class HookCooker : AssetCooker<CookedTestAsset>
        {
            public Func<AssetCookContext, AssetCookResult>? OnCook;
            public int CookCount;
            public readonly List<string> OutputPaths = new();

            public HookCooker(IAssetTypeRegistry types) : base(types) { }

            public override AssetCookResult Cook(CookedTestAsset asset, AssetCookContext context)
                => CookCore(context);

            // AssetCooker<T>.Cook(context) はソースをデシリアライズするため、テストでは
            // driver 経由の呼び出しに割り込んで直接 CookCore を呼ばせる(ソースはダミーバイト)。
            public AssetCookResult CookCore(AssetCookContext context)
            {
                Interlocked.Increment(ref CookCount);
                lock (OutputPaths) { OutputPaths.Add(context.OutputPath); }
                return OnCook?.Invoke(context) ?? WriteValid(context);
            }

            public static AssetCookResult WriteValidTo(AssetCookContext context, AssetId id)
            {
                var header = new AssetFileHeader { AssetId = id, AssetTypeId = new AssetTypeId(0x_C00C_0001), SchemaVersion = 1 };
                AssetFile.Save(context.OutputPath, header, new byte[] { 1, 2, 3 });
                return AssetCookResult.Ok();
            }

            private AssetCookResult WriteValid(AssetCookContext context) =>
                WriteValidTo(context, CurrentId);

            public AssetId CurrentId; // WriteValid が焼く identity(テストが設定)
        }

        // AssetCooker<T> は Cook(context) でソースを読む。テストのソースはダミーバイトなので、
        // IInProcessAssetCooker を直接実装してデシリアライズを回避する薄い代理を挟む。
        private sealed class DirectCooker : IInProcessAssetCooker
        {
            public required HookCooker Inner { get; init; }
            public Type AssetType => typeof(CookedTestAsset);
            public string CacheStamp => "test1";
            public object? CreateDefaultOptions() => null;
            public AssetCookResult Cook(AssetCookContext context) => Inner.CookCore(context);
        }

        //--- 構成ヘルパ ----------------------------------------------------------------------

        private (AssetPathResolver Resolver, FakeRegistry Registry, HookCooker Cooker, AssetId Id, string FinalPath)
            MakeResolver()
        {
            var types = new AssetTypeRegistry();
            var cooker = new HookCooker(types);
            var registry = new FakeRegistry();
            var mount = new FakeMount();

            var id = new AssetId(0x1111, 0x2222);
            cooker.CurrentId = id;
            AssetTypeId wireId = AssetTypeId.Of(typeof(CookedTestAsset)); // registry の wire id 導出と一致させる
            string sourcePath = Path.Combine(_root, "source.znasset");
            File.WriteAllText(sourcePath, "dummy-source");

            registry.Records[id] = new AssetRecord("/Game/Test", id, wireId);
            mount.Map["/Game/Test"] = sourcePath;
            types.RegisterType(new AssetTypeDescriptor
            {
                Type = typeof(CookedTestAsset),
                DisplayName = "CookedTest",
                Cooker = new DirectCooker { Inner = cooker },
                RuntimeUsesCookedOutput = true,
            });

            var resolver = new AssetPathResolver(registry, mount, types, new LogService());
            string finalPath = Path.GetFullPath(Path.Combine(EditorPaths.IntermediateDir, "Cooked", id + ".znasset"));
            return (resolver, registry, cooker, id, finalPath);
        }

        //--- tests ---------------------------------------------------------------------------

        [Fact]
        public void Resolve_CooksViaTempAndPublishesAtomically()
        {
            var (resolver, _, cooker, id, finalPath) = MakeResolver();

            Assert.True(resolver.TryResolve(id, out string path, out _));
            Assert.Equal(finalPath, path);
            Assert.True(File.Exists(finalPath));

            // cooker が受け取ったのは最終パスではなく隣接 temp(直書き禁止の検証)。
            string cookOutput = Assert.Single(cooker.OutputPaths);
            Assert.NotEqual(finalPath, cookOutput);
            Assert.StartsWith(finalPath + ".cooking-", cookOutput, StringComparison.Ordinal);
            Assert.False(File.Exists(cookOutput)); // publish 済み = temp は残らない

            // 公開物は検証済み envelope。
            Assert.True(AssetFile.TryReadHeader(finalPath, out AssetFileHeader header));
            Assert.Equal(id, header.AssetId);
        }

        [Fact]
        public void Resolve_RejectsOutputWithWrongIdentity_AndKeepsOldGeneration()
        {
            var (resolver, _, cooker, id, finalPath) = MakeResolver();

            // 1 回目: 正常に公開(旧世代を作る)。
            Assert.True(resolver.TryResolve(id, out _, out _));
            byte[] oldGeneration = File.ReadAllBytes(finalPath);

            // ソースを変えて再 cook を誘発しつつ、別 identity を焼く壊れた cooker にする。
            File.WriteAllText(Path.Combine(_root, "source.znasset"), "changed-source");
            cooker.OnCook = ctx => HookCooker.WriteValidTo(ctx, new AssetId(0xDEAD, 0xBEEF));

            Assert.False(resolver.TryResolve(id, out _, out _)); // 公開前検証で拒否
            Assert.Equal(oldGeneration, File.ReadAllBytes(finalPath)); // 旧世代は無傷
            Assert.Empty(Directory.GetFiles(Path.GetDirectoryName(finalPath)!, "*.cooking-*")); // temp 残骸なし
        }

        [Fact]
        public void Resolve_FailedCookKeepsOldGeneration()
        {
            var (resolver, _, cooker, id, finalPath) = MakeResolver();
            Assert.True(resolver.TryResolve(id, out _, out _));
            byte[] oldGeneration = File.ReadAllBytes(finalPath);

            File.WriteAllText(Path.Combine(_root, "source.znasset"), "changed-source-2");
            cooker.OnCook = _ => AssetCookResult.Fail("simulated cook failure");

            Assert.False(resolver.TryResolve(id, out _, out _));
            Assert.Equal(oldGeneration, File.ReadAllBytes(finalPath));
        }

        [Fact]
        public async Task Resolve_SameIdConcurrently_CooksExactlyOnce()
        {
            var (resolver, _, cooker, id, _) = MakeResolver();
            var start = new ManualResetEventSlim(false);
            cooker.OnCook = ctx =>
            {
                Thread.Sleep(50); // cook を遅くして競合窓を広げる
                return HookCooker.WriteValidTo(ctx, id);
            };

            Task<bool>[] tasks = Enumerable.Range(0, 4).Select(worker => Task.Run(() =>
            {
                start.Wait();
                return resolver.TryResolve(id, out _, out _);
            })).ToArray();
            start.Set();
            bool[] results = await Task.WhenAll(tasks);

            Assert.All(results, Assert.True);
            Assert.Equal(1, cooker.CookCount); // per-id 直列化 + double-check で 1 回だけ
        }

        //--- N4: 自動依存記録 / マニフェスト / 派生キャッシュ --------------------------------

        [Fact]
        public void Resolve_OpenedSourceDependency_TriggersRecookOnChange()
        {
            var (resolver, _, cooker, id, finalPath) = MakeResolver();
            string nested = Path.Combine(_root, "nested.bin");
            File.WriteAllText(nested, "nested-v1");
            cooker.OnCook = ctx =>
            {
                _ = ctx.OpenSource(nested); // 焼き込みソース(自動記録)
                return HookCooker.WriteValidTo(ctx, id);
            };

            Assert.True(resolver.TryResolve(id, out _, out _));
            Assert.Equal(1, cooker.CookCount);

            // 自分のソース不変・依存も不変 → 再 cook しない(メモリ/マニフェスト鮮度)。
            Assert.True(resolver.TryResolve(id, out _, out _));
            Assert.Equal(1, cooker.CookCount);

            // 依存だけ変更 → マニフェストのハッシュ照合で stale → 再 cook(BakedSources 手動申告なし)。
            File.WriteAllText(nested, "nested-v2");
            Assert.True(resolver.TryResolve(id, out _, out _));
            Assert.Equal(2, cooker.CookCount);

            // マニフェストが staticKey+依存+product ハッシュを記録している。
            CookManifest? manifest = CookManifest.TryLoad(finalPath + CookManifest.Extension);
            Assert.NotNull(manifest);
            Assert.Contains(manifest!.Dependencies, d => string.Equals(
                d.Path, Path.GetFullPath(nested), StringComparison.OrdinalIgnoreCase));
            Assert.Equal(CookManifest.HashFileHex(finalPath), manifest.ProductHash);
        }

        [Fact]
        public void Resolve_DerivedCacheHit_SkipsCook()
        {
            var (resolver, _, cooker, id, finalPath) = MakeResolver();
            Assert.True(resolver.TryResolve(id, out _, out _));
            Assert.Equal(1, cooker.CookCount);
            byte[] cookedBytes = File.ReadAllBytes(finalPath);

            // cooked+マニフェストを破棄(ブランチ切替/Intermediate 掃除の模擬)。派生キャッシュだけ残る。
            File.Delete(finalPath);
            File.Delete(finalPath + CookManifest.Extension);

            // 新しい resolver(メモリキャッシュなし)でも、cook せずキャッシュから復元される。
            var (resolver2, _, cooker2, _, _) = MakeResolverReusing(id);
            Assert.True(resolver2.TryResolve(id, out string path, out _));
            Assert.Equal(0, cooker2.CookCount); // ← cook がスキップされた(派生キャッシュヒット)
            Assert.Equal(cookedBytes, File.ReadAllBytes(path));
            Assert.NotNull(CookManifest.TryLoad(path + CookManifest.Extension)); // マニフェストも復元
        }

        /// <summary>既存ソース/レジストリ構成のまま、新しい resolver+cooker を作る(セッション再起動の模擬)。</summary>
        private (AssetPathResolver Resolver, FakeRegistry Registry, HookCooker Cooker, AssetId Id, string FinalPath)
            MakeResolverReusing(AssetId id)
        {
            var types = new AssetTypeRegistry();
            var cooker = new HookCooker(types) { CurrentId = id };
            var registry = new FakeRegistry();
            var mount = new FakeMount();
            AssetTypeId wireId = AssetTypeId.Of(typeof(CookedTestAsset));
            registry.Records[id] = new AssetRecord("/Game/Test", id, wireId);
            mount.Map["/Game/Test"] = Path.Combine(_root, "source.znasset");
            types.RegisterType(new AssetTypeDescriptor
            {
                Type = typeof(CookedTestAsset),
                DisplayName = "CookedTest",
                Cooker = new DirectCooker { Inner = cooker },
                RuntimeUsesCookedOutput = true,
            });
            var resolver = new AssetPathResolver(registry, mount, types, new LogService());
            string finalPath = Path.GetFullPath(Path.Combine(EditorPaths.IntermediateDir, "Cooked", id + ".znasset"));
            return (resolver, registry, cooker, id, finalPath);
        }

        [Fact]
        public void Resolve_ReentrantSameId_FailsAsCycle()
        {
            var (resolver, _, cooker, id, _) = MakeResolver();
            bool? innerResult = null;
            cooker.OnCook = ctx =>
            {
                // cook 中に同一 id を再解決する(循環データの模擬)。ガードが false で止めること。
                innerResult = resolver.TryResolve(id, out _, out _);
                return HookCooker.WriteValidTo(ctx, id);
            };

            Assert.True(resolver.TryResolve(id, out _, out _)); // 外側は成功(cook 自体は完走)
            Assert.False(innerResult); // 内側の再入は循環として拒否された
            Assert.Equal(1, cooker.CookCount); // 無限再帰していない
        }

        [Fact]
        public void ProductSchemaStamp_ChangesWithSchemaContent()
        {
            // 純関数(ComputeFor)の性質: 無し="none" / 内容変更・ファイル追加で必ず変わる。
            string schemaDir = Path.Combine(_root, "schema-stamp-unit");
            Assert.Equal("none", ProductSchemaStamp.ComputeFor(schemaDir)); // ディレクトリ無し

            Directory.CreateDirectory(schemaDir);
            Assert.Equal("none", ProductSchemaStamp.ComputeFor(schemaDir)); // 空ディレクトリ

            File.WriteAllText(Path.Combine(schemaDir, "Engine.schema.json"), "{ \"v\": 1 }");
            string first = ProductSchemaStamp.ComputeFor(schemaDir);
            Assert.NotEqual("none", first);

            File.WriteAllText(Path.Combine(schemaDir, "Engine.schema.json"), "{ \"v\": 2 }");
            string changed = ProductSchemaStamp.ComputeFor(schemaDir);
            Assert.NotEqual(first, changed); // 内容変更で変わる

            File.WriteAllText(Path.Combine(schemaDir, "EditorRuntime.schema.json"), "{ \"v\": 1 }");
            Assert.NotEqual(changed, ProductSchemaStamp.ComputeFor(schemaDir)); // ファイル追加でも変わる
        }

        [Fact]
        public void Resolve_RecooksWhenProductLayoutVersionChanges()
        {
            // EngineDir(=テスト root)配下に schema.json を置く → ProductSchemaStamp が staticKey に混ざる。
            // 「ランタイム product レイアウトが変わったら、ソース不変でも cooked が stale になり再 cook される」
            // = serialize 移行型の「新ランタイム×旧 cooked=version 不一致で何も映らない」クラスの回帰防止。
            string schemaDir = Path.Combine(_root, "Intermediate", "Generated", "Schema");
            Directory.CreateDirectory(schemaDir);
            File.WriteAllText(Path.Combine(schemaDir, "Engine.schema.json"), "{ \"layout\": 1 }");
            ProductSchemaStamp.ResetForTests();
            try
            {
                var (resolver1, _, cooker1, id, finalPath) = MakeResolver();
                Assert.True(resolver1.TryResolve(id, out _, out _));
                Assert.Equal(1, cooker1.CookCount); // 初回 cook

                // 対照: schema 不変なら新しい resolver(メモリキャッシュ無し)でもディスクマニフェストが
                // 効いて再 cook しない。
                var (resolver2, _, cooker2, _, _) = MakeResolverReusing(id);
                Assert.True(resolver2.TryResolve(id, out _, out _));
                Assert.Equal(0, cooker2.CookCount);

                // product レイアウト版だけ変える(ソース/設定/CacheStamp は不変)→ staticKey が変わり再 cook。
                File.WriteAllText(Path.Combine(schemaDir, "Engine.schema.json"), "{ \"layout\": 2 }");
                ProductSchemaStamp.ResetForTests();
                var (resolver3, _, cooker3, _, _) = MakeResolverReusing(id);
                Assert.True(resolver3.TryResolve(id, out _, out _));
                Assert.Equal(1, cooker3.CookCount); // 再 cook された
                Assert.True(File.Exists(finalPath));
            }
            finally
            {
                ProductSchemaStamp.ResetForTests(); // 後続テストへ一時 schema のスタンプを残さない
            }
        }
    }
}
