using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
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
        // RequiresCook(UI スレッド)と TryResolve(バックグラウンド解決。SceneSyncService が複数アセットを
        // 同時に呼ぶ)の両方から触るためロック保護。同一 id の cook は _cookLocks で直列化、異なる id は並列。
        // ProductLength/ProductWriteTimeUtc = 公開時の product の姿。差し替え(CLI の上書き・破損・削除)を
        // ハッシュ計算なしで検知する(変わっていれば CookService へ落として記録との照合をやり直す)。
        private sealed record CookedEntry(
            string OutputPath, IReadOnlyList<AssetId> Dependencies, string StaticKey,
            IReadOnlyList<CookManifest.CookDependencyEntry> SourceDeps, long ProductLength, long ProductWriteTimeUtcTicks);
        private readonly Dictionary<AssetId, CookedEntry> _cooked = new();
        private readonly HashSet<AssetTypeId> _warnedSourceRegisteredTypes = new(); // §5 違反警告の型ごと dedupe
        private readonly object _gate = new();

        // 同一 AssetId の cook 全体を直列化するロック(AssetSystemV2 §6: 並行 resolve が同じ出力へ
        // 同時に書く事故の防止)。_gate はロック表と結果キャッシュの保護のみ(cook 中は保持しない=
        // 異なる id の cook は並列のまま)。
        private readonly Dictionary<AssetId, object> _cookLocks = new();

        // cook-on-resolve の循環ガード(AssetSystemV2 §6)。解決チェーンが同一スレッドで同じ id へ
        // 再入したら循環 = データ異常としてエラーにする(無限再帰させない)。
        [ThreadStatic] private static HashSet<AssetId>? t_resolving;

        private object GetCookLock(AssetId id)
        {
            lock (_gate)
            {
                if (!_cookLocks.TryGetValue(id, out object? cookLock))
                {
                    cookLock = new object();
                    _cookLocks[id] = cookLock;
                }
                return cookLock;
            }
        }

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

        public bool TryResolve(AssetId id, out string absolutePath, out IReadOnlyList<AssetId> dependencies)
        {
            using Activity? activity = EditorTelemetry.Cook.StartActivity(EditorTelemetry.Spans.CookResolve);
            // 既定は fail(false で返る・例外で抜ける どちらも fail のまま)。成功経路が result を上書きする。
            activity?.SetTag("result", "fail");
            return TryResolveCore(id, activity, out absolutePath, out dependencies);
        }

        private bool TryResolveCore(
            AssetId id, Activity? activity, out string absolutePath, out IReadOnlyList<AssetId> dependencies)
        {
            absolutePath = string.Empty;
            dependencies = Array.Empty<AssetId>();
            if (!_registry.TryGetAsset(id, out AssetRecord record)
                || !_mount.TryResolve(record.Path, out string realPath)
                || string.IsNullOrEmpty(realPath))
            {
                return false;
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
                absolutePath = sourcePath;
                if (AssetFile.TryReadHeader(sourcePath, out AssetFileHeader selfHeader)
                    && selfHeader.Imports.Count > 0)
                {
                    dependencies = selfHeader.Imports
                        .Where(import => import.Kind == AssetRefKind.Hard && import.Id.IsValid)
                        .Select(import => import.Id)
                        .Distinct()
                        .ToArray();
                }
                activity?.SetTag("result", "source"); // ヘッダを読み終えてから(読みで投げたら fail のまま)
                return true;
            }

            // cook-on-resolve: 静的部(ソース/設定/実装)+ 記録済み依存の内容が不変ならキャッシュした
            // cooked を返す。依存の鮮度はマニフェスト記録(実際に開かれたソース)のハッシュ照合。
            uint sourceSchemaVersion = AssetFile.TryReadHeader(sourcePath, out AssetFileHeader sourceHeader)
                ? sourceHeader.SchemaVersion : 0u;
            object? options = descriptor!.Cooker!.CreateDefaultOptions();
            string staticKey = CookManifest.BuildStaticKey(descriptor.Cooker, sourcePath, options, sourceSchemaVersion);
            if (TryGetFreshMemoryEntry(id, staticKey, out CookedEntry? fresh))
            {
                absolutePath = fresh!.OutputPath;
                dependencies = fresh.Dependencies;
                activity?.SetTag("result", "memory-hit");
                return true;
            }

            // 循環ガード: 解決チェーンが同一スレッドで同じ id に戻ってきた = 循環データ。
            // 無限再帰させず、エラーとして未解決で返す。
            t_resolving ??= new HashSet<AssetId>();
            if (!t_resolving.Add(id))
            {
                _log.Log(LogLevel.Error,
                    $"cook-on-resolve cycle detected at {record.Path}({id}). 依存が循環しています。",
                    "LogCook", "Editor");
                return false;
            }
            try
            {
                // 同一 id の cook はここで直列化(異なる id は並列のまま)。別要求が同じ依存を cook 中なら、ここで待って合流する。
                object cookLock = GetCookLock(id);
                bool taken = false;
                try
                {
                    // 取得と待ち span の終了を同じ try の中に置く(span の終了=リスナーが投げても、取ったロックは finally で外れる)。
                    using (Activity? wait = EditorTelemetry.Cook.StartActivity(EditorTelemetry.Spans.CookWaitLock))
                    {
                        wait?.SetTag("kind", "asset");
                        System.Threading.Monitor.Enter(cookLock, ref taken);
                    }
                    return CookAndPublishLocked(id, record, sourcePath, descriptor, options, staticKey, activity,
                        out absolutePath, out dependencies);
                }
                finally
                {
                    if (taken)
                    {
                        System.Threading.Monitor.Exit(cookLock);
                    }
                }
            }
            finally
            {
                t_resolving.Remove(id);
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
        /// cook 本体(per-id ロック内)。手順は Core の <see cref="CookService"/>(照会 → 派生キャッシュ → temp へ cook →
        /// 検証 → atomic 公開 → 記録)。CLI の cook/closure と同じ 1 本 = ここに独自の鮮度判定や公開は置かない。
        /// </summary>
        private bool CookAndPublishLocked(
            AssetId id, AssetRecord record, string sourcePath, AssetTypeDescriptor descriptor,
            object? options, string staticKey, Activity? activity,
            out string absolutePath, out IReadOnlyList<AssetId> dependencies)
        {
            absolutePath = string.Empty;
            dependencies = Array.Empty<AssetId>();

            // ロック取得待ちの間に他スレッドが焼き終えた場合の再チェック。
            if (TryGetFreshMemoryEntry(id, staticKey, out CookedEntry? fresh))
            {
                absolutePath = fresh!.OutputPath;
                dependencies = fresh.Dependencies;
                activity?.SetTag("result", "memory-hit");
                return true;
            }

            string outDir = Path.Combine(EditorPaths.CookCacheDir, "Cooked");
            string outputPath = Path.GetFullPath(Path.Combine(outDir, id.ToString() + ".znasset"));

            _log.Log(LogLevel.Info, $"Resolving cooked {record.Path}...", "LogCook", "Editor");
            CookServiceResult result = _cookService.EnsureCooked(id, sourcePath, descriptor.Cooker!, options, outputPath,
                line => _log.Log(LogLevel.Info, line, "LogCook", "Editor"));
            if (!result.Success || result.Manifest == null)
            {
                _log.Log(LogLevel.Error,
                    $"cook-on-resolve failed for {record.Path}: {string.Join("; ", result.Errors)}", "LogCook", "Editor");
                return false; // 未解決扱い(RegisterAssetPath を送らない。dedupe に汚染されない)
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
            absolutePath = outputPath;
            dependencies = result.RuntimeDependencies;
            return true;
        }

        /// <summary>
        /// 重い cook が必要か(= UI スレッドで解決してはいけないか)。メッシュ等のソース直読み型と、
        /// cook キャッシュが有効なものは false(TryResolve は索引引きだけで返る)。
        /// </summary>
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
