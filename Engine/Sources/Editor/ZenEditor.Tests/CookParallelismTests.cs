using System;
using System.Collections.Generic;
using System.Linq;
using System.Threading;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Sync;

namespace ZenEditor.Tests
{
    /// <summary>
    /// cook の並列方針(外側=cook 単位が主、内側=エンコーダ行分割は残りコアだけ)と、
    /// エディタ cook-on-resolve の並列発見 + 直列 post-order の順序保証。
    /// </summary>
    public sealed class CookParallelismTests
    {
        // ---- エンコーダ内スレッド数 = 論理コア数 / 同時ジョブ数 --------------------------------------

        [Theory]
        [InlineData(1, 24, 24u)]  // 1 枚だけ焼く(エディタで設定変更直後)= 全コア
        [InlineData(4, 24, 6u)]
        [InlineData(24, 24, 1u)]  // 閉包 cook でコア数ぶん同時 = 各 1 スレッド(オーバーサブスク回避)
        [InlineData(48, 24, 1u)]  // ジョブ数がコアを超えても 1 未満にはしない
        [InlineData(0, 8, 8u)]    // 防御: 0 ジョブは 1 扱い
        [InlineData(3, 1, 1u)]
        public void EncoderThreads_DividesCoresByActiveJobs(int activeJobs, int cores, uint expected)
        {
            Assert.Equal(expected, NativeTextureCook.EncoderThreadsFor(activeJobs, cores));
        }

        // ---- cook-on-resolve: 並列発見でも deps-first(post-order)が崩れない --------------------------

        /// <summary>
        /// ダイヤモンド依存 A→{B,C}, B→D, C→D。並列に拾うと D が「B の枝」か「C の枝」のどちらで
        /// 発見されるかは不定だが、送信順は常に D → B, C → A でなければならない
        /// (ランタイムは参照元ロード時点で依存が登録済みであることに依存する)。
        /// </summary>
        [Fact]
        public void ResolveDepsFirst_SharedDependencyPrecedesEveryParent()
        {
            AssetId a = AssetId.New(), b = AssetId.New(), c = AssetId.New(), d = AssetId.New();
            var resolver = new FakeResolver(new Dictionary<AssetId, AssetId[]>
            {
                [a] = new[] { b, c },
                [b] = new[] { d },
                [c] = new[] { d },
                [d] = Array.Empty<AssetId>(),
            });

            for (int trial = 0; trial < 20; trial++) // 並列の完了順が変わっても不変であることを繰り返しで確認
            {
                List<(AssetId Id, string Path)> ordered = SceneSyncService.ResolveDepsFirst(resolver, a);
                List<AssetId> ids = ordered.Select(o => o.Id).ToList();
                Assert.Equal(4, ids.Count);
                Assert.Equal(a, ids[^1]);
                Assert.True(ids.IndexOf(d) < ids.IndexOf(b), "D must precede B");
                Assert.True(ids.IndexOf(d) < ids.IndexOf(c), "D must precede C");
                Assert.True(ids.IndexOf(b) < ids.IndexOf(a) && ids.IndexOf(c) < ids.IndexOf(a));
                Assert.Equal(1, ids.Count(x => x == d)); // 共有依存は 1 回だけ
            }
            Assert.True(resolver.MaxConcurrent >= 1);
        }

        /// <summary>
        /// 同じ深さの依存(B, C)は同時に解決される(波並列)。失敗した依存は除外され、親は残る。
        /// 同時性は「兄弟が 2 つ同時に入るまで待つ」待ち合わせで見る(固定時間の Sleep だと、全体実行でスレッドプールが
        /// 他のテストに使われている間に 2 本目のワーカーが間に合わず、呼び出し元スレッドが直列に全部こなして落ちていた)。
        /// 直列実装なら待ち合わせが時間切れになり max = 1 で落ちる。
        /// </summary>
        [Fact]
        public void ResolveDepsFirst_ResolvesSiblingsInParallel_AndDropsFailures()
        {
            if (Environment.ProcessorCount < 2)
            {
                return;
            }
            AssetId a = AssetId.New(), b = AssetId.New(), c = AssetId.New(), broken = AssetId.New();
            var resolver = new FakeResolver(new Dictionary<AssetId, AssetId[]>
            {
                [a] = new[] { b, c, broken },
                [b] = Array.Empty<AssetId>(),
                [c] = Array.Empty<AssetId>(),
            }, rendezvous: new HashSet<AssetId> { b, c, broken });

            List<(AssetId Id, string Path)> ordered = SceneSyncService.ResolveDepsFirst(resolver, a);
            Assert.Equal(new[] { b, c, a }, ordered.Select(o => o.Id).ToArray());
            Assert.True(resolver.MaxConcurrent >= 2, $"siblings were not resolved concurrently (max={resolver.MaxConcurrent})");
        }

        /// <summary>
        /// 波の区切りが無い: A→{B, C}, C→D で、B の解決は「D の解決が始まるまで」終わらない。深さごとに兄弟全員を待つ実装
        /// (旧: Parallel.ForEach の波)では D は B の後にしか始まらず、B が時間切れまで待って落ちる。
        /// 新実装は C が終わった時点で D を始めるので、B は D を見て終わる。
        /// </summary>
        [Fact]
        public void ResolveDepsFirst_DoesNotWaitForSlowSiblingsBeforeDescending()
        {
            AssetId a = AssetId.New(), b = AssetId.New(), c = AssetId.New(), d = AssetId.New();
            var resolver = new GatedResolver(new Dictionary<AssetId, AssetId[]>
            {
                [a] = new[] { b, c },
                [b] = Array.Empty<AssetId>(),
                [c] = new[] { d },
                [d] = Array.Empty<AssetId>(),
            }, slow: b, waitsFor: d);

            List<(AssetId Id, string Path)> ordered = SceneSyncService.ResolveDepsFirst(resolver, a);
            Assert.True(resolver.SlowSawItsCue, "the slow sibling finished before its cousin started = a wave barrier");
            Assert.Equal(4, ordered.Count);
            Assert.Equal(a, ordered[^1].Id);
        }

        /// <summary><paramref name="slow"/> の解決は <paramref name="waitsFor"/> の解決が始まるまで(最長 10 秒)終わらない。</summary>
        private sealed class GatedResolver(Dictionary<AssetId, AssetId[]> graph, AssetId slow, AssetId waitsFor) : ISyncAssetPathResolver
        {
            private readonly ManualResetEventSlim _cue = new(false);
            public bool SlowSawItsCue;

            public bool TryResolve(AssetId id, out string absolutePath, out IReadOnlyList<AssetId> dependencies)
            {
                if (id == waitsFor)
                {
                    _cue.Set();
                }
                if (id == slow)
                {
                    SlowSawItsCue = _cue.Wait(TimeSpan.FromSeconds(10));
                }
                absolutePath = id.ToString();
                dependencies = graph[id];
                return true;
            }
        }

        /// <summary>循環(A→B→A)で止まる。</summary>
        [Fact]
        public void ResolveDepsFirst_TerminatesOnCycle()
        {
            AssetId a = AssetId.New(), b = AssetId.New();
            var resolver = new FakeResolver(new Dictionary<AssetId, AssetId[]>
            {
                [a] = new[] { b },
                [b] = new[] { a },
            });
            List<(AssetId Id, string Path)> ordered = SceneSyncService.ResolveDepsFirst(resolver, a);
            Assert.Equal(new[] { b, a }, ordered.Select(o => o.Id).ToArray());
        }

        private sealed class FakeResolver : ISyncAssetPathResolver
        {
            private readonly Dictionary<AssetId, AssetId[]> _graph;
            private static readonly TimeSpan RendezvousTimeout = TimeSpan.FromSeconds(10);
            private readonly HashSet<AssetId>? _rendezvous;
            private int _inFlight;
            public int MaxConcurrent;

            /// <param name="rendezvous">この id の解決は、同時に 2 つ以上が解決中になるまで(最長 10 秒)待つ。</param>
            public FakeResolver(Dictionary<AssetId, AssetId[]> graph, HashSet<AssetId>? rendezvous = null)
            {
                _graph = graph;
                _rendezvous = rendezvous;
            }

            public bool TryResolve(AssetId id, out string absolutePath, out IReadOnlyList<AssetId> dependencies)
            {
                int now = Interlocked.Increment(ref _inFlight);
                int seen;
                do { seen = MaxConcurrent; } while (now > seen && Interlocked.CompareExchange(ref MaxConcurrent, now, seen) != seen);
                try
                {
                    if (_rendezvous != null && _rendezvous.Contains(id))
                    {
                        SpinWait.SpinUntil(() => Volatile.Read(ref MaxConcurrent) >= 2, RendezvousTimeout);
                    }
                    if (_graph.TryGetValue(id, out AssetId[]? deps))
                    {
                        absolutePath = id.ToString();
                        dependencies = deps;
                        return true;
                    }
                    absolutePath = string.Empty;
                    dependencies = Array.Empty<AssetId>();
                    return false;
                }
                finally
                {
                    Interlocked.Decrement(ref _inFlight);
                }
            }
        }
    }
}
