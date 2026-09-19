using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.Core.Sync;

namespace ZenEditor.App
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
    /// </summary>
    internal sealed class AssetPathResolver : ISyncAssetPathResolver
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
        private sealed record CookedEntry(
            string OutputPath, IReadOnlyList<AssetId> Dependencies, string StaticKey,
            IReadOnlyList<CookManifest.CookDependencyEntry> SourceDeps);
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

        /// <summary>
        /// BuildKey の静的部(AssetSystemV2 §6)= cook の**前**に確定する入力すべて:
        /// コンテナ版数 / 型 SchemaVersion / builderId+CacheStamp / 正規化 cook 設定 / profile /
        /// ソース内容ハッシュ / <b>ランタイム product レイアウト版</b>(ProductSchemaStamp=schema.json 群の
        /// 合成ハッシュ。product フォーマット変更で全 cooked が自動 stale=「新ランタイム×旧 cooked」の
        /// version 不一致ロード失敗を構造的に防ぐ。全 cooker へ基盤側で一律適用)。
        /// 依存(cook 中に開かれたソース)はマニフェスト側で照合し、完全 BuildKey=
        /// <see cref="CookManifest.ComputeBuildKey"/>(静的部+依存ハッシュ列)が派生キャッシュのキーになる。
        /// 参照(Guid を焼くだけの mesh/material)はどちらにも含めない —— 参照先が変わっても cooked は正しいまま。
        /// </summary>
        private static string BuildStaticKey(
            IAssetCooker cooker, string sourcePath, object? options, uint sourceSchemaVersion)
        {
            var parts = new List<string>
            {
                "container:2", // ZNAS formatVersion(envelope が変わると全 cooked 無効)
                AssetCookDriver.EnvelopeVersion, // ドライバの封筒転写の版(変わると全 cooked 無効)
                "hashver:" + AssetHash.Version, // ハッシュアルゴ/表現の版(変わると全キャッシュ無効)
                "products:" + ProductSchemaStamp.Current, // product レイアウト版(変わると全 cooked 無効)
                "schema:" + sourceSchemaVersion,
                "builder:" + (cooker.GetType().FullName ?? cooker.GetType().Name),
                "stamp:" + cooker.CacheStamp,
                "opt:" + SerializeOptionsStable(options),
                "profile:" + CookProfile.Current,
                "src:" + CookManifest.HashFileHex(sourcePath),
            };
            return string.Join('-', parts);
        }

        /// <summary>
        /// cook 設定の決定的文字列化(型名 + public プロパティを名前順・InvariantCulture)。
        /// null は "null"。入れ子の複雑な設定型を作るときは ToString を安定実装すること。
        /// </summary>
        private static string SerializeOptionsStable(object? options)
        {
            if (options == null)
            {
                return "null";
            }
            Type type = options.GetType();
            var parts = new List<string> { type.FullName ?? type.Name };
            foreach (var property in type.GetProperties()
                         .Where(p => p.CanRead && p.GetIndexParameters().Length == 0)
                         .OrderBy(p => p.Name, StringComparer.Ordinal))
            {
                object? value = property.GetValue(options);
                parts.Add(property.Name + "=" + Convert.ToString(
                    value, System.Globalization.CultureInfo.InvariantCulture));
            }
            return string.Join(';', parts);
        }

        public AssetPathResolver(IAssetRegistry registry, IContentMount mount, IAssetTypeRegistry types, ILogService log)
        {
            _registry = registry;
            _mount = mount;
            _types = types;
            _log = log;
        }

        public bool TryResolve(AssetId id, out string absolutePath, out IReadOnlyList<AssetId> dependencies)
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
                return true;
            }

            // cook-on-resolve: 静的部(ソース/設定/実装)+ 記録済み依存の内容が不変ならキャッシュした
            // cooked を返す。依存の鮮度はマニフェスト記録(実際に開かれたソース)のハッシュ照合。
            uint sourceSchemaVersion = AssetFile.TryReadHeader(sourcePath, out AssetFileHeader sourceHeader)
                ? sourceHeader.SchemaVersion : 0u;
            object? options = descriptor!.Cooker!.CreateDefaultOptions();
            string staticKey = BuildStaticKey(descriptor.Cooker, sourcePath, options, sourceSchemaVersion);
            if (TryGetFreshMemoryEntry(id, staticKey, out CookedEntry? fresh))
            {
                absolutePath = fresh!.OutputPath;
                dependencies = fresh.Dependencies;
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
                // 同一 id の cook はここで直列化(異なる id は並列のまま)。
                lock (GetCookLock(id))
                {
                    return CookAndPublishLocked(id, record, sourcePath, descriptor, options, staticKey,
                        out absolutePath, out dependencies);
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
            return entry != null && entry.StaticKey == staticKey
                && File.Exists(entry.OutputPath) && DepsStillMatch(entry.SourceDeps);
        }

        /// <summary>記録済み依存の内容が現在も一致するか(変化/消失 = 再 cook)。</summary>
        private static bool DepsStillMatch(IReadOnlyList<CookManifest.CookDependencyEntry> deps)
        {
            foreach (CookManifest.CookDependencyEntry dep in deps)
            {
                try
                {
                    if (!string.Equals(CookManifest.HashFileHex(dep.Path), dep.Hash, StringComparison.OrdinalIgnoreCase))
                    {
                        return false;
                    }
                }
                catch (IOException)
                {
                    return false;
                }
            }
            return true;
        }

        /// <summary>
        /// cook 本体(per-id ロック内)。鮮度確認(マニフェスト)→ 派生キャッシュ照会 →
        /// temp へ焼き → 検証 → atomic publish → マニフェスト保存+派生キャッシュ格納。
        /// </summary>
        private bool CookAndPublishLocked(
            AssetId id, AssetRecord record, string sourcePath, AssetTypeDescriptor descriptor,
            object? options, string staticKey,
            out string absolutePath, out IReadOnlyList<AssetId> dependencies)
        {
            absolutePath = string.Empty;
            dependencies = Array.Empty<AssetId>();

            // ロック取得待ちの間に他スレッドが焼き終えた場合の再チェック。
            if (TryGetFreshMemoryEntry(id, staticKey, out CookedEntry? fresh))
            {
                absolutePath = fresh!.OutputPath;
                dependencies = fresh.Dependencies;
                return true;
            }

            string outDir = Path.Combine(EditorPaths.IntermediateDir, "Cooked");
            Directory.CreateDirectory(outDir);
            string outputPath = Path.GetFullPath(Path.Combine(outDir, id.ToString() + ".znasset"));
            string manifestPath = outputPath + CookManifest.Extension;

            // ディスク鮮度: マニフェストの staticKey+依存ハッシュが一致すれば再 cook しない
            // (エディタ再起動を跨いで有効。BC7/Slang の初回 cook は数十秒規模)。
            CookManifest? manifest = CookManifest.TryLoad(manifestPath);
            if (manifest != null && manifest.StaticKey == staticKey && File.Exists(outputPath)
                && manifest.DependenciesStillMatch()
                && AssetFile.TryReadHeader(outputPath, out AssetFileHeader cookedHeader)
                && AssetFile.BulkChunksResolvable(outputPath, cookedHeader)) // cas/ 欠落は stale(再 cook が復元)
            {
                return Adopt(outputPath, cookedHeader, manifest, out absolutePath, out dependencies);
            }

            // 派生キャッシュ照会(AssetSystemV2 §6): 完全 BuildKey = 静的部+依存の現在ハッシュ。
            // 依存集合は前回マニフェストの記録を候補にする(無ければ「依存なし」を候補=texture 等はこれで当たる)。
            // 集合が変わっていればキーが未知になり自然に外れる(誤ヒットしない)。
            string candidateKey = ComputeCandidateBuildKey(staticKey, manifest);
            if (DerivedDataCache.TryRestore(candidateKey, outputPath, out CookManifest? restored)
                && restored != null
                && AssetFile.TryReadHeader(outputPath, out AssetFileHeader restoredHeader)
                && restoredHeader.AssetId == id
                && AssetFile.BulkChunksResolvable(outputPath, restoredHeader)) // 復元 product の CAS 参照も検証
            {
                _log.Log(LogLevel.Info,
                    $"Derived cache hit for {record.Path} (cook skipped)", "LogCook", "Editor");
                return Adopt(outputPath, restoredHeader, restored, out absolutePath, out dependencies);
            }

            // cooker には temp へ書かせる(最終パスへの直書き禁止 = 半端な cooked をランタイムが
            // 読む窓を作らない)。成功+検証後に atomic rename で公開し、失敗時は旧成果物が残る。
            string tempPath = AtomicAssetPublisher.MakeTempPath(outputPath);
            var context = new AssetCookContext
            {
                AssetFilePath = sourcePath,
                OutputPath = tempPath,
                Options = options,
                // 依存の自動記録: cooker が OpenDependencySource(id) した瞬間に SourceDependency になる。
                DependencyPathResolver = depId =>
                    _registry.TryGetAsset(depId, out AssetRecord depRecord)
                    && _mount.TryResolve(depRecord.Path, out string depReal) && !string.IsNullOrEmpty(depReal)
                        ? Path.GetFullPath(depReal) : null,
            };
            // cook の進捗/警告は外部ツールの stdout/stderr を Output Log へ流す(Source="Cook")。
            _log.Log(LogLevel.Info, $"Cooking {record.Path}...", "LogCook", "Editor");
            AssetCookResult result = AssetCookDriver.Cook(
                descriptor.Cooker!, context, line => _log.Log(LogLevel.Info, line, "LogCook", "Editor"));
            if (!result.Success)
            {
                AtomicAssetPublisher.TryDelete(tempPath);
                _log.Log(LogLevel.Error,
                    $"cook-on-resolve failed for {record.Path}: {string.Join("; ", result.Errors)}", "LogCook", "Editor");
                return false; // 未解決扱い(RegisterAssetPath を送らない。dedupe に汚染されない)
            }

            // 公開前検証: cooked の envelope が読めて identity が一致すること(壊れた出力を公開しない)。
            if (!AssetFile.TryReadHeader(tempPath, out AssetFileHeader publishedHeader)
                || publishedHeader.AssetId != id)
            {
                AtomicAssetPublisher.TryDelete(tempPath);
                _log.Log(LogLevel.Error,
                    $"cook-on-resolve produced invalid output for {record.Path} (unreadable header or id mismatch)",
                    "LogCook", "Editor");
                return false;
            }

            if (!AtomicAssetPublisher.TryPublish(tempPath, outputPath, out string? publishError))
            {
                _log.Log(LogLevel.Error,
                    $"cook-on-resolve publish failed for {record.Path}: {publishError}", "LogCook", "Editor");
                return false;
            }

            // マニフェスト保存(鮮度の真実)+ 派生キャッシュ格納(BuildKey → 成果物。ベストエフォート)。
            var published = CookManifest.Create(
                staticKey, context.SourceDependencies,
                CookManifest.HashFileHex(outputPath), result.Warnings);
            try { published.Save(manifestPath); } catch (IOException) { }
            DerivedDataCache.Store(
                CookManifest.ComputeBuildKey(staticKey, published.Dependencies), outputPath, published);

            lock (_gate)
            {
                _cooked[id] = new CookedEntry(outputPath, result.Dependencies, staticKey, published.Dependencies);
            }
            absolutePath = outputPath;
            dependencies = result.Dependencies;
            return true;
        }

        /// <summary>ディスク上の cooked+マニフェストを採用する(メモリキャッシュ登録+依存 id 復元)。</summary>
        private bool Adopt(string outputPath, AssetFileHeader header, CookManifest manifest,
            out string absolutePath, out IReadOnlyList<AssetId> dependencies)
        {
            // SceneSync 用の依存 id リストは cooked コンテナの ImportMap 宣言から復元する。
            var deps = (IReadOnlyList<AssetId>)header.Imports.Select(i => i.Id).ToArray();
            lock (_gate)
            {
                _cooked[header.AssetId] = new CookedEntry(outputPath, deps, manifest.StaticKey, manifest.Dependencies);
            }
            absolutePath = outputPath;
            dependencies = deps;
            return true;
        }

        /// <summary>派生キャッシュ照会用の候補 BuildKey(前回マニフェストの依存集合 × 現在の内容ハッシュ)。</summary>
        private static string ComputeCandidateBuildKey(string staticKey, CookManifest? previous)
        {
            var current = new List<CookManifest.CookDependencyEntry>();
            if (previous != null)
            {
                foreach (CookManifest.CookDependencyEntry dep in previous.Dependencies)
                {
                    try
                    {
                        current.Add(new CookManifest.CookDependencyEntry
                        {
                            Path = dep.Path,
                            Hash = CookManifest.HashFileHex(dep.Path),
                        });
                    }
                    catch (IOException)
                    {
                        // 消えた依存 = その組合せのビルドは存在しない → キーには「読めない」印を混ぜて外す
                        current.Add(new CookManifest.CookDependencyEntry { Path = dep.Path, Hash = "missing" });
                    }
                }
            }
            return CookManifest.ComputeBuildKey(staticKey, current);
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
