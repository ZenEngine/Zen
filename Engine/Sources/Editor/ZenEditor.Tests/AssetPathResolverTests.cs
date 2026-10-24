using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Threading;
using System.Threading.Tasks;
using Xunit;
using ZenEditor.App;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Diagnostics;
using ZenEditor.Core.Services;
using ZenEditor.Core.Sync;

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
        private readonly List<string> _extraRoots = new();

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
            foreach (string extra in _extraRoots)
            {
                try { Directory.Delete(extra, recursive: true); } catch (IOException) { }
            }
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

        private sealed record Rig(
            AssetPathResolver Resolver, FakeRegistry Registry, FakeMount Mount, HookCooker Cooker, AssetId Id, string FinalPath);

        /// <summary>登録済みソース(<paramref name="root"/>/source.znasset)に対する resolver 一式(セッション開始の模擬)。</summary>
        private static Rig MakeRig(string root, AssetId id, bool writeSource)
        {
            var types = new AssetTypeRegistry();
            var cooker = new HookCooker(types) { CurrentId = id };
            var registry = new FakeRegistry();
            var mount = new FakeMount();
            AssetTypeId wireId = AssetTypeId.Of(typeof(CookedTestAsset));
            string sourcePath = Path.Combine(root, "source.znasset");
            if (writeSource)
            {
                File.WriteAllText(sourcePath, "dummy-source");
            }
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
            return new Rig(resolver, registry, mount, cooker, id, finalPath);
        }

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

        /// <summary>
        /// 同じ id の cook を待つ側は**スレッドを止めない**(EditorPerfMeasurement.md §11)。cook を止めたまま同じ id を 64 回
        /// 呼ぶ: 呼び出しはすべて未完了の Task をすぐ返す(旧実装の per-id Monitor なら 2 回目の呼び出しで呼び出し元が止まる)。
        /// 解放すると全員が同じ結果を受け、cook は 1 回だけ。
        /// </summary>
        [Fact]
        public async Task ResolveAsync_JoinersAwaitTheRunningCookWithoutBlocking()
        {
            var (resolver, _, cooker, id, finalPath) = MakeResolver();
            using var cookStarted = new ManualResetEventSlim(false);
            using var release = new ManualResetEventSlim(false);
            cooker.OnCook = ctx =>
            {
                cookStarted.Set();
                release.Wait(TimeSpan.FromSeconds(30));
                return HookCooker.WriteValidTo(ctx, id);
            };

            Task<ResolvedAssetPath?>[] calls;
            try
            {
                var watch = Stopwatch.StartNew();
                // 合流の数 = 今のワーカー数 + 256(同期に待つ実装なら、今いるワーカーと 5 秒の注入では捌き切れない数)。
                int joiners = ThreadPool.ThreadCount + 256;
                calls = Enumerable.Range(0, joiners).Select(_ => resolver.ResolveAsync(id)).ToArray();
                watch.Stop();
                Assert.True(cookStarted.Wait(TimeSpan.FromSeconds(10)), "the leader never started cooking");
                Assert.True(watch.Elapsed < TimeSpan.FromSeconds(5), $"calls blocked the caller ({watch.Elapsed})");
                Assert.All(calls, call => Assert.False(call.IsCompleted)); // 全員が待っている(cook は止めてある)
                // 合流者はスレッドプールのワーカーを持たない: cook を止めたまま、後から積んだ無関係な仕事がすぐ終わる。
                // 「ワーカーの中で先行を同期に待つ」実装だと、合流がワーカーを全部塞ぎ、塞ぎ切れない残りが待ち行列の先頭に並ぶので、
                // 後から積んだ仕事は cook を解放するまで動かない(合流の数を今のワーカー数より 256 多くしてある = 5 秒の注入でも足りない)。
                Task[] probes = Enumerable.Range(0, Math.Max(2, Environment.ProcessorCount * 2)).Select(_ => Task.Run(() => { })).ToArray();
                Assert.True(Task.WaitAll(probes, TimeSpan.FromSeconds(5)), "joiners occupy the thread pool workers");
            }
            finally
            {
                release.Set(); // 失敗しても cook を止めたままにしない
            }

            ResolvedAssetPath?[] results = await Task.WhenAll(calls);
            Assert.All(results, result => Assert.Equal(finalPath, result?.AbsolutePath));
            Assert.Equal(1, cooker.CookCount);
        }

        /// <summary>
        /// UI スレッド(継続を回さない SynchronizationContext)から同期の TryResolve で合流しても戻ってくる
        /// (待ちの継続が UI のコンテキストへ送られて、UI 自身がそれを待つ形にならない)。
        /// </summary>
        [Fact]
        public void TryResolve_JoiningFromAThreadWithANonPumpingContext_Returns()
        {
            var (resolver, _, cooker, id, finalPath) = MakeResolver();
            using var cookStarted = new ManualResetEventSlim(false);
            using var release = new ManualResetEventSlim(false);
            cooker.OnCook = ctx =>
            {
                cookStarted.Set();
                release.Wait(TimeSpan.FromSeconds(30));
                return HookCooker.WriteValidTo(ctx, id);
            };
            Task<ResolvedAssetPath?> leader = resolver.ResolveAsync(id);
            string? joinedPath = null;
            // 背景スレッド: 退行して永久に戻らなくても、テストのプロセスの終了を妨げない。
            var ui = new Thread(() =>
            {
                SynchronizationContext.SetSynchronizationContext(new NonPumpingContext());
                joinedPath = resolver.TryResolve(id, out string path, out _) ? path : null;
            }) { IsBackground = true };
            try
            {
                Assert.True(cookStarted.Wait(TimeSpan.FromSeconds(10)));
                ui.Start();
                Thread.Sleep(100); // UI 側が合流して待つところまで進める
            }
            finally
            {
                release.Set(); // 失敗しても cook を止めたままにしない
            }
            Assert.True(ui.Join(TimeSpan.FromSeconds(20)), "TryResolve on a thread with a non-pumping context never returned");
            Assert.Equal(finalPath, joinedPath);
            Assert.Equal(finalPath, leader.GetAwaiter().GetResult()?.AbsolutePath);
        }

        /// <summary>継続を受け取っても回さない(UI スレッドが同期で待っている状態の模擬)。</summary>
        private sealed class NonPumpingContext : SynchronizationContext
        {
            public override void Post(SendOrPostCallback d, object? state) { }
            public override void Send(SendOrPostCallback d, object? state) => throw new InvalidOperationException();
        }

        /// <summary>
        /// cook の中からの入れ子の解決が、枠待ちの先行に合流して永久待ちにならない。全部の枠を親の cook が持った状態で、
        /// 別の要求が子 B を先に登録して枠を待つ → 親たちが cook の中から B を解決する。入れ子が B の先行に合流する実装だと、
        /// 先行は枠を、親は先行を待って止まる。
        /// </summary>
        [Fact]
        public async Task NestedResolve_DoesNotJoinALeaderThatWaitsForASlot()
        {
            int slots = Math.Max(1, Environment.ProcessorCount);
            MultiRig rig = MakeMultiRig(slots + 1);
            AssetId child = rig.Ids[^1];
            int parentsCooking = 0;
            using var release = new ManualResetEventSlim(false);
            rig.Cooker.OnCook = ctx =>
            {
                AssetId self = rig.IdBySource[Path.GetFullPath(ctx.AssetFilePath)];
                if (self != child)
                {
                    Interlocked.Increment(ref parentsCooking);
                    release.Wait(TimeSpan.FromSeconds(30));
                    Assert.True(rig.Resolver.TryResolve(child, out _, out _)); // cooker が中から解決する
                }
                return HookCooker.WriteValidTo(ctx, self);
            };

            Task<ResolvedAssetPath?>[] parents = rig.Ids.Take(slots).Select(id => rig.Resolver.ResolveAsync(id)).ToArray();
            Assert.True(SpinWait.SpinUntil(() => Volatile.Read(ref parentsCooking) == slots, TimeSpan.FromSeconds(20)));
            Task<ResolvedAssetPath?> childRequest = rig.Resolver.ResolveAsync(child); // 枠が空くまで待つ先行になる
            await Task.Delay(100);
            Assert.False(childRequest.IsCompleted);

            release.Set();
            Task all = Task.WhenAll(parents.Append(childRequest));
            Assert.Same(all, await Task.WhenAny(all, Task.Delay(TimeSpan.FromSeconds(30))));
            Assert.All(await Task.WhenAll(parents), result => Assert.NotNull(result));
            Assert.NotNull(await childRequest);
        }

        private sealed record MultiRig(
            AssetPathResolver Resolver, HookCooker Cooker, IReadOnlyList<AssetId> Ids, IReadOnlyDictionary<string, AssetId> IdBySource);

        /// <summary>同じ型のソースを <paramref name="count"/> 個登録した resolver(cooker は 1 つを共有)。</summary>
        private MultiRig MakeMultiRig(int count)
        {
            var types = new AssetTypeRegistry();
            var cooker = new HookCooker(types);
            var registry = new FakeRegistry();
            var mount = new FakeMount();
            AssetTypeId wireId = AssetTypeId.Of(typeof(CookedTestAsset));
            var idBySource = new Dictionary<string, AssetId>(StringComparer.OrdinalIgnoreCase);
            var ids = new List<AssetId>();
            for (int i = 0; i < count; i++)
            {
                var id = new AssetId(0x5000, (ulong)(i + 1));
                string source = Path.GetFullPath(Path.Combine(_root, $"source{i}.znasset"));
                File.WriteAllText(source, "dummy-source-" + i);
                registry.Records[id] = new AssetRecord($"/Game/Test{i}", id, wireId);
                mount.Map[$"/Game/Test{i}"] = source;
                idBySource[source] = id;
                ids.Add(id);
            }
            types.RegisterType(new AssetTypeDescriptor
            {
                Type = typeof(CookedTestAsset),
                DisplayName = "CookedTest",
                Cooker = new DirectCooker { Inner = cooker },
                RuntimeUsesCookedOutput = true,
            });
            return new MultiRig(new AssetPathResolver(registry, mount, types, new LogService()), cooker, ids, idBySource);
        }

        /// <summary>先行の cook が失敗したら、合流した側も未解決(同じ失敗を合流者の数だけ重ねて走らせない)。次の要求は再試行する。</summary>
        [Fact]
        public async Task ResolveAsync_JoinersShareTheLeadersFailure_AndALaterCallRetries()
        {
            var (resolver, _, cooker, id, _) = MakeResolver();
            using var release = new ManualResetEventSlim(false);
            cooker.OnCook = _ =>
            {
                release.Wait(TimeSpan.FromSeconds(30));
                return AssetCookResult.Fail("boom");
            };
            Task<ResolvedAssetPath?>[] calls = Enumerable.Range(0, 8).Select(_ => resolver.ResolveAsync(id)).ToArray();
            release.Set();
            Assert.All(await Task.WhenAll(calls), result => Assert.Null(result));
            Assert.Equal(1, cooker.CookCount);

            cooker.OnCook = ctx => HookCooker.WriteValidTo(ctx, id);
            Assert.NotNull(await resolver.ResolveAsync(id)); // 失敗は残さない
            Assert.Equal(2, cooker.CookCount);
        }

        /// <summary>
        /// 別々の id の cook は並列だが、同時に走る数は cook の枠(論理コア数)まで。枠を超えた分は(スレッドを止めずに)待ち、
        /// 枠が空けば走る。
        /// </summary>
        [Fact]
        public async Task ResolveAsync_DistinctIdsCookInParallel_UpToTheCookSlots()
        {
            int slots = Math.Max(1, Environment.ProcessorCount);
            MultiRig rig = MakeMultiRig(slots + 4);
            AssetPathResolver resolver = rig.Resolver;
            HookCooker cooker = rig.Cooker;
            IReadOnlyDictionary<string, AssetId> idBySource = rig.IdBySource;
            IReadOnlyList<AssetId> ids = rig.Ids;

            int active = 0, maxActive = 0;
            using var release = new ManualResetEventSlim(false);
            cooker.OnCook = ctx =>
            {
                int now = Interlocked.Increment(ref active);
                int seen;
                do { seen = Volatile.Read(ref maxActive); } while (now > seen && Interlocked.CompareExchange(ref maxActive, now, seen) != seen);
                release.Wait(TimeSpan.FromSeconds(30));
                Interlocked.Decrement(ref active);
                return HookCooker.WriteValidTo(ctx, idBySource[Path.GetFullPath(ctx.AssetFilePath)]);
            };

            Task<ResolvedAssetPath?>[] calls = ids.Select(id => resolver.ResolveAsync(id)).ToArray();
            Assert.True(SpinWait.SpinUntil(() => Volatile.Read(ref active) == slots, TimeSpan.FromSeconds(20)),
                $"expected {slots} concurrent cooks, saw {Volatile.Read(ref active)}");
            Thread.Sleep(200); // 枠を超えて走り出すものが無いことを少し見る
            Assert.Equal(slots, Volatile.Read(ref maxActive));

            release.Set();
            Assert.All(await Task.WhenAll(calls), result => Assert.NotNull(result));
            Assert.Equal(slots + 4, cooker.CookCount);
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

        //--- 不在依存の記録(AssetSystemV2 §6「不在も入力」・実装順 2) ------------------------------

        private static readonly AssetId s_depId = new(0xAAAA, 0xBBBB);

        [Fact]
        public void CookedDependentsOf_ReturnsResolvedAssetsThatReadTheId()
        {
            // cook の中で OpenDependencySource で読んだ資産(Include 依存)の逆引き(MaterialInstance.md §4)。
            var id = new AssetId(0x1111, 0x2222);
            Rig rig = MakeRig(_root, id, writeSource: true);
            string depPath = Path.Combine(_root, "dep.znasset");
            File.WriteAllText(depPath, "dep-v1");
            rig.Registry.Records[s_depId] = new AssetRecord("/Game/Dep", s_depId, AssetTypeId.Of(typeof(CookedTestAsset)));
            rig.Mount.Map["/Game/Dep"] = depPath;
            rig.Cooker.OnCook = ctx =>
            {
                _ = ctx.OpenDependencySource(s_depId);
                return HookCooker.WriteValidTo(ctx, id);
            };

            Assert.Empty(rig.Resolver.CookedDependentsOf(s_depId)); // まだ解決していない
            Assert.True(rig.Resolver.TryResolve(id, out _, out _));
            Assert.Equal(new[] { id }, rig.Resolver.CookedDependentsOf(s_depId).ToArray());
            Assert.Empty(rig.Resolver.CookedDependentsOf(new AssetId(0x9999, 0x9999)));
        }

        [Fact]
        public void Resolve_MissingAssetDependency_NoRecookWhileAbsent_RecookWhenItAppears()
        {
            var id = new AssetId(0x1111, 0x2222);
            Rig rig = MakeRig(_root, id, writeSource: true);
            rig.Cooker.OnCook = ctx =>
            {
                _ = ctx.OpenDependencySource(s_depId); // 未登録 → null(不在として記録される)
                return HookCooker.WriteValidTo(ctx, id);
            };

            Assert.True(rig.Resolver.TryResolve(id, out _, out _));
            Assert.Equal(1, rig.Cooker.CookCount);

            // 1) 不在のまま → 再 cook しない
            Assert.True(rig.Resolver.TryResolve(id, out _, out _));
            Assert.Equal(1, rig.Cooker.CookCount);
            CookManifest? manifest = CookManifest.TryLoad(rig.FinalPath + CookManifest.Extension);
            Assert.NotNull(manifest);
            CookManifest.CookDependencyEntry missing = Assert.Single(manifest!.Dependencies);
            Assert.Equal(CookDependencyKind.Asset, missing.Kind);
            Assert.Equal(CookDependencyState.Missing, missing.State);
            Assert.Equal(s_depId.ToString(), missing.Key);

            // 2) 参照先が登録された → 「無かったものが現れた」= stale → 再 cook
            string depPath = Path.Combine(_root, "dep.znasset");
            File.WriteAllText(depPath, "dep-v1");
            rig.Registry.Records[s_depId] = new AssetRecord("/Game/Dep", s_depId, AssetTypeId.Of(typeof(CookedTestAsset)));
            rig.Mount.Map["/Game/Dep"] = depPath;
            Assert.True(rig.Resolver.TryResolve(id, out _, out _));
            Assert.Equal(2, rig.Cooker.CookCount);
            manifest = CookManifest.TryLoad(rig.FinalPath + CookManifest.Extension);
            CookManifest.CookDependencyEntry present = Assert.Single(manifest!.Dependencies);
            Assert.Equal(CookDependencyState.Present, present.State);
            Assert.Equal(CookManifest.HashFileHex(depPath), present.Hash);

            // 4) 存在していた依存が消えた → stale。ただし「不在で焼いた」1) の成果物が派生キャッシュにあり、
            //    候補 BuildKey(状態=Missing)が一致するので cook せずそれを復元する(不在も入力=同じ入力なら同じ出力)。
            rig.Registry.Records.Remove(s_depId);
            Assert.True(rig.Resolver.TryResolve(id, out _, out _));
            Assert.Equal(2, rig.Cooker.CookCount);
            manifest = CookManifest.TryLoad(rig.FinalPath + CookManifest.Extension);
            Assert.Equal(CookDependencyState.Missing, Assert.Single(manifest!.Dependencies).State);

            // 派生キャッシュを空にすれば本当に再 cook される(stale 判定そのものの確認)
            Directory.Delete(DerivedDataCache.Root, recursive: true);
            rig.Registry.Records[s_depId] = new AssetRecord("/Game/Dep", s_depId, AssetTypeId.Of(typeof(CookedTestAsset)));
            File.WriteAllText(depPath, "dep-v2");
            Assert.True(rig.Resolver.TryResolve(id, out _, out _));
            Assert.Equal(3, rig.Cooker.CookCount);
        }

        [Fact]
        public void Resolve_MissingPathDependency_DetectedAcrossRestart()
        {
            var id = new AssetId(0x1111, 0x2222);
            string optional = Path.Combine(_root, "optional.inc");
            Func<AssetCookContext, AssetCookResult> cook = ctx =>
            {
                _ = ctx.TryOpenSource(optional, out _); // あれば使う任意ファイル(無ければ Missing 記録)
                return HookCooker.WriteValidTo(ctx, id);
            };

            Rig first = MakeRig(_root, id, writeSource: true);
            first.Cooker.OnCook = cook;
            Assert.True(first.Resolver.TryResolve(id, out _, out _));
            Assert.Equal(1, first.Cooker.CookCount);

            // 3a) 再起動(新 resolver・メモリキャッシュ無し)・不在のまま → マニフェスト照合で再 cook しない
            Rig restarted = MakeRig(_root, id, writeSource: false);
            restarted.Cooker.OnCook = cook;
            Assert.True(restarted.Resolver.TryResolve(id, out _, out _));
            Assert.Equal(0, restarted.Cooker.CookCount);

            // 3b) エディタ停止中にファイルが追加された(= 起動イベントは来ない)→ 再起動後の照合だけで検知
            File.WriteAllText(optional, "now-present");
            Rig afterAdd = MakeRig(_root, id, writeSource: false);
            afterAdd.Cooker.OnCook = cook;
            Assert.True(afterAdd.Resolver.TryResolve(id, out _, out _));
            Assert.Equal(1, afterAdd.Cooker.CookCount);

            // 記録の鍵は絶対パスではなく機械横断の仮想パス(project:/…)
            CookManifest? manifest = CookManifest.TryLoad(afterAdd.FinalPath + CookManifest.Extension);
            CookManifest.CookDependencyEntry entry = Assert.Single(manifest!.Dependencies);
            Assert.Equal("project:/optional.inc", entry.Key);
            Assert.Equal(CookDependencyState.Present, entry.State);
        }

        [Fact]
        public void Resolve_UnobservableDependency_IsUnknown_NotRecordedAsMissing()
        {
            var id = new AssetId(0x1111, 0x2222);
            string nested = Path.Combine(_root, "nested.bin");
            File.WriteAllText(nested, "nested-v1");
            Rig rig = MakeRig(_root, id, writeSource: true);
            rig.Cooker.OnCook = ctx =>
            {
                _ = ctx.OpenSource(nested);
                return HookCooker.WriteValidTo(ctx, id);
            };
            Assert.True(rig.Resolver.TryResolve(id, out _, out _));
            Assert.Equal(1, rig.Cooker.CookCount);
            string manifestPath = rig.FinalPath + CookManifest.Extension;
            string manifestBefore = File.ReadAllText(manifestPath);

            // 5) 依存を「開けない」状態にする(同名ディレクトリ = FileStream が UnauthorizedAccessException)。
            //    観測失敗 = Unknown: 再利用しない(cook は試みる)が、Missing とは記録しない。
            File.Delete(nested);
            Directory.CreateDirectory(nested);
            Assert.False(rig.Resolver.TryResolve(id, out _, out _)); // cooker が読めず失敗 → 未解決
            Assert.Equal(2, rig.Cooker.CookCount);
            Assert.Equal(manifestBefore, File.ReadAllText(manifestPath)); // 記録は一切書き換わっていない

            // 拒否が解消(同じ内容で復元)→ 元の記録で新鮮と判定され、再 cook しない
            Directory.Delete(nested);
            File.WriteAllText(nested, "nested-v1");
            Assert.True(rig.Resolver.TryResolve(id, out _, out _));
            Assert.Equal(2, rig.Cooker.CookCount);
        }

        [Fact]
        public void BuildKey_IsIdenticalAfterWorkspaceRelocation_DerivedCacheHits()
        {
            var id = new AssetId(0x1111, 0x2222);
            string nested = Path.Combine(_root, "Sub", "nested.bin");
            Directory.CreateDirectory(Path.GetDirectoryName(nested)!);
            File.WriteAllText(nested, "nested-v1");
            Rig rig = MakeRig(_root, id, writeSource: true);
            rig.Cooker.OnCook = ctx =>
            {
                _ = ctx.OpenSource(Path.Combine(EditorPaths.ProjectDir, "Sub", "nested.bin"));
                return HookCooker.WriteValidTo(ctx, id);
            };
            Assert.True(rig.Resolver.TryResolve(id, out _, out _));
            CookManifest manifestA = CookManifest.TryLoad(rig.FinalPath + CookManifest.Extension)!;
            string keyA = CookManifest.ComputeBuildKey(manifestA.StaticKey, manifestA.Dependencies);
            Assert.DoesNotContain(_root.ToLowerInvariant(), keyA.ToLowerInvariant());
            Assert.All(manifestA.Dependencies, d => Assert.StartsWith("project:/", d.Key));

            // ワークスペース丸ごと別の場所へ(別ドライブ/別マシンの模擬)。cooked 本体だけ消して復元経路を通す。
            string rootB = Path.Combine(Path.GetTempPath(), "zen-resolver-B-" + Guid.NewGuid().ToString("N"));
            _extraRoots.Add(rootB);
            CopyDirectory(_root, rootB);
            EditorPaths.ConfigureForProject(rootB, Path.Combine(rootB, "Test.znproj"));
            Rig rigB = MakeRig(rootB, id, writeSource: false);
            rigB.Cooker.OnCook = rig.Cooker.OnCook;
            File.Delete(rigB.FinalPath);

            Assert.True(rigB.Resolver.TryResolve(id, out string pathB, out _));
            Assert.Equal(0, rigB.Cooker.CookCount); // 鍵が同一なので派生キャッシュから復元(cook しない)
            Assert.StartsWith(rootB, pathB, StringComparison.OrdinalIgnoreCase);
            CookManifest manifestB = CookManifest.TryLoad(pathB + CookManifest.Extension)!;
            Assert.Equal(keyA, CookManifest.ComputeBuildKey(manifestB.StaticKey, manifestB.Dependencies));
        }

        private static void CopyDirectory(string from, string to)
        {
            Directory.CreateDirectory(to);
            foreach (string file in Directory.GetFiles(from))
            {
                File.Copy(file, Path.Combine(to, Path.GetFileName(file)));
            }
            foreach (string dir in Directory.GetDirectories(from))
            {
                CopyDirectory(dir, Path.Combine(to, Path.GetFileName(dir)));
            }
        }

        //--- キャッシュ監査(2026-09-27)の P1 回帰 ------------------------------------------------

        [Fact]
        public void DerivedCache_CorruptBlob_DoesNotClobberExistingProduct_AndIsDiscarded()
        {
            var id = new AssetId(0x1111, 0x2222);
            Rig rig = MakeRig(_root, id, writeSource: true);
            Assert.True(rig.Resolver.TryResolve(id, out _, out _));
            Assert.Equal(1, rig.Cooker.CookCount);
            CookManifest manifest = CookManifest.TryLoad(rig.FinalPath + CookManifest.Extension)!;
            string blob = AssetCas.ResolvePathByHex(rig.FinalPath, manifest.ProductHash);
            Assert.True(File.Exists(blob));

            // 実体を破損させ、記録だけ消して「鮮度不明 → 派生キャッシュ照会」の経路へ落とす。
            File.WriteAllBytes(blob, new byte[] { 0xDE, 0xAD, 0xBE, 0xEF });
            File.Delete(rig.FinalPath + CookManifest.Extension);
            bool finalWasValidDuringCook = false;
            rig.Cooker.OnCook = ctx =>
            {
                // cooker が走る時点で最終パスは旧成果物のまま(壊れた復元で上書きされていない)
                finalWasValidDuringCook = AssetFile.TryReadHeader(rig.FinalPath, out AssetFileHeader h) && h.AssetId == id;
                return HookCooker.WriteValidTo(ctx, id);
            };

            Rig restarted = MakeRig(_root, id, writeSource: false);
            restarted.Cooker.OnCook = rig.Cooker.OnCook;
            Assert.True(restarted.Resolver.TryResolve(id, out string path, out _));
            Assert.Equal(1, restarted.Cooker.CookCount); // 復元は失敗 → cook
            Assert.True(finalWasValidDuringCook);
            Assert.True(AssetFile.TryReadHeader(path, out AssetFileHeader after) && after.AssetId == id);
            // 壊れた実体は捨てられ、cook が正しい内容で再保存している
            Assert.True(File.Exists(blob));
            Assert.Equal(CookManifest.HashFileHex(path), CookManifest.HashFileHex(blob));
        }

        [Fact]
        public void MemoryEntry_DetectsReplacedProduct_AndRestoresFromRecord()
        {
            var id = new AssetId(0x1111, 0x2222);
            Rig rig = MakeRig(_root, id, writeSource: true);
            Assert.True(rig.Resolver.TryResolve(id, out _, out _));
            byte[] original = File.ReadAllBytes(rig.FinalPath);

            // 別の書き手(CLI 等)が product を差し替えた(記録はそのまま)。
            File.WriteAllBytes(rig.FinalPath, new byte[] { 1, 2, 3, 4, 5, 6, 7, 8, 9 });
            Assert.True(rig.Resolver.TryResolve(id, out string path, out _));
            // メモリ項目は差し替えを検知 → 記録の ProductHash と不一致 → 派生キャッシュの実体から復元(cook は不要)
            Assert.Equal(1, rig.Cooker.CookCount);
            Assert.Equal(original, File.ReadAllBytes(path));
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

        //--- 計測基盤(EditorPerfMeasurement.md §7)-------------------------------------------

        /// <summary>
        /// cook のキャッシュ置き場を差し替えると、成果物(Cooked)と派生キャッシュの記録(DerivedCache)が新しい場所に出て、
        /// 既定の場所(IntermediateDir)には何も書かない(ベンチの --cold が既存キャッシュを壊さない根拠)。
        /// </summary>
        [Fact]
        public void CookCacheDirOverride_RedirectsCookedAndDerivedCache()
        {
            string redirected = Path.Combine(_root, "redirected-cache");
            EditorPaths.OverrideCookCacheDir(redirected);
            try
            {
                var (resolver, _, cooker, id, _) = MakeResolver();
                Assert.True(resolver.TryResolve(id, out string path, out _));
                Assert.Equal(1, cooker.CookCount);
                Assert.StartsWith(Path.GetFullPath(Path.Combine(redirected, "Cooked")), Path.GetFullPath(path),
                    StringComparison.OrdinalIgnoreCase);
                Assert.StartsWith(Path.GetFullPath(redirected), Path.GetFullPath(DerivedDataCache.Root),
                    StringComparison.OrdinalIgnoreCase);
                Assert.NotEmpty(Directory.EnumerateFiles(DerivedDataCache.Root, "*", SearchOption.AllDirectories));
                Assert.False(Directory.Exists(Path.Combine(EditorPaths.IntermediateDir, "Cooked")));
                Assert.False(Directory.Exists(Path.Combine(EditorPaths.IntermediateDir, "DerivedCache")));
            }
            finally
            {
                EditorPaths.OverrideCookCacheDir(null);
            }
            Assert.Equal(EditorPaths.IntermediateDir, EditorPaths.CookCacheDir); // null で既定へ戻る
        }

        /// <summary>
        /// 計測点: 1 回目の解決は Cook.Resolve(result=cooked)+ Cook.Run + ソースのハッシュ量、2 回目は memory-hit。
        /// リスナーが無ければ StartActivity は null(このコレクションは並列実行されないので他のリスナーは居ない)。
        /// </summary>
        [Fact]
        public void Telemetry_RecordsResolveResultsRunAndHashedBytes()
        {
            Assert.Null(EditorTelemetry.Cook.StartActivity("probe-without-listener"));

            var stopped = new List<System.Diagnostics.Activity>();
            long hashedSource = 0;
            using var listener = new System.Diagnostics.ActivityListener
            {
                ShouldListenTo = source => source.Name == EditorTelemetry.CookSourceName,
                Sample = static (ref System.Diagnostics.ActivityCreationOptions<System.Diagnostics.ActivityContext> _) =>
                    System.Diagnostics.ActivitySamplingResult.AllDataAndRecorded,
                ActivityStopped = activity => { lock (stopped) { stopped.Add(activity); } },
            };
            System.Diagnostics.ActivitySource.AddActivityListener(listener);
            using var meters = new System.Diagnostics.Metrics.MeterListener
            {
                InstrumentPublished = (instrument, l) =>
                {
                    if (instrument == EditorTelemetry.HashedBytes) { l.EnableMeasurementEvents(instrument); }
                },
            };
            meters.SetMeasurementEventCallback<long>((_, value, tags, _) =>
            {
                foreach (KeyValuePair<string, object?> tag in tags)
                {
                    if (tag.Key == "purpose" && (string?)tag.Value == "src") { Interlocked.Add(ref hashedSource, value); }
                }
            });
            meters.Start();

            var (resolver, _, _, id, _) = MakeResolver();
            Assert.True(resolver.TryResolve(id, out _, out _));
            Assert.True(resolver.TryResolve(id, out _, out _));

            string[] resolveResults;
            lock (stopped)
            {
                resolveResults = stopped.Where(a => a.OperationName == EditorTelemetry.Spans.CookResolve)
                    .Select(a => (string?)a.GetTagItem("result") ?? "").ToArray();
                Assert.Equal(new[] { "cooked", "memory-hit" }, resolveResults);
                Assert.Single(stopped, a => a.OperationName == EditorTelemetry.Spans.CookRun);
                Assert.Contains(stopped, a => a.OperationName == EditorTelemetry.Spans.CookEnsure
                    && (string?)a.GetTagItem("result") == "cooked");
            }
            Assert.True(Interlocked.Read(ref hashedSource) > 0, "source hashing was not counted");
        }

        /// <summary>
        /// 別の要求が同じアセットを cook 中だと、後の要求はアセット単位のロックで待って合流する。その待ちが
        /// Cook.WaitLock(kind=asset)として記録される(Codex 指摘: 出力単位のロックだけでは拾えない)。
        /// </summary>
        [Fact]
        public void Telemetry_RecordsAssetLockWaitOfConcurrentResolve()
        {
            var waits = new List<double>();
            using var listener = new System.Diagnostics.ActivityListener
            {
                ShouldListenTo = source => source.Name == EditorTelemetry.CookSourceName,
                Sample = static (ref System.Diagnostics.ActivityCreationOptions<System.Diagnostics.ActivityContext> _) =>
                    System.Diagnostics.ActivitySamplingResult.AllDataAndRecorded,
                ActivityStopped = activity =>
                {
                    if (activity.OperationName == EditorTelemetry.Spans.CookWaitLock && (string?)activity.GetTagItem("kind") == "asset")
                    {
                        lock (waits) { waits.Add(activity.Duration.TotalMilliseconds); }
                    }
                },
            };
            System.Diagnostics.ActivitySource.AddActivityListener(listener);

            var (resolver, _, cooker, id, _) = MakeResolver();
            using var entered = new ManualResetEventSlim();
            using var release = new ManualResetEventSlim();
            cooker.OnCook = context =>
            {
                entered.Set();
                release.Wait(TimeSpan.FromSeconds(10)); // 1 本目の cook を止めておく
                return HookCooker.WriteValidTo(context, id);
            };
            Task<bool> first = Task.Run(() => resolver.TryResolve(id, out _, out _));
            Assert.True(entered.Wait(TimeSpan.FromSeconds(10)));
            Task<bool> second = Task.Run(() => resolver.TryResolve(id, out _, out _));
            Thread.Sleep(200); // 2 本目がロック待ちに入る時間(待ちの長さの下限を作る。合否は待ちが記録されたかで見る)
            release.Set();
            Assert.True(first.Result);
            Assert.True(second.Result);
            Assert.Equal(1, cooker.CookCount); // 2 本目は合流(再 cook しない)
            lock (waits)
            {
                Assert.Contains(waits, ms => ms >= 100);
            }
        }
    }
}
