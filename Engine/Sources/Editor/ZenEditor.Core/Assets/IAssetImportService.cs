using System;
using System.Diagnostics;
using System.IO;
using System.Linq;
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
        /// <summary>絶対パスのソースをインポートする(in-memory の Asset を返す。ファイルは書かない)。</summary>
        AssetImportOutcome Import(string sourceAbsolutePath, object? options = null);

        /// <summary>記録から同条件で再インポートする(ソース再解決込み)。</summary>
        AssetImportOutcome Reimport(AssetImportRecord record);

        /// <summary>
        /// ソースをインポートし、生成アセットを .znasset として対象フォルダ(仮想)へ書き出して登録する。
        /// 成功時は新アセットの仮想パス、失敗時 null。シリアライズ(ヘッダ組み立て)はここに集約。
        /// </summary>
        string? ImportInto(string targetFolderVirtual, string sourceAbsolutePath);

        /// <summary>
        /// <see cref="ImportInto"/> の非同期版。外部インポータ(別 exe)の待機を非同期化し、UI スレッドを
        /// 塞がない。呼び出し・継続(コンテンツ索引更新)は UI スレッド上で行う前提
        /// (<see cref="ContentDatabase"/> は UI スレッド前提)。
        /// </summary>
        System.Threading.Tasks.Task<string?> ImportIntoAsync(string targetFolderVirtual, string sourceAbsolutePath);

        /// <summary>
        /// 既存 .znasset(実パス)を、埋め込んだソースから再インポートして<b>同一 AssetId のまま</b>その場で焼き直す。
        /// </summary>
        bool ReimportInPlace(string assetRealPath);

        /// <summary>
        /// シーンとしてインポートする(Import Into Level 用)。<see cref="ImportIntoAsync"/> と同じく
        /// 生成メッシュを対象フォルダへ採用するのに加え、ツールが出力したシーンマニフェスト
        /// (scene.json: ノード配置・マテリアル定義)と「出力ファイル名 → 採用仮想パス」の対応を返す。
        /// 失敗時 null。マニフェスト無しのソース(非 FBX 等)は Manifest=null で採用結果のみ返す。
        /// </summary>
        System.Threading.Tasks.Task<SceneImportOutcome?> ImportSceneAsync(string targetFolderVirtual, string sourceAbsolutePath);
    }

    public sealed class AssetImportService : IAssetImportService
    {
        private readonly IAssetImporterRegistry _importers;
        private readonly ISourceRootRegistry _roots;
        private readonly IContentStore _content;
        private readonly AssetSerializer _serializer;
        private readonly IAssetManager _manager; // その場リインポートの事後処理(NotifyExternalOverwrite)に使う

        public AssetImportService(
            IAssetImporterRegistry importers,
            ISourceRootRegistry roots,
            IContentStore content,
            AssetSerializer serializer,
            IAssetManager manager)
        {
            _importers = importers;
            _roots = roots;
            _content = content;
            _serializer = serializer;
            _manager = manager;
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
            if (!File.Exists(sourceAbsolutePath) || _importers.FindImporter(sourceAbsolutePath) is not { } importer)
            {
                return null;
            }
            // 外部インポータ: ツールが出力ディレクトリへ .znasset(native フォーマット)を 1 個以上生成する。
            // 生成物を**すべて**対象フォルダへ採用する(FBX のノード分割で 1 ソース→多アセットになる。
            // C# で再シリアライズしない。payload/bulk は native が書く)。
            if (importer is IExternalAssetImporter external)
            {
                ExternalImportCommand cmd = external.BuildCommand(new AssetImportContext
                {
                    SourcePath = sourceAbsolutePath,
                    Options = importer.CreateDefaultOptions(),
                });
                if (!RunExternal(cmd).Success)
                {
                    return null;
                }
                return AdoptProducedAssets(cmd.OutputDirectory, targetFolderVirtual);
            }

            // インプロセス: 生成 Asset を C# シリアライズして書き出す(単一アセット・ソース名を使う)。
            string fileName = Path.GetFileNameWithoutExtension(sourceAbsolutePath) + AssetFile.Extension;
            AssetImportOutcome outcome = Import(sourceAbsolutePath);
            if (!outcome.Success || outcome.Result.Assets.Count == 0)
            {
                return null;
            }
            string editorMetadata = JsonSerializer.Serialize(new AssetImportInfo { Source = sourceAbsolutePath });
            byte[] bytes = _serializer.Write(outcome.Result.Assets[0], AssetId.New(), editorMetadata);
            return _content.TryWriteAsset(targetFolderVirtual, fileName, bytes, out string newVirtual) ? newVirtual : null;
        }

        public async System.Threading.Tasks.Task<string?> ImportIntoAsync(string targetFolderVirtual, string sourceAbsolutePath)
        {
            if (!File.Exists(sourceAbsolutePath) || _importers.FindImporter(sourceAbsolutePath) is not { } importer)
            {
                return null;
            }
            // 外部インポータ(別 exe): プロセス待機を非同期化して UI を塞がない。生成物の採用(TryWriteAsset=
            // コンテンツ索引更新)は await 継続として UI スレッド上で行う(ContentDatabase は UI スレッド前提)。
            if (importer is IExternalAssetImporter external)
            {
                ExternalImportCommand cmd = external.BuildCommand(new AssetImportContext
                {
                    SourcePath = sourceAbsolutePath,
                    Options = importer.CreateDefaultOptions(),
                });
                if (!(await RunExternalAsync(cmd)).Success)
                {
                    return null;
                }
                return AdoptProducedAssets(cmd.OutputDirectory, targetFolderVirtual);
            }

            // インプロセスは高速なので同期版に委譲(UI スレッド上で実行)。
            return ImportInto(targetFolderVirtual, sourceAbsolutePath);
        }

        public async System.Threading.Tasks.Task<SceneImportOutcome?> ImportSceneAsync(string targetFolderVirtual, string sourceAbsolutePath)
        {
            if (!File.Exists(sourceAbsolutePath) || _importers.FindImporter(sourceAbsolutePath) is not IExternalAssetImporter external)
            {
                return null;
            }
            ExternalImportCommand cmd = external.BuildCommand(new AssetImportContext
            {
                SourcePath = sourceAbsolutePath,
                Options = external.CreateDefaultOptions(),
            });
            if (!(await RunExternalAsync(cmd)).Success)
            {
                return null;
            }

            // マニフェストは採用(=一時ディレクトリ削除)前に読む。
            FbxSceneManifest? manifest = FbxSceneManifest.TryLoad(
                Path.Combine(cmd.OutputDirectory, FbxSceneManifest.FileName));

            var adopted = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
            AdoptProducedAssets(cmd.OutputDirectory, targetFolderVirtual, adopted);
            if (adopted.Count == 0)
            {
                return null;
            }
            return new SceneImportOutcome { Manifest = manifest, AdoptedAssets = adopted };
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

            // identity(AssetId)と import 情報を保ったまま、その場の .znasset を再生成。
            Asset reimported = outcome.Result.Assets[0];
            try
            {
                byte[] bytes = _serializer.Write(reimported, header.AssetId, header.EditorMetadata);
                File.WriteAllBytes(assetRealPath, bytes);
            }
            catch (IOException)
            {
                return false;
            }
            // SaveAsync を経ない直書きなので事後処理を通す: ロード済みキャッシュを新インスタンスへ
            // 差し替え、dirty を解除し、Saved 発火でランタイムのホットリロードへ繋ぐ
            // (これが無いと、開いているエディタ/ランタイムは古いままになる)。
            _manager.NotifyExternalOverwrite(header.AssetId, reimported);
            return true;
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

            AssetImportResult result = importer switch
            {
                IExternalAssetImporter external => RunExternal(external.BuildCommand(ctx)),
                IInProcessAssetImporter inProcess => RunInProcess(inProcess, ctx),
                _ => AssetImportResult.Fail(
                    $"Importer '{importer.GetType().Name}' implements neither in-process nor external."),
            };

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

        // ===== import 実行(in-process / 外部 exe)。import の実装詳細なので private に閉じる。 =====

        private static AssetImportResult RunInProcess(IInProcessAssetImporter importer, AssetImportContext ctx)
        {
            try
            {
                return importer.Import(ctx);
            }
            catch (Exception ex)
            {
                return AssetImportResult.Fail($"Import threw: {ex.Message}");
            }
        }

        // 外部 importer を非同期に実行する(プロセス待機で UI を塞がない)。RunExternal の async 版。
        private static async System.Threading.Tasks.Task<AssetImportResult> RunExternalAsync(ExternalImportCommand cmd)
        {
            if (!File.Exists(cmd.ExecutablePath))
            {
                return AssetImportResult.Fail($"Importer executable not found: {cmd.ExecutablePath}");
            }
            try
            {
                using var process = new Process
                {
                    StartInfo = new ProcessStartInfo
                    {
                        FileName = cmd.ExecutablePath,
                        WorkingDirectory = cmd.WorkingDirectory,
                        RedirectStandardError = true,
                        RedirectStandardOutput = true,
                        UseShellExecute = false,
                        CreateNoWindow = true,
                    },
                };
                foreach (string argument in cmd.Arguments)
                {
                    process.StartInfo.ArgumentList.Add(argument);
                }

                var stderr = new StringBuilder();
                process.OutputDataReceived += (_, _) => { }; // stdout は捨てるが、読まないと詰まるので drain する
                process.ErrorDataReceived += (_, e) => { if (e.Data != null) { stderr.AppendLine(e.Data); } };

                process.Start();
                process.BeginOutputReadLine();
                process.BeginErrorReadLine();

                TimeSpan timeout = cmd.Timeout ?? TimeSpan.FromMinutes(5);
                using var cts = new System.Threading.CancellationTokenSource(timeout);
                try
                {
                    await process.WaitForExitAsync(cts.Token);
                }
                catch (OperationCanceledException)
                {
                    try { process.Kill(entireProcessTree: true); } catch { }
                    return AssetImportResult.Fail($"Importer timed out: {cmd.ExecutablePath}");
                }

                if (process.ExitCode != 0)
                {
                    string error = stderr.ToString().Trim();
                    return AssetImportResult.Fail(
                        string.IsNullOrEmpty(error)
                            ? $"Importer failed with exit code {process.ExitCode}: {cmd.ExecutablePath}"
                            : error);
                }
                if (!HasProducedAssets(cmd.OutputDirectory))
                {
                    return AssetImportResult.Fail($"Importer produced no assets in: {cmd.OutputDirectory}");
                }
                return AssetImportResult.Ok(Array.Empty<Asset>());
            }
            catch (Exception ex)
            {
                return AssetImportResult.Fail($"Importer launch failed: {ex.Message}");
            }
        }

        private static AssetImportResult RunExternal(ExternalImportCommand cmd)
        {
            if (!File.Exists(cmd.ExecutablePath))
            {
                return AssetImportResult.Fail($"Importer executable not found: {cmd.ExecutablePath}");
            }

            try
            {
                using var process = new Process
                {
                    StartInfo = new ProcessStartInfo
                    {
                        FileName = cmd.ExecutablePath,
                        WorkingDirectory = cmd.WorkingDirectory,
                        RedirectStandardError = true,
                        RedirectStandardOutput = true,
                        UseShellExecute = false,
                        CreateNoWindow = true, // コンソールサブシステムの子(Fbx2Asset)の黒窓を出さない
                    },
                };
                foreach (string argument in cmd.Arguments)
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

                TimeSpan timeout = cmd.Timeout ?? TimeSpan.FromMinutes(5);
                if (!process.WaitForExit((int)timeout.TotalMilliseconds))
                {
                    try { process.Kill(entireProcessTree: true); } catch { }
                    return AssetImportResult.Fail($"Importer timed out: {cmd.ExecutablePath}");
                }
                process.WaitForExit(); // 非同期リーダのフラッシュ完了を待つ(タイムアウト版だけだと取りこぼす)

                if (process.ExitCode != 0)
                {
                    string error = stderr.ToString().Trim();
                    return AssetImportResult.Fail(
                        string.IsNullOrEmpty(error)
                            ? $"Importer failed with exit code {process.ExitCode}: {cmd.ExecutablePath}"
                            : error);
                }

                if (!HasProducedAssets(cmd.OutputDirectory))
                {
                    return AssetImportResult.Fail($"Importer produced no assets in: {cmd.OutputDirectory}");
                }
                return AssetImportResult.Ok(Array.Empty<Asset>());
            }
            catch (Exception ex)
            {
                return AssetImportResult.Fail($"Importer launch failed: {ex.Message}");
            }
        }

        private static bool HasProducedAssets(string outputDirectory) =>
            Directory.Exists(outputDirectory)
            && Directory.EnumerateFiles(outputDirectory, "*" + AssetFile.Extension).Any();

        /// <summary>
        /// 外部インポータの生成物(出力ディレクトリの *.znasset)をすべて対象フォルダへ採用し、
        /// 最初に採用した仮想パスを返す(0 件なら null)。ファイル名はツールが決めた名前(FBX ノード名等)を使う。
        /// 一時ディレクトリは後始末する(best-effort)。
        /// </summary>
        private string? AdoptProducedAssets(string outputDirectory, string targetFolderVirtual,
            Dictionary<string, string>? adoptedByFileName = null)
        {
            string? firstVirtual = null;
            try
            {
                foreach (string produced in Directory.EnumerateFiles(outputDirectory, "*" + AssetFile.Extension)
                    .OrderBy(x => x, StringComparer.OrdinalIgnoreCase))
                {
                    byte[] bytes;
                    try
                    {
                        bytes = File.ReadAllBytes(produced);
                    }
                    catch (IOException)
                    {
                        continue;
                    }
                    if (_content.TryWriteAsset(targetFolderVirtual, Path.GetFileName(produced), bytes, out string virtualPath))
                    {
                        firstVirtual ??= virtualPath;
                        adoptedByFileName?.TryAdd(Path.GetFileName(produced), virtualPath);
                    }
                }
            }
            finally
            {
                try { Directory.Delete(outputDirectory, recursive: true); } catch (IOException) { }
            }
            return firstVirtual;
        }
    }
}
