using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Text;
using System.Text.Json;
using System.Text.Json.Serialization;
using ZenEditor.Core.Diagnostics;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// cook マニフェスト(AssetSystemV2 §6 実行規律 3)。cooked の隣に `.cookmanifest` として保存する。
    /// - <b>staticKey</b>: cook 前に確定する入力(コンテナ版数/SchemaVersion/builder+stamp/設定/profile/ソース hash)
    /// - <b>dependencies</b>: cook 中に**実際に開かれた/開こうとした**ソース依存(自動記録。BakedSources の手動申告は廃止)。
    ///   種類(パス/Asset)× 状態(Present/Missing)。鍵は機械横断(<see cref="CookDependencyLocator"/>)。
    /// - <b>productHash</b>: 成果物の内容ハッシュ(派生キャッシュのキー逆引き・索引(N6)の入力)
    /// 鮮度 = staticKey 一致 ∧ 依存の現在の状態+ハッシュが記録と一致(観測できない依存 = Unknown = 不一致)。
    /// 形式版を上げると旧マニフェストは読めない = stale 扱い(旧形式が Present で通ることはない)。
    /// </summary>
    public sealed class CookManifest
    {
        public const string Extension = ".cookmanifest";
        private const int FormatVersion = 2; // v2: 依存に Kind/Key/State(不在の記録+仮想パス鍵)

        public int Version { get; set; } = FormatVersion;
        public string StaticKey { get; set; } = string.Empty;
        public List<CookDependencyEntry> Dependencies { get; set; } = new();
        public string ProductHash { get; set; } = string.Empty;
        public List<string> Warnings { get; set; } = new();

        public sealed class CookDependencyEntry
        {
            [JsonConverter(typeof(JsonStringEnumConverter))]
            public CookDependencyKind Kind { get; set; }

            /// <summary>機械横断の鍵(パス依存 = 仮想パス、Asset 依存 = AssetId 文字列)。</summary>
            public string Key { get; set; } = string.Empty;

            [JsonConverter(typeof(JsonStringEnumConverter))]
            public CookDependencyState State { get; set; }

            /// <summary>Present のときの内容ハッシュ。Missing は空。</summary>
            public string Hash { get; set; } = string.Empty;

            /// <summary>cook 時に解決した絶対パス(診断用。鍵にも照合にも使わない)。</summary>
            public string Path { get; set; } = string.Empty;
        }

        public static CookManifest Create(
            string staticKey, IEnumerable<CookSourceDependency> dependencies,
            string productHash, IEnumerable<string> warnings) => new()
        {
            StaticKey = staticKey,
            Dependencies = dependencies
                .Select(d => new CookDependencyEntry
                {
                    Kind = d.Kind, Key = d.Key, State = d.State, Hash = d.Hash, Path = d.Path,
                })
                .OrderBy(d => d.Kind).ThenBy(d => d.Key, StringComparer.OrdinalIgnoreCase)
                .ToList(),
            ProductHash = productHash,
            Warnings = warnings.ToList(),
        };

        public static CookManifest? TryLoad(string manifestPath)
        {
            try
            {
                if (!File.Exists(manifestPath))
                {
                    return null;
                }
                var manifest = JsonSerializer.Deserialize<CookManifest>(File.ReadAllText(manifestPath));
                return manifest is { Version: FormatVersion } ? manifest : null;
            }
            catch (Exception e) when (e is IOException or JsonException)
            {
                return null; // 壊れたマニフェスト = 鮮度不明 → 再 cook(安全側)
            }
        }

        public void Save(string manifestPath)
        {
            File.WriteAllText(manifestPath, JsonSerializer.Serialize(this,
                new JsonSerializerOptions { WriteIndented = true }));
        }

        /// <summary>temp へ書いてから atomic rename(途中終了で半端な記録が残らない)。</summary>
        public void SaveAtomic(string manifestPath)
        {
            string temp = manifestPath + "." + Guid.NewGuid().ToString("N") + ".tmp";
            try
            {
                Save(temp);
                File.Move(temp, manifestPath, overwrite: true);
            }
            finally
            {
                AtomicAssetPublisher.TryDelete(temp);
            }
        }

        /// <summary>記録した依存が現在も同じ状態・内容か(1 つでも変化/消失/出現/観測不能で false=再 cook)。</summary>
        public bool DependenciesStillMatch(CookDependencyLocator locator) => DependenciesStillMatch(Dependencies, locator);

        /// <summary>
        /// 記録済み依存列の照合(エディタの cook-on-resolve と CLI の closure が**この 1 本**を使う。
        /// 複製を作らない = 片方だけ三状態化されて判定がずれる事故を防ぐ)。
        /// Present→変化/消失、Missing→出現、いずれの依存も観測できない(Unknown)なら false。
        /// </summary>
        public static bool DependenciesStillMatch(IEnumerable<CookDependencyEntry> dependencies, CookDependencyLocator locator)
        {
            foreach (CookDependencyEntry dependency in dependencies)
            {
                CookDependencyObservation observed = ObserveCurrent(dependency, locator, out string hash);
                bool same = observed switch
                {
                    CookDependencyObservation.Present => dependency.State == CookDependencyState.Present
                        && string.Equals(hash, dependency.Hash, StringComparison.OrdinalIgnoreCase),
                    CookDependencyObservation.Missing => dependency.State == CookDependencyState.Missing,
                    _ => false, // Unknown = 観測失敗 = 再利用不可(Missing ではない)
                };
                if (!same)
                {
                    return false;
                }
            }
            return true;
        }

        /// <summary>
        /// 前回記録した依存集合を現在の状態で観測し直し、派生キャッシュ照会用の候補 BuildKey を作る。
        /// 1 つでも観測できない(Unknown)なら候補は作れない(false)。集合が変わっていればキーが未知になり
        /// 自然に外れる(誤ヒットしない)。
        /// </summary>
        public static bool TryComputeCurrentBuildKey(
            string staticKey, IEnumerable<CookDependencyEntry> previous, CookDependencyLocator locator, out string buildKey)
        {
            buildKey = string.Empty;
            var current = new List<CookDependencyEntry>();
            foreach (CookDependencyEntry dependency in previous)
            {
                CookDependencyObservation observed = ObserveCurrent(dependency, locator, out string hash);
                if (observed == CookDependencyObservation.Unknown)
                {
                    return false;
                }
                current.Add(new CookDependencyEntry
                {
                    Kind = dependency.Kind,
                    Key = dependency.Key,
                    State = observed == CookDependencyObservation.Present
                        ? CookDependencyState.Present : CookDependencyState.Missing,
                    Hash = hash,
                    Path = dependency.Path,
                });
            }
            buildKey = ComputeBuildKey(staticKey, current);
            return true;
        }

        private static CookDependencyObservation ObserveCurrent(
            CookDependencyEntry dependency, CookDependencyLocator locator, out string hash)
        {
            string? absolute = dependency.Kind == CookDependencyKind.Asset
                ? (AssetId.TryParse(dependency.Key, out AssetId id) ? locator.ResolveAsset(id) : null)
                : locator.ToAbsolutePath(dependency.Key);
            if (absolute == null && dependency.Kind == CookDependencyKind.Path)
            {
                // 鍵をこの機械で解決できない(ルート未構成)= 観測失敗。不在と断定しない。
                hash = string.Empty;
                return CookDependencyObservation.Unknown;
            }
            return CookDependencyLocator.Observe(absolute, out hash);
        }

        /// <summary>
        /// 完全 BuildKey = Hash(staticKey + 依存の 種類/鍵/状態/ハッシュ 列)。派生キャッシュ(BuildKey→ContentHash)のキー。
        /// 依存が 1 つでも違えば別ビルド(決定性が前提=同キー同バイト列)。鍵は機械横断の仮想パス
        /// (絶対パスを混ぜない = 別ドライブ/別マシンで同じ鍵)。区切りは US(0x1F)+LF で一意に符号化する。
        /// </summary>
        public static string ComputeBuildKey(string staticKey, IEnumerable<CookDependencyEntry> dependencies)
        {
            const char unit = '\u001F';
            var builder = new StringBuilder(staticKey);
            foreach (CookDependencyEntry dependency in dependencies
                .OrderBy(d => d.Kind).ThenBy(d => d.Key, StringComparer.OrdinalIgnoreCase))
            {
                builder.Append('\n')
                    .Append(dependency.Kind == CookDependencyKind.Asset ? "asset" : "path").Append(unit)
                    .Append(dependency.Key.ToLowerInvariant()).Append(unit)
                    .Append(dependency.State == CookDependencyState.Missing ? "missing" : "present").Append(unit)
                    .Append(dependency.Hash.ToUpperInvariant());
            }
            return AssetHash.OfStringHex(builder.ToString());
        }

        /// <summary>ファイル内容ハッシュ。<paramref name="purpose"/> は計測カウンタの用途 tag(src / dep / product / ddc / other)。</summary>
        public static string HashFileHex(string path, string purpose = "other") => AssetHash.OfFileHex(path, purpose);

        /// <summary>
        /// BuildKey の静的部(AssetSystemV2 §6)= cook の**前**に確定する入力すべて:
        /// コンテナ版数 / 型 SchemaVersion / builderId+CacheStamp / 正規化 cook 設定 / profile /
        /// ソース内容ハッシュ / <b>ランタイム product レイアウト版</b>(ProductSchemaStamp=schema.json 群の
        /// 合成ハッシュ。product フォーマット変更で全 cooked が自動 stale=「新ランタイム×旧 cooked」の
        /// version 不一致ロード失敗を構造的に防ぐ。全 cooker へ基盤側で一律適用)。
        /// 依存(cook 中に開かれたソース)はマニフェスト側で照合し、完全 BuildKey=
        /// <see cref="ComputeBuildKey"/>(静的部+依存ハッシュ列)が派生キャッシュのキーになる。
        /// 参照(Guid を焼くだけの mesh/material)はどちらにも含めない —— 参照先が変わっても cooked は正しいまま。
        /// **エディタの cook-on-resolve と CLI の cook が同じ関数を使う**(出力先も同じ Intermediate/Cooked なので、
        /// キーが割れると互いの成果物を stale と見なして焼き直し合う)。
        /// </summary>
        public static string BuildStaticKey(
            IAssetCooker cooker, string sourcePath, object? options, uint sourceSchemaVersion)
        {
            using Activity? activity = EditorTelemetry.Cook.StartActivity(EditorTelemetry.Spans.CookStaticKey);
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
                // ソースの識別値(封筒の値 + 埋め込みの SourceContentHash。記録済みなら封筒を読むだけ)。AssetSystemV2.md §6。
                "src2:" + SourceIdentity.OfFile(sourcePath, "src"),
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

        /// <summary>
        /// ディスク上の cooked が現在の入力に対して新鮮か: マニフェストの staticKey 一致 ∧ 記録済み依存の
        /// 内容一致 ∧ 封筒が読める ∧ bulk(cas/)が解決できる。**ファイル時刻は見ない**(コピー/チェックアウトで
        /// 揃うと旧形式の cooked が「最新」に化ける)。マニフェスト無し = 鮮度不明 = stale(安全側)。
        /// </summary>
        public static bool IsProductFresh(string outputPath, string staticKey, CookDependencyLocator locator)
        {
            CookManifest? manifest = TryLoad(outputPath + Extension);
            return manifest != null && IsProductFresh(outputPath, staticKey, locator, manifest);
        }

        /// <summary>
        /// 読み込み済みの記録で鮮度判定する。**記録の ProductHash とディスクの product の一致**まで見る =
        /// 記録と product が別世代(CLI が上書き・記録保存前に停止・破損)なら stale。
        /// </summary>
        public static bool IsProductFresh(string outputPath, string staticKey, CookDependencyLocator locator, CookManifest manifest)
        {
            using Activity? activity = EditorTelemetry.Cook.StartActivity(EditorTelemetry.Spans.CookFreshCheck);
            if (!File.Exists(outputPath) || manifest.StaticKey != staticKey || !manifest.DependenciesStillMatch(locator))
            {
                return false;
            }
            return ProductMatchesRecord(outputPath, manifest)
                && AssetFile.TryReadHeader(outputPath, out AssetFileHeader header)
                && AssetFile.BulkChunksResolvable(outputPath, header);
        }

        /// <summary>ディスクの product が記録(ProductHash)と同じ世代か。読めない/ハッシュ不一致は false。</summary>
        public static bool ProductMatchesRecord(string outputPath, CookManifest manifest)
        {
            if (string.IsNullOrEmpty(manifest.ProductHash))
            {
                return false;
            }
            try
            {
                return string.Equals(HashFileHex(outputPath, "product"), manifest.ProductHash, StringComparison.OrdinalIgnoreCase);
            }
            catch (Exception e) when (e is IOException or UnauthorizedAccessException)
            {
                return false;
            }
        }
    }

    /// <summary>
    /// ローカル派生キャッシュ(AssetSystemV2 §6): **記録(BuildKey → .cookmanifest)と実体(ProductHash → CAS blob)の 2 層**。
    /// 記録は <c>Intermediate/DerivedCache/&lt;xx&gt;/&lt;BuildKey&gt;.cookmanifest</c>、実体は product と同じディレクトリの
    /// <c>cas/&lt;ProductHash&gt;.bin</c>(bulk チャンクと同じストア = 実体置き場は 1 つ)。同じ product を生む複数の BuildKey は
    /// 実体を共有する(記録だけ増える)。
    ///
    /// 復元は**検証してから公開**: 実体を temp へ取り出し、ハッシュ・封筒・identity・bulk を確認した後に atomic rename。
    /// 壊れた実体は削除して「無いもの」として扱う(次の cook が再保存する)。壊れた項目が旧成果物を壊すことはない。
    /// 共有段(ICacheStore)はこの 2 面(記録/実体)をそのままリモートに写す形で後付けする。
    /// </summary>
    public static class DerivedDataCache
    {
        /// <summary>記録のルート(cook キャッシュ置き場 <see cref="EditorPaths.CookCacheDir"/> 配下)。</summary>
        public static string Root => Path.Combine(EditorPaths.CookCacheDir, "DerivedCache");

        private static string RecordPath(string buildKey) =>
            Path.Combine(Root, buildKey[..2], buildKey + CookManifest.Extension);

        /// <summary>
        /// 記録がヒットし、実体が検証を通れば <paramref name="outputPath"/> へ atomic publish して記録も置く。
        /// 検証(内容ハッシュ・封筒・<paramref name="expectedId"/>・bulk 解決)に落ちた実体は捨てる。
        /// </summary>
        public static bool TryRestore(string buildKey, string outputPath, AssetId expectedId, CookDependencyLocator locator,
            out CookManifest? manifest)
        {
            manifest = CookManifest.TryLoad(RecordPath(buildKey));
            if (manifest == null || string.IsNullOrEmpty(manifest.ProductHash))
            {
                manifest = null;
                return false;
            }
            string blob = AssetCas.ResolvePathByHex(outputPath, manifest.ProductHash);
            if (!File.Exists(blob))
            {
                manifest = null;
                return false;
            }
            string temp = AtomicAssetPublisher.MakeTempPath(outputPath);
            try
            {
                File.Copy(blob, temp, overwrite: true);
                if (!string.Equals(CookManifest.HashFileHex(temp, "ddc"), manifest.ProductHash, StringComparison.OrdinalIgnoreCase))
                {
                    AtomicAssetPublisher.TryDelete(temp);
                    AtomicAssetPublisher.TryDelete(blob); // 名前と内容が食い違う実体 = 破損。捨てて再 cook に再保存させる
                    manifest = null;
                    return false;
                }
                if (!AssetFile.TryReadHeader(temp, out AssetFileHeader header) || header.AssetId != expectedId
                    || !AssetFile.BulkChunksResolvable(temp, header))
                {
                    AtomicAssetPublisher.TryDelete(temp);
                    manifest = null;
                    return false;
                }
            }
            catch (Exception e) when (e is IOException or UnauthorizedAccessException)
            {
                AtomicAssetPublisher.TryDelete(temp);
                manifest = null;
                return false;
            }
            if (!AtomicAssetPublisher.TryPublish(temp, outputPath, out _))
            {
                manifest = null;
                return false;
            }
            try
            {
                manifest.SaveAtomic(outputPath + CookManifest.Extension);
            }
            catch (IOException)
            {
                // 記録が置けなくても product は正しい。次回は ProductHash 不一致→復元し直しになるだけ。
            }
            _ = locator; // 依存の照合は候補 BuildKey の計算側で済んでいる(鍵に現在の状態が入っている)
            return true;
        }

        /// <summary>実体(product バイト列)を CAS へ、記録を BuildKey で置く(失敗しても cook 自体は成立=ベストエフォート)。</summary>
        public static void Store(string buildKey, string outputPath, CookManifest manifest)
        {
            try
            {
                string assetDirectory = Path.GetDirectoryName(Path.GetFullPath(outputPath))!;
                string storedHex = AssetCas.StoreFile(assetDirectory, outputPath);
                if (!string.Equals(storedHex, manifest.ProductHash, StringComparison.OrdinalIgnoreCase))
                {
                    return; // 公開後に product が差し替わった(別の書き手)。この記録は真実ではないので置かない。
                }
                string record = RecordPath(buildKey);
                Directory.CreateDirectory(Path.GetDirectoryName(record)!);
                manifest.SaveAtomic(record);
            }
            catch (Exception e) when (e is IOException or UnauthorizedAccessException)
            {
                // キャッシュはあくまで高速化(正しさは記録+再 cook が担う)
            }
        }
    }
}
