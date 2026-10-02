using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Threading;
using ZenEditor.Core.Diagnostics;

namespace ZenEditor.Core.Assets
{
    /// <summary>cook 結果の出どころ。</summary>
    public enum CookReuse
    {
        /// <summary>ディスクの cooked が新鮮(記録と product が対応し、入力が不変)。</summary>
        Fresh,
        /// <summary>派生キャッシュ(記録 → CAS の実体)から検証の上で復元した。</summary>
        DerivedCache,
        /// <summary>cooker を走らせた。</summary>
        Cooked,
    }

    /// <summary>
    /// <see cref="CookService.EnsureCooked"/> の結果。失敗時は <see cref="Success"/>=false で <see cref="Errors"/> に理由。
    /// 成功時、<see cref="RuntimeDependencies"/> は product が実行時に参照する他アセット(SceneSync が deps-first 登録に使う)。
    /// </summary>
    public sealed record CookServiceResult(
        bool Success,
        string OutputPath,
        CookReuse Reuse,
        CookManifest? Manifest,
        IReadOnlyList<AssetId> RuntimeDependencies,
        IReadOnlyList<string> Errors,
        IReadOnlyList<string> Warnings);

    /// <summary>
    /// cook の**唯一の手順**(AssetSystemV2 §6 実行規律): 照会 → 実行 → 検証 → 公開 → 記録。
    /// エディタの cook-on-resolve(AssetPathResolver)と CLI(cook / closure)が同じインスタンス手順を呼ぶ —
    /// 片方だけ temp を使わない・片方だけ検証が薄い、という差を構造的に無くす。
    ///
    /// 契約:
    ///  - **鮮度** = 記録(.cookmanifest)の staticKey 一致 ∧ 依存の状態/ハッシュ一致 ∧ **記録の ProductHash と
    ///    ディスクの product が一致** ∧ 封筒可読 ∧ bulk 解決可。product だけ別世代に替わっていれば(CLI が上書き・
    ///    途中終了・破損)stale。「ファイルがある」ことは正しさの根拠にしない。
    ///  - **復元は検証してから公開**: 派生キャッシュの実体(CAS)は temp へ取り出し、内容ハッシュ・封筒・identity・
    ///    bulk を確認した後に atomic rename。壊れた項目が旧成果物を壊すことはない(壊れた実体は捨てる)。
    ///  - **cooker は temp へ書く**: 最終パスへ直接は書かない。検証後に product → 記録の順で atomic 公開し、
    ///    記録が product を指す(ProductHash)ので、途中で止まっても次回の照会が不整合を検知する。
    ///  - **排他は出力ファイル単位・プロセス横断**(名前付き Mutex)。エディタと CLI が同じ Intermediate/Cooked を
    ///    共有しても同じ出力へ同時に書かない。
    /// </summary>
    public sealed class CookService
    {
        private readonly Func<CookDependencyLocator> _locator;

        public CookService(Func<CookDependencyLocator> locator) => _locator = locator;

        /// <summary>
        /// <paramref name="outputPath"/> が現在の入力に対して新鮮であることを保証する(必要なら復元/cook)。
        /// スレッド/プロセス横断で同一出力は直列化される。cooker の例外は失敗結果になる(投げない)。
        /// </summary>
        public CookServiceResult EnsureCooked(
            AssetId id, string sourcePath, IAssetCooker cooker, object? options, string outputPath, Action<string>? log = null)
        {
            using Activity? ensure = EditorTelemetry.Cook.StartActivity(EditorTelemetry.Spans.CookEnsure);
            outputPath = Path.GetFullPath(outputPath);
            sourcePath = Path.GetFullPath(sourcePath);
            uint sourceSchemaVersion = AssetFile.TryReadHeader(sourcePath, out AssetFileHeader sourceHeader)
                ? sourceHeader.SchemaVersion : 0u;
            string staticKey = CookManifest.BuildStaticKey(cooker, sourcePath, options, sourceSchemaVersion);
            CookDependencyLocator locator = _locator();
            string manifestPath = outputPath + CookManifest.Extension;

            using var gate = new OutputGate(outputPath);
            using (Activity? wait = EditorTelemetry.Cook.StartActivity(EditorTelemetry.Spans.CookWaitLock))
            {
                wait?.SetTag("kind", "output");
                gate.Acquire();
            }

            // 1) 照会: 記録 ⇄ product ⇄ 入力 の三者が揃っていれば何もしない。
            CookManifest? manifest = CookManifest.TryLoad(manifestPath);
            if (manifest != null && CookManifest.IsProductFresh(outputPath, staticKey, locator, manifest))
            {
                ensure?.SetTag("result", "fresh");
                return Reused(outputPath, CookReuse.Fresh, manifest);
            }

            // 2) 派生キャッシュ: 前回記録の依存集合を現在値で観測して候補 BuildKey を作り、記録 → 実体を検証付きで復元。
            //    (依存を観測できない = Unknown なら照会しない。集合が変わっていれば鍵が未知で外れる。)
            bool restoredFromCache;
            CookManifest? restored = null;
            using (EditorTelemetry.Cook.StartActivity(EditorTelemetry.Spans.CookDdcRestore))
            {
                restoredFromCache = CookManifest.TryComputeCurrentBuildKey(
                        staticKey, manifest?.Dependencies ?? new List<CookManifest.CookDependencyEntry>(), locator, out string candidateKey)
                    && DerivedDataCache.TryRestore(candidateKey, outputPath, id, locator, out restored) && restored != null;
            }
            if (restoredFromCache)
            {
                log?.Invoke($"Derived cache hit for {id} (cook skipped)");
                ensure?.SetTag("result", "ddc-restore");
                return Reused(outputPath, CookReuse.DerivedCache, restored!);
            }

            // 3) 実行: cooker は temp へ書く。失敗・検証失敗は temp を消して旧成果物を残す。
            Directory.CreateDirectory(Path.GetDirectoryName(outputPath)!);
            string tempPath = AtomicAssetPublisher.MakeTempPath(outputPath);
            var context = new AssetCookContext
            {
                AssetFilePath = sourcePath,
                OutputPath = tempPath,
                Options = options,
                DependencyPathResolver = locator.ResolveAsset,
                Locator = locator,
            };
            AssetCookResult result;
            using (Activity? run = EditorTelemetry.Cook.StartActivity(EditorTelemetry.Spans.CookRun))
            {
                run?.SetTag("cooker", cooker.GetType().Name);
                result = AssetCookDriver.Cook(cooker, context, log);
            }
            if (!result.Success)
            {
                AtomicAssetPublisher.TryDelete(tempPath);
                return Failed(outputPath, result.Errors, result.Warnings);
            }

            // 4) 検証: 封筒が読めて identity が一致し、bulk(temp と同じディレクトリの cas/)が解決できる。
            AssetFileHeader header;
            string? verifyError = null;
            string productHash = string.Empty;
            using (EditorTelemetry.Cook.StartActivity(EditorTelemetry.Spans.CookVerify))
            {
                if (!AssetFile.TryReadHeader(tempPath, out header) || header.AssetId != id)
                {
                    verifyError = "cook produced invalid output (unreadable header or id mismatch)";
                }
                else if (!AssetFile.BulkChunksResolvable(tempPath, header))
                {
                    verifyError = "cook produced output whose bulk chunks (cas/) cannot be resolved";
                }
                else
                {
                    productHash = CookManifest.HashFileHex(tempPath, "product");
                }
            }
            if (verifyError != null)
            {
                AtomicAssetPublisher.TryDelete(tempPath);
                return Failed(outputPath, new[] { verifyError }, result.Warnings);
            }
            var published = CookManifest.Create(staticKey, context.SourceDependencies, productHash, result.Warnings);

            // 5) 公開: product → 記録 の順に atomic。記録が product を指す(ProductHash)ので、記録の保存前に止まっても
            //    次回の照会は「記録と product が別世代」として stale にする(旧記録で新 product を新鮮扱いしない)。
            using (EditorTelemetry.Cook.StartActivity(EditorTelemetry.Spans.CookPublish))
            {
                if (!AtomicAssetPublisher.TryPublish(tempPath, outputPath, out string? publishError))
                {
                    return Failed(outputPath, new[] { "publish failed: " + publishError }, result.Warnings);
                }
                try
                {
                    published.SaveAtomic(manifestPath);
                }
                catch (IOException e)
                {
                    log?.Invoke($"[cook] manifest save failed for {outputPath}: {e.Message} (the product will be treated as stale next time)");
                }
            }
            // 6) 記録 → 実体を派生キャッシュへ(ベストエフォート。正しさは記録+再 cook が担う)。
            using (EditorTelemetry.Cook.StartActivity(EditorTelemetry.Spans.CookDdcStore))
            {
                DerivedDataCache.Store(CookManifest.ComputeBuildKey(staticKey, published.Dependencies), outputPath, published);
            }
            ensure?.SetTag("result", "cooked");

            IReadOnlyList<AssetId> deps = result.Dependencies.Count > 0
                ? result.Dependencies
                : header.Imports.Select(i => i.Id).Distinct().ToArray();
            return new CookServiceResult(true, outputPath, CookReuse.Cooked, published, deps,
                Array.Empty<string>(), result.Warnings);
        }

        private static CookServiceResult Reused(string outputPath, CookReuse reuse, CookManifest manifest)
        {
            IReadOnlyList<AssetId> deps = AssetFile.TryReadHeader(outputPath, out AssetFileHeader header)
                ? header.Imports.Select(i => i.Id).Distinct().ToArray()
                : Array.Empty<AssetId>();
            return new CookServiceResult(true, outputPath, reuse, manifest, deps, Array.Empty<string>(), manifest.Warnings);
        }

        private static CookServiceResult Failed(string outputPath, IReadOnlyList<string> errors, IReadOnlyList<string> warnings) =>
            new(false, outputPath, CookReuse.Cooked, null, Array.Empty<AssetId>(), errors, warnings);

        /// <summary>
        /// 出力ファイル単位のプロセス横断ロック(名前付き Mutex)。同一マシンでエディタと CLI が同じ出力へ同時に
        /// 書く事故を防ぐ。所有者が異常終了した(abandoned)場合も取得できる(成果物は atomic 公開なので半端な状態は残らない)。
        /// </summary>
        private sealed class OutputGate : IDisposable
        {
            private readonly Mutex _mutex;
            private bool _held;

            public OutputGate(string outputPath)
            {
                string name = @"Local\ZenCook_" + AssetHash.OfStringHex(outputPath.ToLowerInvariant());
                _mutex = new Mutex(initiallyOwned: false, name);
            }

            public void Acquire()
            {
                try
                {
                    _mutex.WaitOne();
                }
                catch (AbandonedMutexException)
                {
                    // 前の所有者がロック中に死んだ。所有権は移っている。
                }
                _held = true;
            }

            public void Dispose()
            {
                if (_held)
                {
                    try { _mutex.ReleaseMutex(); } catch (ApplicationException) { /* 所有していない */ }
                }
                _mutex.Dispose();
            }
        }
    }
}
