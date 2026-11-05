using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Threading;
using System.Threading.Tasks;
using Microsoft.Extensions.DependencyInjection;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.Core.Sync;
using ZenEditor.Operations;
using ZenEditor.Operations.Hosting;

namespace ZenEditor.CLI.Bench
{
    /// <summary>
    /// <c>zen bench level-open</c> の 1 回分(EditorPerfMeasurement.md §3)。エディタと同じ部品を同じ順に回す:
    /// 単一スレッド文脈(UI の代役)で <see cref="ISceneService.OpenSceneAsync"/> → <c>ActiveSceneChanged</c> で
    /// <see cref="SceneSyncService.Attach"/>(スナップショット)→ 非同期経路の cook-on-resolve が全部送り終わるまで待つ。
    /// 送信先は何もしない(数えるだけの)bridge。
    ///
    /// <para>
    /// **差し込み口(DI)**: resolver(<see cref="ISyncAssetPathResolver"/>)とプロジェクト設定(<see cref="IGameSettingsSource"/>)は
    /// サービスに登録されていればそれを使い、無ければエディタと同じ実装を作る。テストやプロファイルは失敗する・遅い resolver などを
    /// 登録して runner 全体を通せる。
    /// </para>
    /// <para>
    /// **プロセスの管理はしない**: 時間切れ・cook のキャッシュ置き場の差し替え・一時フォルダの片付けは、この runner を走らせる
    /// 専用の子プロセスを起動する親(<c>BenchLevelOpenHandler</c>)の責務。残った cook はプロセスの終了で止まるので、親は子の終了を
    /// 確かめてから片付ける(CLI / MCP サーバーのプロセスに差し替えを残さない)。
    /// </para>
    /// </summary>
    internal sealed class BenchLevelOpenRunner
    {
        private readonly IServiceProvider _services;

        public BenchLevelOpenRunner(IServiceProvider services) => _services = services;

        /// <param name="coldCache">cold のとき、呼び出し側が差し替え済みの cook キャッシュ置き場(記録用)。warm は null。</param>
        /// <param name="timelinePath">全 span の時系列(Chrome の trace 形式)の出力先。null / 空 = 書かない。<paramref name="telemetry"/> が false なら無視。</param>
        public async Task<BenchRunResult> RunAsync(string levelPath, string? coldCache, bool telemetry, string? timelinePath = null)
        {
            // ===== 前提条件(欠けていれば測らない。黙って処理が省かれ「速く見える」のを防ぐ。§3.1-6) =====
            var registry = _services.GetRequiredService<IAssetRegistry>();
            AssetId levelId = ResolveLevel(registry, levelPath);
            ZenEditor.Reflection.TypeRegistry schema = _services.GetService<ZenEditor.Reflection.TypeRegistry>()
                ?? throw new OperationException(
                    $"reflection schema not found: {EditorPaths.ReflectionSchemaFile}. Without it the level would open without " +
                    "hydrating components, syncing them or resolving their assets (the result would look fast but be wrong). " +
                    $"Run Zen-Entry.exe --run=SchemaDump --out=\"{EditorPaths.ReflectionSchemaFile}\"");
            if (_services.GetService<ZenEditor.Reflection.Entities.EntityFactory>() == null)
            {
                throw new OperationException("EntityFactory is not registered (reflection schema missing?); refusing to measure.");
            }
            return await RunCoreAsync(levelPath, levelId, schema, telemetry, coldCache, timelinePath);
        }

        private async Task<BenchRunResult> RunCoreAsync(
            string levelPath, AssetId levelId, ZenEditor.Reflection.TypeRegistry schema, bool telemetry, string? coldCache,
            string? timelinePath)
        {
            var log = _services.GetRequiredService<ILogService>();
            var resolver = new RecordingAssetPathResolver(
                _services.GetService<ISyncAssetPathResolver>() ?? new AssetPathResolver(
                    _services.GetRequiredService<IAssetRegistry>(),
                    _services.GetRequiredService<IContentMount>(),
                    _services.GetRequiredService<IAssetTypeRegistry>(),
                    log),
                _services.GetRequiredService<IAssetRegistry>());
            var bridge = new CountingSceneSyncBridge();
            var logErrors = new List<string>();
            void OnLog(LogEntry entry)
            {
                if (entry.Level >= LogLevel.Error)
                {
                    lock (logErrors)
                    {
                        logErrors.Add(string.IsNullOrEmpty(entry.Category) ? entry.Message : $"[{entry.Category}] {entry.Message}");
                    }
                }
            }
            log.Added += OnLog;

            // 文脈は成功したときだけ閉じる(失敗した回は cook が残っていることがあり、その結果の Post が閉じたキューに
            // 当たらないように。ループスレッドは background で、この後プロセスごと終わる)。
            var context = new SingleThreadSynchronizationContext("BenchUiThread");
            using BenchTelemetryRecorder? recorder = telemetry
                ? new BenchTelemetryRecorder(context.ThreadId, collectTimeline: !string.IsNullOrEmpty(timelinePath))
                : null;
            ProcessSample before = ProcessSample.Take();

            Task<OpenOutcome> work = context.Run(() => OpenAndSettleAsync(levelId, schema, resolver, bridge));
            try
            {
                await work;
            }
            catch (Exception)
            {
                // 下で work.IsFaulted として失敗理由に載せる
            }
            ProcessSample after = ProcessSample.Take();
            log.Added -= OnLog;
            if (work.IsCompletedSuccessfully)
            {
                context.Dispose();
            }

            var failures = new List<string>();
            OpenOutcome? outcome = null;
            if (work.IsFaulted || work.IsCanceled)
            {
                failures.Add("exception: " + (work.Exception?.GetBaseException().ToString() ?? "canceled"));
            }
            else
            {
                outcome = work.Result;
                if (!outcome.Opened)
                {
                    failures.Add("OpenSceneAsync returned false (level could not be loaded)");
                }
                failures.AddRange(outcome.MissingExtensions.Select(kind =>
                    $"level has extension data '{kind}' but no extension is registered in the CLI (its hydrate would be skipped)"));
            }
            if (context.Fault != null)
            {
                failures.Add("exception on the UI context: " + context.Fault);
            }
            IReadOnlyList<BenchResolveFailure> resolveFailures = resolver.Failures;
            if (resolveFailures.Count > 0)
            {
                failures.Add($"{resolveFailures.Count} asset(s) failed to resolve/cook (see resolve.failures)");
            }
            string[] errors;
            lock (logErrors)
            {
                errors = logErrors.ToArray();
            }
            if (errors.Length > 0)
            {
                failures.Add($"{errors.Length} error(s) were logged (see logErrors)");
            }

            BenchTelemetrySnapshot? snapshot = recorder?.Snapshot();
            if (recorder != null && !string.IsNullOrEmpty(timelinePath))
            {
                recorder.WriteTimeline(timelinePath);
            }
            long? cookedCount = snapshot == null ? null
                : snapshot.Breakdown.TryGetValue("Cook.Resolve[result=cooked]", out BenchSpanStats? cooked) ? cooked.Count : 0;
            return new BenchRunResult
            {
                Level = levelPath,
                LevelId = levelId.ToString(),
                Success = failures.Count == 0,
                FailureReasons = failures,
                TotalMs = Round(outcome?.TotalMs),
                OpenMs = Round(outcome?.OpenMs),
                ResolveTailMs = Round(outcome == null ? null : outcome.TotalMs - outcome.OpenMs),
                UiOccupiedMs = snapshot == null ? null : Math.Round(snapshot.UiOccupiedMs, 3),
                CookedAssets = cookedCount,
                ColdCache = coldCache,
                Entities = outcome?.Entities ?? 0,
                Components = outcome?.Components ?? 0,
                Messages = bridge.Counts,
                ComponentFieldBytes = bridge.ComponentFieldBytes,
                RegisteredAssetPaths = bridge.Counts.GetValueOrDefault(nameof(RegisterAssetPathMsg)),
                ResolveSucceeded = resolver.Succeeded,
                ResolveFailures = resolveFailures,
                LogErrors = errors,
                Process = after.Minus(before),
                Spans = snapshot?.Spans,
                Breakdown = snapshot?.Breakdown,
                Counters = snapshot?.Counters,
            };
        }

        private sealed record OpenOutcome(
            bool Opened, double OpenMs, double TotalMs, int Entities, int Components, IReadOnlyList<string> MissingExtensions);

        /// <summary>UI 文脈(ループスレッド)上で開き、非同期経路の解決が全部送り終わるまで待つ。</summary>
        private async Task<OpenOutcome> OpenAndSettleAsync(
            AssetId levelId, ZenEditor.Reflection.TypeRegistry schema, ISyncAssetPathResolver resolver, ISceneSyncBridge bridge)
        {
            var scene = _services.GetRequiredService<ISceneService>();
            // エディタと同じ引数で組む(EditorServicesModule)。解決コンテキスト = この UI 文脈。進捗表示は無し。
            // プロジェクト設定(既定 Experience 等)の読み口はエディタでは App が登録する。CLI には無いので、エディタと同じ
            // 層構成の設定(ConfigService.ForEditorLayout)から同じ実装で作る = プロジェクト設定からだけ参照される
            // アセット(Experience とその依存)も解決・cook の対象に入る。
            IGameSettingsSource? registeredSettings = _services.GetService<IGameSettingsSource>();
            using var ownedSettings = registeredSettings == null
                ? new ZenEditor.ScriptData.GameSettingsSource(
                    ZenEditor.Settings.ConfigService.ForEditorLayout(EditorPaths.SavedDir, EditorPaths.EngineDir, EditorPaths.ConfigDir))
                : null;
            using var sync = new SceneSyncService(
                bridge, schema, resolver, SynchronizationContext.Current, progress: null,
                _services.GetService<IEntityVisibilityService>(),
                _services.GetService<LevelSettingsExtension>(),
                registeredSettings ?? ownedSettings);
            var settled = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
            void OnSettled() => settled.TrySetResult();
            void OnSceneChanged()
            {
                if (scene.ActiveDocument is { } document)
                {
                    sync.Attach(document); // エディタの SceneSyncContribution と同じ(同期でスナップショット)
                }
            }
            sync.AssetResolvesSettled += OnSettled;
            scene.ActiveSceneChanged += OnSceneChanged;
            try
            {
                Stopwatch watch = Stopwatch.StartNew();
                bool opened = await scene.OpenSceneAsync(levelId);
                double openMs = watch.Elapsed.TotalMilliseconds;
                if (opened && sync.PendingAssetResolves > 0)
                {
                    await settled.Task; // 継続は UI 文脈へ戻る(最後の Post の処理が終わった後)
                }
                double totalMs = watch.Elapsed.TotalMilliseconds;

                int entities = 0;
                int components = 0;
                var missing = new List<string>();
                if (scene.ActiveDocument is { } document)
                {
                    CountEntities(document.Asset.Entities, ref entities, ref components);
                    var registered = _services.GetServices<IEntityDocumentExtension>()
                        .Select(e => e.Kind).ToHashSet(StringComparer.Ordinal);
                    missing.AddRange(document.Asset.Extensions
                        .Select(e => e.Kind).Where(kind => !registered.Contains(kind)).Distinct());
                }
                return new OpenOutcome(opened, openMs, totalMs, entities, components, missing);
            }
            finally
            {
                scene.ActiveSceneChanged -= OnSceneChanged;
                sync.AssetResolvesSettled -= OnSettled;
            }
        }

        private static void CountEntities(IEnumerable<Entity> entities, ref int entityCount, ref int componentCount)
        {
            foreach (Entity entity in entities)
            {
                entityCount++;
                componentCount += entity.Components.Count;
                CountEntities(entity.Children, ref entityCount, ref componentCount);
            }
        }

        private static AssetId ResolveLevel(IAssetRegistry registry, string levelPath)
        {
            if (registry.TryGetAsset(levelPath, out AssetRecord record)
                || registry.TryGetAsset(levelPath + AssetFile.Extension, out record))
            {
                return record.AssetId;
            }
            throw new OperationException($"Level not found: {levelPath}");
        }

        private static double? Round(double? value) => value == null ? null : Math.Round(value.Value, 3);

        // ===== 送信先(数えるだけ) =====

        private sealed class CountingSceneSyncBridge : ISceneSyncBridge
        {
            private readonly Dictionary<string, long> _counts = new(StringComparer.Ordinal);

            public event Action<SceneSyncMessage>? Received
            {
                add { }
                remove { }
            }

            public IReadOnlyDictionary<string, long> Counts
            {
                get { lock (_counts) { return new Dictionary<string, long>(_counts, StringComparer.Ordinal); } }
            }

            public long ComponentFieldBytes { get; private set; }

            public void Send(SceneSyncMessage message)
            {
                lock (_counts)
                {
                    string name = message.GetType().Name;
                    _counts[name] = _counts.GetValueOrDefault(name) + 1;
                    if (message is AttachComponentMsg attach)
                    {
                        ComponentFieldBytes += attach.Fields.Length;
                    }
                }
            }
        }

        // ===== 解決の成否の記録(失敗を成功に混ぜない。§3.1-5) =====

        internal sealed class RecordingAssetPathResolver : ISyncAssetPathResolver
        {
            private readonly ISyncAssetPathResolver _inner;
            private readonly IAssetRegistry _registry;
            private readonly object _lock = new();
            private readonly List<BenchResolveFailure> _failures = new();
            private long _succeeded;

            public RecordingAssetPathResolver(ISyncAssetPathResolver inner, IAssetRegistry registry)
            {
                _inner = inner;
                _registry = registry;
            }

            public long Succeeded => Interlocked.Read(ref _succeeded);

            public IReadOnlyList<BenchResolveFailure> Failures
            {
                get { lock (_lock) { return _failures.ToArray(); } }
            }

            public bool TryResolve(AssetId id, out string absolutePath, out IReadOnlyList<AssetId> dependencies)
            {
                bool resolved;
                try
                {
                    resolved = _inner.TryResolve(id, out absolutePath, out dependencies);
                }
                catch (Exception e)
                {
                    Record(id, $"{e.GetType().Name}: {e.Message}");
                    throw; // 挙動はエディタと同じ(SceneSyncService が未解決として扱う)
                }
                if (resolved)
                {
                    Interlocked.Increment(ref _succeeded);
                }
                else
                {
                    Record(id, "not resolved (missing asset, cook failure or cycle; see logErrors)");
                }
                return resolved;
            }

            public bool RequiresCook(AssetId id) => _inner.RequiresCook(id);

            public IReadOnlyList<AssetId> CookedDependentsOf(AssetId id) => _inner.CookedDependentsOf(id);

            /// <summary>非同期版も内側へそのまま渡す(既定実装 = 同期の TryResolve にすると、エディタと違う待ち方を測ってしまう)。</summary>
            public async Task<ResolvedAssetPath?> ResolveAsync(AssetId id)
            {
                ResolvedAssetPath? resolved;
                try
                {
                    resolved = await _inner.ResolveAsync(id).ConfigureAwait(false);
                }
                catch (Exception e)
                {
                    Record(id, $"{e.GetType().Name}: {e.Message}");
                    throw; // 挙動はエディタと同じ(SceneSyncService が未解決として扱う)
                }
                if (resolved != null)
                {
                    Interlocked.Increment(ref _succeeded);
                }
                else
                {
                    Record(id, "not resolved (missing asset, cook failure or cycle; see logErrors)");
                }
                return resolved;
            }

            private void Record(AssetId id, string reason)
            {
                string path = _registry.TryGetAsset(id, out AssetRecord record) ? record.Path : "(not in the asset registry)";
                lock (_lock)
                {
                    _failures.Add(new BenchResolveFailure(id.ToString(), path, reason));
                }
            }
        }
    }

    internal sealed record BenchResolveFailure(string Id, string Path, string Reason);

    /// <summary>プロセス全体の資源の使用量(実行の前後の差)。</summary>
    internal sealed record ProcessSample(double CpuMs, long AllocatedBytes, int Gen0, int Gen1, int Gen2, long PeakWorkingSetBytes)
    {
        public static ProcessSample Take()
        {
            using Process process = Process.GetCurrentProcess();
            return new ProcessSample(process.TotalProcessorTime.TotalMilliseconds, GC.GetTotalAllocatedBytes(precise: true),
                GC.CollectionCount(0), GC.CollectionCount(1), GC.CollectionCount(2), process.PeakWorkingSet64);
        }

        /// <summary>差分(ピーク作業セットは後の値そのもの)。</summary>
        public ProcessSample Minus(ProcessSample before) => new(
            Math.Round(CpuMs - before.CpuMs, 1), AllocatedBytes - before.AllocatedBytes,
            Gen0 - before.Gen0, Gen1 - before.Gen1, Gen2 - before.Gen2, PeakWorkingSetBytes);
    }

    /// <summary>1 回分の結果(JSON の runs[] 要素)。</summary>
    internal sealed record BenchRunResult
    {
        public string Level { get; init; } = string.Empty;
        public string LevelId { get; init; } = string.Empty;
        public bool Success { get; init; }
        public IReadOnlyList<string> FailureReasons { get; init; } = Array.Empty<string>();
        /// <summary>開き始め → 参照アセットの解決(cook)を全部送り終えるまで。</summary>
        public double? TotalMs { get; init; }
        /// <summary>OpenSceneAsync(読み込み・Hydrate・document・スナップショット)。UI 起点の経過時間。</summary>
        public double? OpenMs { get; init; }
        /// <summary>開いた後、バックグラウンドの cook-on-resolve を待った時間。</summary>
        public double? ResolveTailMs { get; init; }
        /// <summary>UI 文脈で同期に走った区間の和集合(UI が固まっていた時間)。テレメトリ無しは null。</summary>
        public double? UiOccupiedMs { get; init; }
        /// <summary>実際に cooker を走らせたアセット数(warm なのに 0 でなければ warm ではなかった)。テレメトリ無しは null。</summary>
        public long? CookedAssets { get; init; }
        public string? ColdCache { get; init; }
        public int Entities { get; init; }
        public int Components { get; init; }
        public IReadOnlyDictionary<string, long> Messages { get; init; } = new Dictionary<string, long>();
        public long ComponentFieldBytes { get; init; }
        public long RegisteredAssetPaths { get; init; }
        public long ResolveSucceeded { get; init; }
        public IReadOnlyList<BenchResolveFailure> ResolveFailures { get; init; } = Array.Empty<BenchResolveFailure>();
        public IReadOnlyList<string> LogErrors { get; init; } = Array.Empty<string>();
        public ProcessSample? Process { get; init; }
        public IReadOnlyDictionary<string, BenchSpanStats>? Spans { get; init; }
        public IReadOnlyDictionary<string, BenchSpanStats>? Breakdown { get; init; }
        public IReadOnlyDictionary<string, long>? Counters { get; init; }
    }
}
