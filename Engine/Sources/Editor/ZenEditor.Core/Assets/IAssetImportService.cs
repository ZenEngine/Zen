using System;
using System.Diagnostics;
using System.IO;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;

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
        /// <summary>絶対パスのソースをインポートする(in-memory の IAsset を返す。ファイルは書かない)。</summary>
        AssetImportOutcome Import(string sourceAbsolutePath, object? options = null);

        /// <summary>記録から同条件で再インポートする(ソース再解決込み)。</summary>
        AssetImportOutcome Reimport(AssetImportRecord record);

        /// <summary>
        /// ソースをインポートし、生成アセットを .znasset として対象フォルダ(仮想)へ書き出して登録する。
        /// 成功時は新アセットの仮想パス、失敗時 null。シリアライズ(ヘッダ組み立て)はここに集約。
        /// </summary>
        string? ImportInto(string targetFolderVirtual, string sourceAbsolutePath);

        /// <summary>
        /// 既存 .znasset(実パス)を、埋め込んだソースから再インポートして<b>同一 AssetId のまま</b>その場で焼き直す。
        /// </summary>
        bool ReimportInPlace(string assetRealPath);
    }

    public sealed class AssetImportService : IAssetImportService
    {
        private readonly IAssetImporterRegistry _importers;
        private readonly ISourceRootRegistry _roots;
        private readonly IAssetRegistry _registry;

        public AssetImportService(
            IAssetImporterRegistry importers,
            ISourceRootRegistry roots,
            IAssetRegistry registry)
        {
            _importers = importers;
            _roots = roots;
            _registry = registry;
        }

        public AssetImportOutcome Import(string sourceAbsolutePath, object? options = null)
        {
            if (!File.Exists(sourceAbsolutePath))
            {
                return AssetImportOutcome.Fail($"Source not found: {sourceAbsolutePath}");
            }
            if (_importers.FindImporter(sourceAbsolutePath) is not { } importer)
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
            // インポータは拡張子で再解決する(同一拡張子=同一インポータ前提)。
            if (_importers.FindImporter(abs) is not { } importer)
            {
                return AssetImportOutcome.Fail($"No importer for: {Path.GetExtension(abs)}");
            }
            return Run(importer, abs, record.Options);
        }

        public string? ImportInto(string targetFolderVirtual, string sourceAbsolutePath)
        {
            AssetImportOutcome outcome = Import(sourceAbsolutePath);
            if (!outcome.Success || outcome.Result.Assets.Count == 0)
            {
                return null;
            }

            byte[] bytes = SerializeImported(outcome.Result.Assets[0], sourceAbsolutePath);
            string fileName = Path.GetFileNameWithoutExtension(sourceAbsolutePath) + AssetFile.Extension;
            return _registry.TryWriteAsset(targetFolderVirtual, fileName, bytes, out string newVirtual) ? newVirtual : null;
        }

        public bool ReimportInPlace(string assetRealPath)
        {
            if (!AssetFile.TryReadHeader(assetRealPath, out AssetFileHeader header)
                || string.IsNullOrEmpty(header.EditorMetadata))
            {
                return false;
            }
            if (DeserializeImportInfo(header.EditorMetadata) is not { } info
                || string.IsNullOrEmpty(info.Source) || !File.Exists(info.Source))
            {
                return false; // ソース欠落(relink 要)
            }

            AssetImportOutcome outcome = Import(info.Source);
            if (!outcome.Success || outcome.Result.Assets.Count == 0)
            {
                return false;
            }

            IAsset asset = outcome.Result.Assets[0];
            // identity(AssetId)と import 情報を保ったまま、その場の .znasset を再生成。
            var rewritten = new AssetFileHeader
            {
                AssetId = header.AssetId,
                AssetTypeId = AssetTypeKey.Of(asset.GetType()),
                SchemaVersion = (uint)asset.Version,
                EditorMetadata = header.EditorMetadata,
            };
            try
            {
                AssetFile.Save(assetRealPath, rewritten, ReadOnlySpan<byte>.Empty);
            }
            catch (IOException)
            {
                return false;
            }
            return true;
        }

        // 生成アセット → .znasset バイト列(ヘッダ組み立て:AssetId 採番 / 型 / 版 / 再インポート用ソース)。
        private static byte[] SerializeImported(IAsset asset, string sourcePath)
        {
            var header = new AssetFileHeader
            {
                AssetId = AssetId.New(),
                AssetTypeId = AssetTypeKey.Of(asset.GetType()),
                SchemaVersion = (uint)asset.Version,
                EditorMetadata = JsonSerializer.Serialize(new AssetImportInfo { Source = sourcePath }),
            };
            if (asset is TextureAsset { SourceData: { } sourceData })
            {
                return AssetFile.ToBytesWithInlineBulk(header, sourceData.LoadEncodedImage());
            }

            return AssetFile.ToBytes(header, ReadOnlySpan<byte>.Empty);
        }

        private static AssetImportInfo? DeserializeImportInfo(string json)
        {
            try
            {
                return JsonSerializer.Deserialize<AssetImportInfo>(json);
            }
            catch (JsonException)
            {
                return null;
            }
        }

        private AssetImportOutcome Run(IAssetImporter importer, string abs, object? options)
        {
            var ctx = new AssetImportContext
            {
                SourcePath = abs, // path-first。マネージドインポータは SourcePath を自分で開く。
                Options = options,
            };

            AssetImportResult result = RunJob(importer.CreateJob(ctx));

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
                Options = options,
                ImportedAtUtc = DateTime.UtcNow,
            };
            return new AssetImportOutcome { Result = result, Record = record };
        }

        private static string HashFile(string path)
        {
            using var stream = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.Read);
            return Convert.ToHexString(SHA256.HashData(stream));
        }

        // ===== import job 実行(in-process / 外部 exe)。import の実装詳細なので private に閉じる。 =====

        private static AssetImportResult RunJob(AssetImportJob job) =>
            job switch
            {
                InProcessAssetImportJob inProcess => RunInProcess(inProcess),
                ExternalAssetImportJob external => RunExternal(external),
                _ => AssetImportResult.Fail($"Unsupported import job: {job.GetType().Name}"),
            };

        private static AssetImportResult RunInProcess(InProcessAssetImportJob job)
        {
            try
            {
                return job.Execute(job.Context);
            }
            catch (Exception ex)
            {
                return AssetImportResult.Fail($"Import threw: {ex.Message}");
            }
        }

        private static AssetImportResult RunExternal(ExternalAssetImportJob job)
        {
            if (!File.Exists(job.ExecutablePath))
            {
                return AssetImportResult.Fail($"Importer executable not found: {job.ExecutablePath}");
            }

            try
            {
                using var process = new Process
                {
                    StartInfo = new ProcessStartInfo
                    {
                        FileName = job.ExecutablePath,
                        WorkingDirectory = job.WorkingDirectory,
                        RedirectStandardError = true,
                        RedirectStandardOutput = true,
                        UseShellExecute = false,
                    },
                };
                foreach (string argument in job.Arguments)
                {
                    process.StartInfo.ArgumentList.Add(argument);
                }

                // stdout/stderr を exit 前から非同期で排出する(パイプ枯渇デッドロックを防ぐ)。
                var stderr = new StringBuilder();
                process.OutputDataReceived += (_, _) => { }; // stdout は捨てるが、読まないと詰まるので drain する
                process.ErrorDataReceived += (_, e) => { if (e.Data != null) { stderr.AppendLine(e.Data); } };

                process.Start();
                process.BeginOutputReadLine();
                process.BeginErrorReadLine();

                TimeSpan timeout = job.Timeout ?? TimeSpan.FromMinutes(5);
                if (!process.WaitForExit((int)timeout.TotalMilliseconds))
                {
                    try { process.Kill(entireProcessTree: true); } catch { }
                    return AssetImportResult.Fail($"Importer timed out: {job.ExecutablePath}");
                }
                process.WaitForExit(); // 非同期リーダのフラッシュ完了を待つ(タイムアウト版だけだと取りこぼす)

                if (process.ExitCode != 0)
                {
                    string error = stderr.ToString().Trim();
                    return AssetImportResult.Fail(
                        string.IsNullOrEmpty(error)
                            ? $"Importer failed with exit code {process.ExitCode}: {job.ExecutablePath}"
                            : error);
                }

                // 外部 importer の manifest 取り込みは後段で対応(今は実行・診断の責務まで)。
                if (!File.Exists(job.ManifestPath))
                {
                    return AssetImportResult.Fail($"Importer manifest not found: {job.ManifestPath}");
                }
                return AssetImportResult.Ok(Array.Empty<IAsset>());
            }
            catch (Exception ex)
            {
                return AssetImportResult.Fail($"Importer launch failed: {ex.Message}");
            }
        }
    }
}
