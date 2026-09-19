using System;
using System.Collections.Concurrent;
using System.IO;
using System.Text.Json;
using ZenEditor.Core;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// .znasset の <see cref="AssetFileHeader.EditorMetadata"/> に JSON で埋める取り込み記録。
    /// 再インポート(ソース再読込)と、ソースの外部更新(VCS/エクスプローラ)検知に使う。
    /// インポータは拡張子で再解決するので識別子は持たない。ソースの内容スタンプ(size/mtime/hash)は
    /// 「このアセットはどの内容から作られたか」の<b>共有の真実</b>で、別マシンで取り込んだアセットを
    /// VCS 経由で受け取っても、そのソースが後から変わったかを判定できる(ローカル台帳は上書き用のキャッシュ)。
    /// 旧記録(Source だけ)は <see cref="HasStamp"/> が false。
    /// </summary>
    public sealed record AssetImportInfo
    {
        /// <summary>
        /// インポート元の可搬な参照(<see cref="SourceRef.Encode"/> 形式: プロジェクト相対 / <c>root://</c> / 絶対)。
        /// 旧記録は絶対パス。絶対パスが要るときは <see cref="TryResolveSource"/> で解決する。
        /// </summary>
        public string Source { get; init; } = string.Empty;

        public long SourceSize { get; init; }
        public DateTime SourceModifiedUtc { get; init; }

        /// <summary>ソース内容のハッシュ(<see cref="AssetHash.OfFileHex"/>)。空 = 旧記録(スタンプなし)。</summary>
        public string? SourceHash { get; init; }

        /// <summary>使用したインポート設定(<see cref="ImportOptionsJson"/>)。null = 設定なし/旧記録。</summary>
        public string? OptionsJson { get; init; }

        /// <summary>取り込んだ時刻。台帳の記録との新旧比較に使う(既定 = 不明 = 最古)。</summary>
        public DateTime ImportedAtUtc { get; init; }

        public bool HasStamp => !string.IsNullOrEmpty(SourceHash);

        /// <summary>
        /// 今のソース内容でスタンプした記録を作る。ハッシュはソースごとにキャッシュ(size/mtime 一致なら再計算しない)。
        /// 1 ソース→多アセット(シーン)で生成物ごとに呼んでも FBX を 1 回しか読まない。
        /// ソースが読めない(書き込み中/欠落)ときはスタンプなし(Source だけ)で返す。
        /// </summary>
        public static AssetImportInfo Stamp(string sourceAbsolutePath, object? options, ISourceRootRegistry? roots)
        {
            string? optionsJson = ImportOptionsJson.Serialize(options);
            string portable = roots?.MakePortable(sourceAbsolutePath) ?? sourceAbsolutePath;
            var info = new FileInfo(sourceAbsolutePath);
            if (!info.Exists)
            {
                return new AssetImportInfo { Source = portable, OptionsJson = optionsJson, ImportedAtUtc = DateTime.UtcNow };
            }
            string? hash = null;
            string key = PathHelper.Normalize(sourceAbsolutePath);
            if (HashCache.TryGetValue(key, out (long Size, DateTime Mtime, string Hash) cached)
                && cached.Size == info.Length && cached.Mtime == info.LastWriteTimeUtc)
            {
                hash = cached.Hash;
            }
            else
            {
                try
                {
                    hash = AssetHash.OfFileHex(sourceAbsolutePath);
                    HashCache[key] = (info.Length, info.LastWriteTimeUtc, hash);
                }
                catch (IOException) { }
                catch (UnauthorizedAccessException) { }
            }
            return new AssetImportInfo
            {
                Source = portable,
                SourceSize = info.Length,
                SourceModifiedUtc = info.LastWriteTimeUtc,
                SourceHash = hash,
                OptionsJson = optionsJson,
                ImportedAtUtc = DateTime.UtcNow,
            };
        }

        /// <summary><see cref="Stamp"/> して JSON 化(封筒へ刻む文字列)。</summary>
        public static string SerializeStamped(string sourceAbsolutePath, object? options, ISourceRootRegistry? roots) =>
            JsonSerializer.Serialize(Stamp(sourceAbsolutePath, options, roots));

        /// <summary><see cref="Source"/> を絶対パスへ(存在確認はしない)。ルート未設定等で解決できなければ false。</summary>
        public bool TryResolveSource(ISourceRootRegistry roots, out string absolutePath) =>
            roots.TryResolvePortable(Source, out absolutePath);

        /// <summary>封筒の EditorMetadata から復元。取り込み記録でない JSON/壊れた JSON/Source なしは null。</summary>
        public static AssetImportInfo? TryParse(string? editorMetadata)
        {
            if (string.IsNullOrEmpty(editorMetadata) || !editorMetadata.Contains("\"Source\"", StringComparison.Ordinal))
            {
                return null;
            }
            try
            {
                AssetImportInfo? info = JsonSerializer.Deserialize<AssetImportInfo>(editorMetadata);
                return string.IsNullOrEmpty(info?.Source) ? null : info;
            }
            catch (JsonException)
            {
                return null;
            }
        }

        /// <summary>
        /// 外部更新検知/再インポートの単位(台帳エントリ)へ写す。台帳に記録が無いソース(別マシン取り込み・
        /// 台帳導入前)でも、封筒の記録だけで同じ検知/再インポート経路に乗せるため。
        /// </summary>
        public ImportLedgerEntry ToLedgerEntry(string sourceAbsolutePath, string targetFolderVirtual, bool isScene, string primaryAssetVirtual) =>
            new()
            {
                Source = sourceAbsolutePath,
                TargetFolder = targetFolderVirtual,
                PrimaryAsset = isScene ? string.Empty : primaryAssetVirtual,
                IsScene = isScene,
                OptionsJson = OptionsJson,
                SourceSize = SourceSize,
                SourceModifiedUtc = SourceModifiedUtc,
                SourceHash = SourceHash ?? string.Empty,
                ImportedAtUtc = ImportedAtUtc,
            };

        private static readonly ConcurrentDictionary<string, (long Size, DateTime Mtime, string Hash)> HashCache =
            new(StringComparer.OrdinalIgnoreCase);
    }
}
