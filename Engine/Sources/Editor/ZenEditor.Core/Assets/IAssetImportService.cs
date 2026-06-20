using System;
using System.IO;
using System.Security.Cryptography;

namespace ZenEditor.Core.Assets
{
    /// <summary>インポート1回分の成果(結果 + リインポート用記録)。</summary>
    public sealed class AssetImportOutcome
    {
        public required AssetImportResult Result { get; init; }

        /// <summary>成功時の記録(リインポートの土台)。失敗時は null。</summary>
        public AssetImportRecord? Record { get; init; }

        public bool Success => Result.Success;

        public static AssetImportOutcome Fail(params string[] errors) =>
            new() { Result = AssetImportResult.Fail(errors) };
    }

    /// <summary>
    /// ヘッドレスなインポートの窓口。インポータ解決 → 実行 → リインポート記録の生成までを束ねる。
    /// UI/ダイアログを含まないので、コマンド・バッチ・スクリプトのいずれからも同じ経路で呼べる。
    /// </summary>
    public interface IAssetImportService
    {
        /// <summary>絶対パスのソースをインポートする。options 省略時はインポータ既定。</summary>
        AssetImportOutcome Import(string sourceAbsolutePath, object? options = null);

        /// <summary>記録から同条件で再インポートする(ソース再解決込み)。</summary>
        AssetImportOutcome Reimport(AssetImportRecord record);
    }

    public sealed class AssetImportService : IAssetImportService
    {
        private readonly IAssetTypeRegistry _types;
        private readonly ISourceRootRegistry _roots;
        private readonly IServiceProvider? _services;

        public AssetImportService(IAssetTypeRegistry types, ISourceRootRegistry roots, IServiceProvider? services = null)
        {
            _types = types;
            _roots = roots;
            _services = services;
        }

        public AssetImportOutcome Import(string sourceAbsolutePath, object? options = null)
        {
            if (!File.Exists(sourceAbsolutePath))
            {
                return AssetImportOutcome.Fail($"Source not found: {sourceAbsolutePath}");
            }
            if (!_types.TryResolveImporter(sourceAbsolutePath, out IAssetImporter importer))
            {
                return AssetImportOutcome.Fail($"No importer for: {Path.GetExtension(sourceAbsolutePath)}");
            }
            return Run(importer, sourceAbsolutePath, options ?? importer.CreateDefaultOptions());
        }

        public AssetImportOutcome Reimport(AssetImportRecord record)
        {
            if (!_roots.TryResolve(record.Source, out string abs))
            {
                // ルート未マップ or ファイル欠落。呼び出し側が再リンク UI を出す手掛かりにする。
                return AssetImportOutcome.Fail(
                    $"Cannot resolve source '{record.Source.FileName}' (root '{record.Source.RootId}'). Relink required.");
            }
            // 記録時のインポータを名前で同定(無ければ拡張子フォールバック)。
            IAssetImporter? importer = FindImporterByName(record.ImporterName);
            if (importer == null && !_types.TryResolveImporter(abs, out importer!))
            {
                return AssetImportOutcome.Fail($"Importer '{record.ImporterName}' not found.");
            }
            return Run(importer, abs, record.Options);
        }

        private AssetImportOutcome Run(IAssetImporter importer, string abs, object? options)
        {
            var ctx = new AssetImportContext
            {
                SourcePath = abs,
                OpenRead = () => new FileStream(abs, FileMode.Open, FileAccess.Read, FileShare.Read),
                Options = options,
                Services = _services,
            };

            AssetImportResult result;
            try
            {
                result = importer.Import(ctx);
            }
            catch (Exception ex)
            {
                return AssetImportOutcome.Fail($"Import threw: {ex.Message}");
            }

            if (!result.Success)
            {
                return new AssetImportOutcome { Result = result };
            }

            var info = new FileInfo(abs);
            var record = new AssetImportRecord
            {
                Source = _roots.Make(abs),
                SourceSize = info.Length,
                SourceHash = HashFile(abs),
                SourceModifiedUtc = info.LastWriteTimeUtc,
                ImporterName = importer.Name,
                ImporterVersion = importer.Version,
                Options = options,
                ImportedAtUtc = DateTime.UtcNow,
            };
            return new AssetImportOutcome { Result = result, Record = record };
        }

        private IAssetImporter? FindImporterByName(string name)
        {
            foreach (IAssetImporter imp in _types.Importers)
            {
                if (imp.Name == name)
                {
                    return imp;
                }
            }
            return null;
        }

        private static string HashFile(string path)
        {
            using var stream = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.Read);
            return Convert.ToHexString(SHA256.HashData(stream));
        }
    }
}
