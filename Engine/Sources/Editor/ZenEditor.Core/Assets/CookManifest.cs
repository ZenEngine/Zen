using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text;
using System.Text.Json;
using System.Text.Json.Serialization;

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

        public static string HashFileHex(string path) => AssetHash.OfFileHex(path);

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
                "src:" + HashFileHex(sourcePath),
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
            if (!File.Exists(outputPath))
            {
                return false;
            }
            CookManifest? manifest = TryLoad(outputPath + Extension);
            return manifest != null && manifest.StaticKey == staticKey
                && manifest.DependenciesStillMatch(locator)
                && AssetFile.TryReadHeader(outputPath, out AssetFileHeader header)
                && AssetFile.BulkChunksResolvable(outputPath, header);
        }
    }

    /// <summary>
    /// ローカル派生キャッシュ(AssetSystemV2 §6・[Marcelis]): BuildKey → 成果物バイト列+マニフェスト。
    /// 決定性(原則 7)+ BuildKey により cooked は内容アドレス可能 — cook 前にキーで照会し、
    /// ヒットなら cook をスキップする(ブランチ切替/キャッシュ破棄後の再 cook が消える)。
    /// v2 ではローカルディスク 1 段のみ(共有 KV ストアは非目標 §9。キーが正しければ純増設可)。
    /// </summary>
    public static class DerivedDataCache
    {
        /// <summary>キャッシュルート(プロジェクトの Intermediate 配下)。</summary>
        public static string Root => Path.Combine(EditorPaths.IntermediateDir, "DerivedCache");

        private static string EntryPath(string buildKey) =>
            Path.Combine(Root, buildKey[..2], buildKey + ".bin");

        /// <summary>ヒットなら成果物を temp へ複製して atomic publish し、マニフェストも復元する。</summary>
        public static bool TryRestore(string buildKey, string outputPath, out CookManifest? manifest)
        {
            manifest = null;
            string entry = EntryPath(buildKey);
            string entryManifest = entry + CookManifest.Extension;
            if (!File.Exists(entry) || !File.Exists(entryManifest))
            {
                return false;
            }
            manifest = CookManifest.TryLoad(entryManifest);
            if (manifest == null)
            {
                return false;
            }
            string temp = AtomicAssetPublisher.MakeTempPath(outputPath);
            try
            {
                File.Copy(entry, temp, overwrite: true);
            }
            catch (IOException)
            {
                AtomicAssetPublisher.TryDelete(temp);
                return false;
            }
            if (!AtomicAssetPublisher.TryPublish(temp, outputPath, out _))
            {
                return false;
            }
            manifest.Save(outputPath + CookManifest.Extension);
            return true;
        }

        /// <summary>cook 成果物をキャッシュへ格納する(失敗しても cook 自体は成立=ベストエフォート)。</summary>
        public static void Store(string buildKey, string outputPath, CookManifest manifest)
        {
            try
            {
                string entry = EntryPath(buildKey);
                Directory.CreateDirectory(Path.GetDirectoryName(entry)!);
                string temp = entry + ".storing";
                File.Copy(outputPath, temp, overwrite: true);
                if (AtomicAssetPublisher.TryPublish(temp, entry, out _))
                {
                    manifest.Save(entry + CookManifest.Extension);
                }
            }
            catch (IOException)
            {
                // キャッシュはあくまで高速化(正しさは manifest+再 cook が担う)
            }
        }
    }
}
