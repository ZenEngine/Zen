using System;
using System.Collections.Concurrent;
using System.Collections.Generic;
using System.Collections.Immutable;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Threading;
using System.Threading.Tasks;
using ZenEditor.Core.Diagnostics;
using ZenEditor.Core.Services;
using ZenEditor.Core.Sync;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// アセット参照 Guid → **ランタイムが読める**実ファイル絶対パスの解決(SceneSync の <c>RegisterAssetPath</c> 送出用)。
    /// 索引(IAssetRegistry)で仮想パスへ、マウント(IContentMount)で実パスへ(AssetManager のロード経路と同型)。
    ///
    /// ランタイムがソース .znasset を直接読めない型(<see cref="AssetTypeDescriptor.RuntimeUsesCookedOutput"/>、
    /// 例: material=グラフ payload / texture=TextureSource payload)は、その場で cooker を駆動して
    /// <c>Intermediate/Cooked/&lt;guid&gt;.znasset</c> を生成し(**cook-on-resolve**)、そのパスを返す。
    /// cooked が参照する他アセット(material→albedo テクスチャ等)は cooker の宣言
    /// (<see cref="AssetCookResult.Dependencies"/>)をそのまま報告し、SceneSync が依存の RegisterAssetPath も送る。
    /// 型の特判はしない(descriptor のデータ駆動)。
    ///
    /// dev 前提: エディタ組込みランタイムは同一マシン/同一 FS なので絶対パスをそのまま使える。
    ///
    /// UI 非依存(Core)。エディタ(App が DI 登録)とヘッドレスのベンチ(<c>zen bench level-open</c>)が同じ実装を使う
    /// = ユーザーが体験する cook-on-resolve の経路をそのまま測れる(EditorPerfMeasurement.md §3.1)。
    /// </summary>
    public sealed class AssetPathResolver : ISyncAssetPathResolver
    {
        private readonly IAssetRegistry _registry;
        private readonly IContentMount _mount;
        private readonly IAssetTypeRegistry _types;
        private readonly ILogService _log;

        // cook-on-resolve のメモリキャッシュ。鮮度の真実は cooked 隣接の .cookmanifest
        // (staticKey + 実際に開かれた依存のハッシュ)で、これはセッション内の再検証省略用。
        // タイムスタンプは使わない(コピー/チェックアウトで嘘をつく)。
        // RequiresCook(UI スレッド)と ResolveAsync(バックグラウンド解決。SceneSyncService が複数アセットを
        // 同時に呼ぶ)の両方から触るためロック保護。同一 id の cook は _inFlight で 1 本にまとめ、異なる id は並列。
        // ProductLength/ProductWriteTimeUtc = 公開時の product の姿。差し替え(CLI の上書き・破損・削除)を
        // ハッシュ計算なしで検知する(変わっていれば CookService へ落として記録との照合をやり直す)。
        private sealed record CookedEntry(
            string OutputPath, IReadOnlyList<AssetId> Dependencies, string StaticKey,
            IReadOnlyList<CookManifest.CookDependencyEntry> SourceDeps, long ProductLength, long ProductWriteTimeUtcTicks);
        private readonly Dictionary<AssetId, CookedEntry> _cooked = new();
        private readonly HashSet<AssetTypeId> _warnedSourceRegisteredTypes = new(); // §5 違反警告の型ごと dedupe
        private readonly object _gate = new();

        // 実行中の解決(AssetId → その完了)。同じ id の cook は 1 本だけ走らせ(AssetSystemV2 §6: 並行 resolve が同じ出力へ
        // 同時に書く事故の防止)、後から来た要求は**同じ Task を非同期で待つ**(スレッドを止めない。EditorPerfMeasurement.md §11:
        // 旧実装は per-id の Monitor で待ち、共有の依存を待つスレッドがスレッドプールを塞いで並列度が落ちていた)。
        // 完了したら取り除く(結果の再利用はメモリキャッシュ _cooked の役。失敗は残さない = 次の要求で再試行できる)。
        private readonly ConcurrentDictionary<AssetId, Task<ResolvedAssetPath?>> _inFlight = new();

        // cook の同時実行数の上限(論理コア数)。待つ側は枠を持たない(枠を持つのは実際に cook するものだけ)。
        private readonly SemaphoreSlim _cookSlots = new(Math.Max(1, Environment.ProcessorCount), Math.Max(1, Environment.ProcessorCount));

        // cook-on-resolve の循環ガード(AssetSystemV2 §6)。cook の中から(cooker が)解決を呼び、その連鎖が同じ id へ
        // 戻ったら循環 = データ異常としてエラーにする(自分の完了を待ち合う永久待ちにしない)。非同期の継続をまたぐので AsyncLocal。
        // 空でない = cook の中からの入れ子の解決 → cook の枠を取らない(親が枠を持ったまま待つので、取ると枠が尽きて止まる)。
        private static readonly AsyncLocal<ImmutableHashSet<AssetId>?> s_cookChain = new();

        // BuildKey の静的部(staticKey)は CookManifest.BuildStaticKey(Core)。CLI の cook と同じ関数を使う =
        // 同じ Intermediate/Cooked を共有しても、互いの成果物を stale と見なして焼き直し合わない。

        private readonly CookService _cookService;

        public AssetPathResolver(IAssetRegistry registry, IContentMount mount, IAssetTypeRegistry types, ILogService log)
        {
            _registry = registry;
            _mount = mount;
            _types = types;
            _log = log;
            _cookService = new CookService(MakeLocator);
        }

        /// <summary>
        /// 同期版 = <see cref="ResolveAsync"/> の完了を待つだけ(SceneSync の同期経路 = メモリキャッシュ命中が主)。
        /// 中の継続は ConfigureAwait(false) と Task.Run なので、UI スレッドから呼んでも UI スレッドへ戻る継続を待ち合わない。
        /// </summary>
        public bool TryResolve(AssetId id, out string absolutePath, out IReadOnlyList<AssetId> dependencies)
        {
            ResolvedAssetPath? resolved = ResolveAsync(id).GetAwaiter().GetResult();
            absolutePath = resolved?.AbsolutePath ?? string.Empty;
            dependencies = resolved?.Dependencies ?? Array.Empty<AssetId>();
            return resolved != null;
        }

        /// <summary>
        /// 解決(cook-on-resolve)。索引引き・ソース直読み型・メモリキャッシュ命中は呼び出し元のスレッドで同期に終わる
        /// (完了済みの Task)。cook が要るときは、同じ id の cook を 1 本にまとめ(先行があればその完了を**非同期で**待つ)、
        /// cook 本体は枠(論理コア数)を取ってスレッドプールで走らせる。
        /// </summary>
        public async Task<ResolvedAssetPath?> ResolveAsync(AssetId id)
        {
            using Activity? activity = EditorTelemetry.Cook.StartActivity(EditorTelemetry.Spans.CookResolve);
            // 既定は fail(null で返る・例外で抜ける どちらも fail のまま)。成功経路が result を上書きする。
            activity?.SetTag("result", "fail");
            activity?.SetTag("id", id.ToString()); // 時系列で待ちの連鎖を追うため(小計の tag ではない)
            if (!_registry.TryGetAsset(id, out AssetRecord record)
                || !_mount.TryResolve(record.Path, out string realPath)
                || string.IsNullOrEmpty(realPath))
            {
                return null;
            }
            string sourcePath = Path.GetFullPath(realPath);
            if (activity != null)
            {
                activity.SetTag("type", _types.TryGetTypeByWireId(record.TypeId, out Type? clrType) && clrType != null
                    ? clrType.Name : record.TypeId.ToString());
            }

            // cooker 未整備の型の暫定フォールバック: source をそのまま登録する。
            // 設計(§5)は「ランタイムは product しか読まない」なので、ここに来る=違反。黙って通さず
            // 型ごとに 1 回警告する(スパム防止)。依存はヘッダ ImportMap の Hard 参照を返す
            // (deps-first 登録の契約は cooked 経路と同じに保つ)。
            if (!TryGetRuntimeCookedDescriptor(record.TypeId, out AssetTypeDescriptor? descriptor))
            {
                bool firstWarning;
                lock (_gate) { firstWarning = _warnedSourceRegisteredTypes.Add(record.TypeId); }
                if (firstWarning)
                {
                    _log.Log(LogLevel.Warning,
                        $"型 id={record.TypeId:X8} は cooker 未整備のため source を直接ランタイムへ登録します" +
                        $"(設計 §5 違反の暫定経路): {record.Path}", "LogCook", "Editor");
                }
                IReadOnlyList<AssetId> sourceDependencies = Array.Empty<AssetId>();
                if (AssetFile.TryReadHeader(sourcePath, out AssetFileHeader selfHeader)
                    && selfHeader.Imports.Count > 0)
                {
                    sourceDependencies = selfHeader.Imports
                        .Where(import => import.Kind == AssetRefKind.Hard && import.Id.IsValid)
                        .Select(import => import.Id)
                        .Distinct()
                        .ToArray();
                }
                activity?.SetTag("result", "source"); // ヘッダを読み終えてから(読みで投げたら fail のまま)
                return new ResolvedAssetPath(sourcePath, sourceDependencies);
            }

            // cook-on-resolve: 静的部(ソース/設定/実装)+ 記録済み依存の内容が不変ならキャッシュした
            // cooked を返す。依存の鮮度はマニフェスト記録(実際に開かれたソース)のハッシュ照合。
            uint sourceSchemaVersion = AssetFile.TryReadHeader(sourcePath, out AssetFileHeader sourceHeader)
                ? sourceHeader.SchemaVersion : 0u;
            object? options = descriptor!.Cooker!.CreateDefaultOptions();
            string staticKey = CookManifest.BuildStaticKey(descriptor.Cooker, sourcePath, options, sourceSchemaVersion);

            // 循環ガード: cook の中からの解決の連鎖が同じ id に戻ってきた = 循環データ。
            // 自分の完了を待ち合う永久待ちにせず、エラーとして未解決で返す。
            ImmutableHashSet<AssetId>? chain = s_cookChain.Value;
            if (chain != null && chain.Contains(id))
            {
                _log.Log(LogLevel.Error,
                    $"cook-on-resolve cycle detected at {record.Path}({id}). 依存が循環しています。",
                    "LogCook", "Editor");
                return null;
            }

            // cook の中から(cooker が)呼んだ入れ子の解決: 合流も枠も使わず、この cook のスレッドでその場で cook する。
            // 合流すると、枠待ちの先行(枠は親たちが持っている)を待つ永久待ちになりうる。同じ出力への同時書き込みは
            // CookService の出力ロック(プロセス横断の名前付き Mutex)が直列化し、後から来た側は新鮮な成果物を再利用する。
            if (chain != null)
            {
                if (TryGetFreshMemoryEntry(id, staticKey, out CookedEntry? nestedFresh))
                {
                    activity?.SetTag("result", "memory-hit");
                    return new ResolvedAssetPath(nestedFresh!.OutputPath, nestedFresh.Dependencies);
                }
                return CookOnThisThread(id, record, sourcePath, descriptor, options, staticKey, chain, activity);
            }

            bool joined = false;
            while (true)
            {
                if (TryGetFreshMemoryEntry(id, staticKey, out CookedEntry? fresh))
                {
                    activity?.SetTag("result", joined ? "joined" : "memory-hit");
                    return new ResolvedAssetPath(fresh!.OutputPath, fresh.Dependencies);
                }

                var leader = new TaskCompletionSource<ResolvedAssetPath?>(TaskCreationOptions.RunContinuationsAsynchronously);
                Task<ResolvedAssetPath?> running = _inFlight.GetOrAdd(id, leader.Task);
                if (running != leader.Task)
                {
                    // 先行の cook に合流する(スレッドを止めずに待つ)。先行は完了を知らせる**前に**表から取り除くので、
                    // 合流から戻った後の見直しで同じ(完了済みの)Task を再び掴むことはない。
                    using (Activity? wait = EditorTelemetry.Cook.StartActivity(EditorTelemetry.Spans.CookWaitLock))
                    {
                        wait?.SetTag("kind", "asset");
                        try
                        {
                            await running.ConfigureAwait(false);
                        }
                        catch (Exception)
                        {
                            // 先行の例外は先行の呼び出し元へ伝わっている。合流した側は未解決として扱う(下)。
                        }
                    }
                    if (!running.IsCompletedSuccessfully || running.Result == null)
                    {
                        return null; // 先行の失敗をそのまま受ける(同じ失敗を合流した数だけ重ねて走らせない)
                    }
                    // 先行の結果が**自分の鍵**で新鮮か確かめる(待っている間にソースが変わっていれば自分が cook する)。
                    joined = true;
                    continue;
                }

                ResolvedAssetPath? result;
                try
                {
                    result = await CookAsync(id, record, sourcePath, descriptor, options, staticKey, activity).ConfigureAwait(false);
                }
                catch (Exception e)
                {
                    _inFlight.TryRemove(new KeyValuePair<AssetId, Task<ResolvedAssetPath?>>(id, leader.Task));
                    leader.SetException(e);
                    _ = leader.Task.Exception; // 合流者が居なくても未観測の例外として報告させない(呼び出し元へは下で投げる)
                    throw;
                }
                // 取り除いてから完了を知らせる(逆だと、合流者の見直しが完了済みの同じ Task を掴んで回り続ける窓ができる)。
                _inFlight.TryRemove(new KeyValuePair<AssetId, Task<ResolvedAssetPath?>>(id, leader.Task));
                leader.SetResult(result);
                return result;
            }
        }

        /// <summary>
        /// cook 本体をスレッドプールで走らせる(先行役だけ)。cook の枠(論理コア数)を取ってから。
        /// 枠の取得と計測の終了は同じ try の中(計測のリスナーが投げても、取った枠は finally で返す)。
        /// </summary>
        private async Task<ResolvedAssetPath?> CookAsync(
            AssetId id, AssetRecord record, string sourcePath, AssetTypeDescriptor descriptor, object? options, string staticKey,
            Activity? activity)
        {
            bool acquired = false;
            try
            {
                using (Activity? wait = EditorTelemetry.Cook.StartActivity(EditorTelemetry.Spans.CookWaitLock))
                {
                    wait?.SetTag("kind", "slot");
                    await _cookSlots.WaitAsync().ConfigureAwait(false);
                    acquired = true;
                }
                return await Task.Run(() =>
                    CookOnThisThread(id, record, sourcePath, descriptor, options, staticKey, chain: null, activity)).ConfigureAwait(false);
            }
            finally
            {
                if (acquired)
                {
                    _cookSlots.Release();
                }
            }
        }

        /// <summary>
        /// 今のスレッドで cook する。cook の連鎖(循環ガード)に自分を足してから = cooker が中から解決を呼んだとき、
        /// その解決は入れ子として扱われ(合流も枠も使わない)、連鎖が自分へ戻れば循環として止まる。
        /// </summary>
        private ResolvedAssetPath? CookOnThisThread(
            AssetId id, AssetRecord record, string sourcePath, AssetTypeDescriptor descriptor, object? options, string staticKey,
            ImmutableHashSet<AssetId>? chain, Activity? activity)
        {
            ImmutableHashSet<AssetId>? outer = s_cookChain.Value;
            s_cookChain.Value = (chain ?? ImmutableHashSet<AssetId>.Empty).Add(id);
            try
            {
                return CookAndPublish(id, record, sourcePath, descriptor, options, staticKey, activity);
            }
            finally
            {
                s_cookChain.Value = outer;
            }
        }

        /// <summary>メモリキャッシュの鮮度確認(ハッシュ照合は _gate の外で行う=UI をブロックしない)。</summary>
        private bool TryGetFreshMemoryEntry(AssetId id, string staticKey, out CookedEntry? entry)
        {
            lock (_gate)
            {
                _cooked.TryGetValue(id, out entry);
            }
            if (entry == null || entry.StaticKey != staticKey)
            {
                return false;
            }
            using Activity? activity = EditorTelemetry.Cook.StartActivity(EditorTelemetry.Spans.CookFreshCheck);
            // 依存照合は Core の 1 本(CookManifest.DependenciesStillMatch)。CLI の closure と同じ判定。
            // product の差し替え/破損は公開時のサイズ+更新時刻との比較で検知(変わっていれば CookService で記録と照合し直す)。
            return ProductUnchanged(entry)
                && CookManifest.DependenciesStillMatch(entry.SourceDeps, MakeLocator());
        }

        private static bool ProductUnchanged(CookedEntry entry)
        {
            var info = new FileInfo(entry.OutputPath);
            return info.Exists && info.Length == entry.ProductLength && info.LastWriteTimeUtc.Ticks == entry.ProductWriteTimeUtcTicks;
        }

        private static CookedEntry MakeEntry(string outputPath, IReadOnlyList<AssetId> deps, CookManifest manifest)
        {
            var info = new FileInfo(outputPath);
            return new CookedEntry(outputPath, deps, manifest.StaticKey, manifest.Dependencies,
                info.Exists ? info.Length : -1, info.Exists ? info.LastWriteTimeUtc.Ticks : 0);
        }

        /// <summary>依存鍵 ⇔ 実パスの往復(EditorPaths は起動後に変わり得るので呼ぶたびに作る。軽量)。</summary>
        private CookDependencyLocator MakeLocator() => CookDependencyLocator.FromEditorPaths(_mount, _registry);

        /// <summary>
        /// cook 本体(同じ id につき 1 本 = <see cref="ResolveAsync"/> の先行役だけが呼ぶ)。手順は Core の <see cref="CookService"/>
        /// (照会 → 派生キャッシュ → temp へ cook → 検証 → atomic 公開 → 記録)。CLI の cook/closure と同じ 1 本 =
        /// ここに独自の鮮度判定や公開は置かない。失敗は null(未解決扱い。RegisterAssetPath を送らない)。
        /// </summary>
        private ResolvedAssetPath? CookAndPublish(
            AssetId id, AssetRecord record, string sourcePath, AssetTypeDescriptor descriptor,
            object? options, string staticKey, Activity? activity)
        {
            string outDir = Path.Combine(EditorPaths.CookCacheDir, "Cooked");
            string outputPath = Path.GetFullPath(Path.Combine(outDir, id.ToString() + ".znasset"));

            _log.Log(LogLevel.Info, $"Resolving cooked {record.Path}...", "LogCook", "Editor");
            CookServiceResult result = _cookService.EnsureCooked(id, sourcePath, descriptor.Cooker!, options, outputPath,
                line => _log.Log(LogLevel.Info, line, "LogCook", "Editor"));
            if (!result.Success || result.Manifest == null)
            {
                _log.Log(LogLevel.Error,
                    $"cook-on-resolve failed for {record.Path}: {string.Join("; ", result.Errors)}", "LogCook", "Editor");
                return null; // 未解決扱い(RegisterAssetPath を送らない。dedupe に汚染されない)
            }
            if (result.Reuse == CookReuse.Cooked)
            {
                _log.Log(LogLevel.Info, $"Cooked {record.Path}", "LogCook", "Editor");
            }
            activity?.SetTag("result", result.Reuse switch
            {
                CookReuse.Fresh => "disk-hit",
                CookReuse.DerivedCache => "ddc-restore",
                _ => "cooked",
            });
            lock (_gate)
            {
                _cooked[id] = MakeEntry(outputPath, result.RuntimeDependencies, result.Manifest);
            }
            return new ResolvedAssetPath(outputPath, result.RuntimeDependencies);
        }

        /// <summary>
        /// 重い cook が必要か(= UI スレッドで解決してはいけないか)。メッシュ等のソース直読み型と、
        /// cook キャッシュが有効なものは false(TryResolve は索引引きだけで返る)。
        /// </summary>
        /// <summary>
        /// <paramref name="id"/> を cook の入力として読んだ(記録の Asset 依存に持つ)、このセッションで解決済みの資産
        /// (Docs/Design/MaterialInstance.md §4: 中間のマテリアルインスタンスを保存したら、それを畳んだインスタンスを作り直す)。
        /// </summary>
        public IReadOnlyList<AssetId> CookedDependentsOf(AssetId id)
        {
            string key = id.ToString();
            var dependents = new List<AssetId>();
            lock (_gate)
            {
                foreach ((AssetId owner, CookedEntry entry) in _cooked)
                {
                    if (owner != id && entry.SourceDeps.Any(d => d.Kind == CookDependencyKind.Asset && d.Key == key))
                    {
                        dependents.Add(owner);
                    }
                }
            }
            return dependents;
        }

        public bool RequiresCook(AssetId id)
        {
            if (!_registry.TryGetAsset(id, out AssetRecord record)
                || !_mount.TryResolve(record.Path, out string realPath)
                || string.IsNullOrEmpty(realPath))
            {
                return false; // 解決不能 → TryResolve も即 false で返る(軽量)ので同期経路でよい
            }
            if (!TryGetRuntimeCookedDescriptor(record.TypeId, out _))
            {
                return false; // ソース直読み型(メッシュ等)
            }
            // UI スレッドではハッシュ計算(数 MB の読み込み)をしない。メモリキャッシュ命中時だけ「cook 不要」
            // (= セッション内で一度ハッシュ検証済み)。未検証はバックグラウンド経路に回し、そちらで
            // ディスクキャッシュ(サイドカーのハッシュ照合)により即返す。
            lock (_gate)
            {
                return !(_cooked.TryGetValue(id, out CookedEntry? cached) && File.Exists(cached.OutputPath));
            }
        }

        // 「ランタイムは cook 出力を読む」型なら descriptor を返す(cooker 必須)。
        private bool TryGetRuntimeCookedDescriptor(AssetTypeId typeId, out AssetTypeDescriptor? descriptor)
        {
            descriptor = null;
            if (!_types.TryGetTypeByWireId(typeId, out Type? clrType) || clrType == null
                || !_types.TryGetType(clrType, out AssetTypeDescriptor found)
                || !found.RuntimeUsesCookedOutput || found.Cooker == null)
            {
                return false;
            }
            descriptor = found;
            return true;
        }
    }
}
