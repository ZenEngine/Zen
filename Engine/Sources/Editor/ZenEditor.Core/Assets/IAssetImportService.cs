using System;
using System.Diagnostics;
using System.IO;
using System.Linq;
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
        /// このソースに使うインポート設定を用意する: 台帳に前回の記録があればそれを(インポータ既定の型へ)復元、
        /// 無ければインポータ既定。設定を持たないインポータ/未対応拡張子は null。ダイアログの初期値と、
        /// 無対話経路(CLI 等)が「前回と同条件」で進むための共通入口。返る object は呼び出し側が自由に編集してよい。
        /// </summary>
        object? CreateOptions(string sourceAbsolutePath);

        /// <summary>
        /// このソースが「シーン」(外部ツール=1 ソース→多アセット)として取り込まれる種類か。再インポート経路の分岐
        /// (フォルダごと焼き直し vs 生成物 1 件のその場焼き直し)に使う。未対応拡張子は false。
        /// </summary>
        bool IsSceneSource(string sourceAbsolutePath);

        /// <summary>
        /// このアセット(仮想パス)を再インポートできるか = 封筒に取り込み記録があり、ソースが解決できて存在する。
        /// アセットエディタの Reimport ボタンの活性など、型を問わない共通の判定(ディスク読みは封筒ヘッダのみ)。
        /// </summary>
        bool CanReimport(string assetVirtualPath);

        /// <summary>
        /// ソースをインポートし、生成アセットを .znasset として対象フォルダ(仮想)へ書き出して登録する。
        /// 成功時は新アセットの仮想パス、失敗時 null。シリアライズ(ヘッダ組み立て)はここに集約。
        /// options は null で <see cref="CreateOptions"/> 相当(記録済み → 既定)。
        /// </summary>
        string? ImportInto(string targetFolderVirtual, string sourceAbsolutePath, object? options = null);

        /// <summary>
        /// <see cref="ImportInto"/> の非同期版。外部インポータ(別 exe)の待機を非同期化し、UI スレッドを
        /// 塞がない。呼び出し・継続(コンテンツ索引更新)は UI スレッド上で行う前提
        /// (<see cref="ContentDatabase"/> は UI スレッド前提)。
        /// </summary>
        System.Threading.Tasks.Task<string?> ImportIntoAsync(string targetFolderVirtual, string sourceAbsolutePath, object? options = null);

        /// <summary>
        /// 既存 .znasset(実パス)を、埋め込んだソースから再インポートして<b>同一 AssetId のまま</b>その場で焼き直す。
        /// 単一アセット(in-process インポータ)専用。シーン由来は <see cref="ReimportAssetAsync"/> を使う。
        /// </summary>
        bool ReimportInPlace(string assetRealPath);

        /// <summary>
        /// 既存 .znasset(実パス)を<b>別のソースファイル</b>から取り込み直し、同一 AssetId のままその場で差し替える
        /// (参照は切れない。取り込み元の記録も新しいソースへ付け替える)。インポータの設定は新しいソースの台帳の前回値 → 既定。
        /// アセットに設定した値(詳細パネルで編集できる欄。テクスチャの Compression など)は既存のものを残す。
        /// 単一アセット(in-process インポータ)専用。取り込んだ型が既存と違う・外部インポータ(シーン)・取り込み失敗は
        /// false で、理由を <paramref name="error"/> に入れる(既存ファイルは触らない)。
        /// </summary>
        bool ReplaceInPlace(string assetRealPath, string sourceAbsolutePath, out string error);

        /// <summary>
        /// 既存アセット(仮想パス)を、封筒の取り込み記録(ソース)から<b>同一 AssetId のまま</b>再インポートする。
        /// ソースがシーン(FBX 等の外部インポータ=1 ソース→多アセット)なら、そのソースの取り込み先フォルダ
        /// (台帳。無ければアセットの親フォルダ)を <see cref="ReimportSceneInPlaceAsync"/> で焼き直す
        /// (同じソース由来の兄弟アセットもまとめて更新される=UE の Reimport と同じ粒度)。
        /// 単一アセットは <see cref="ReimportInPlace"/>。取り込み記録が無い/ソース欠落は false。
        /// </summary>
        System.Threading.Tasks.Task<bool> ReimportAssetAsync(string assetVirtualPath);

        /// <summary>
        /// シーンとしてインポートする(Import Into Level 用)。<see cref="ImportIntoAsync"/> と同じく
        /// 生成メッシュを対象フォルダへ採用するのに加え、ツールが出力したシーンマニフェスト
        /// (scene.json: ノード配置・マテリアル定義)と「出力ファイル名 → 採用仮想パス」の対応を返す。
        /// 失敗(ソースが無い・インポータが無い・外部ツールの失敗・マニフェストが無い/読めない)は理由付きの
        /// <see cref="AssetImportException"/>。null は返さない。
        /// </summary>
        System.Threading.Tasks.Task<SceneImportOutcome> ImportSceneAsync(string targetFolderVirtual, string sourceAbsolutePath, object? options = null);

        /// <summary>
        /// 対象フォルダの native-opaque アセット(外部ツール出力=C# で round-trip できないもの)を、
        /// ソースを再インポートして<b>同一 AssetId のまま</b>その場で焼き直す(フォーマット移行用)。
        /// 「name 2」「name 3」形式の複製も同じノード出力から各自の GUID を保って焼き直す。
        /// タグ付き payload の既存アセット(C# 系=編集されている可能性)は上書きしない。
        /// 失敗時 null。
        /// </summary>
        System.Threading.Tasks.Task<SceneReimportResult?> ReimportSceneInPlaceAsync(
            string targetFolderVirtual, string sourceAbsolutePath, object? options = null);
    }

    /// <summary><see cref="IAssetImportService.ReimportSceneInPlaceAsync"/> の集計。</summary>
    public sealed class SceneReimportResult
    {
        /// <summary>GUID を保って焼き直した既存 native-opaque アセット数。</summary>
        public int Overwritten { get; set; }

        /// <summary>タグ付き payload(C# 系)につき触らなかった既存アセット数。</summary>
        public int SkippedMigrated { get; set; }

        /// <summary>既存に対応が無く新規採用した出力数。</summary>
        public int AdoptedNew { get; set; }

        /// <summary>native-opaque なのに今回のソース出力に対応ノードが無かった既存アセット(仮想パス)。</summary>
        public System.Collections.Generic.List<string> Unmatched { get; } = new();
    }

    public sealed class AssetImportService : IAssetImportService
    {
        private readonly IAssetImporterRegistry _importers;
        private readonly ISourceRootRegistry _roots;
        private readonly IContentStore _content;
        private readonly IContentMount _mount; // その場焼き直し(ReimportSceneInPlaceAsync)の実パス解決に使う
        private readonly AssetSerializer _serializer;
        private readonly IAssetManager _manager;
        private readonly ISceneMeshComposer? _meshComposer; // メッシュ最終アセットの組み立て役(Mesh モジュールが提供) // その場リインポートの事後処理(NotifyExternalOverwrite)に使う
        // シーン(FBX)のマテリアル復元+メッシュ組み立て。実装は App(Material グラフ依存)なので
        // **遅延解決**の Func で受ける — pipeline 側がこのサービスを ctor 注入するため、直接注入すると循環する。
        private readonly Func<ISceneAssetPipeline?>? _scenePipeline;
        // インポート台帳(ソース → 取り込み先・設定・スタンプ)。無ければ記録しない(テスト等)。
        private readonly IImportLedger? _ledger;
        // Skeleton/AnimClip の最終アセット組み立て役(authoring artifact → C# source。Mesh モジュール提供。無ければ採用しない)。
        private readonly ISceneAnimationComposer? _animationComposer;
        // 合成で運べなかったものを出す先(ImportIntoAsync は合成の結果を返さないので、ログで届ける)。無ければ出さない(テスト等)。
        private readonly Services.ILogService? _log;

        public AssetImportService(
            IAssetImporterRegistry importers,
            ISourceRootRegistry roots,
            IContentStore content,
            IContentMount mount,
            AssetSerializer serializer,
            IAssetManager manager,
            ISceneMeshComposer? meshComposer = null,
            Func<ISceneAssetPipeline?>? scenePipeline = null,
            IImportLedger? ledger = null,
            ISceneAnimationComposer? animationComposer = null,
            Services.ILogService? log = null)
        {
            _importers = importers;
            _roots = roots;
            _content = content;
            _mount = mount;
            _serializer = serializer;
            _manager = manager;
            _meshComposer = meshComposer;
            _scenePipeline = scenePipeline;
            _ledger = ledger;
            _animationComposer = animationComposer;
            _log = log;
        }

        public object? CreateOptions(string sourceAbsolutePath)
        {
            if (_importers.FindImporter(sourceAbsolutePath) is not { } importer)
            {
                return null;
            }
            return ResolveOptions(importer, sourceAbsolutePath, explicitOptions: null);
        }

        public bool IsSceneSource(string sourceAbsolutePath) =>
            _importers.FindImporter(sourceAbsolutePath) is IExternalAssetImporter;

        public bool CanReimport(string assetVirtualPath) =>
            _mount.TryResolve(assetVirtualPath, out string real) && !string.IsNullOrEmpty(real)
            && AssetFile.TryReadHeader(real, out AssetFileHeader header)
            && TryResolveImportSource(header, out string source)
            && _importers.FindImporter(source) != null;

        /// <summary>明示 → 台帳の記録(既定の型へ復元)→ インポータ既定、の順で設定を決める。</summary>
        private object? ResolveOptions(IAssetImporter importer, string sourceAbsolutePath, object? explicitOptions)
        {
            if (explicitOptions != null)
            {
                return explicitOptions;
            }
            object? defaults = importer.CreateDefaultOptions();
            if (defaults != null && _ledger != null && _ledger.TryGet(sourceAbsolutePath, out ImportLedgerEntry entry))
            {
                return ImportOptionsJson.Deserialize(entry.OptionsJson, defaults);
            }
            return defaults;
        }

        /// <summary>成功したインポートを台帳へ記録する(スタンプは今のソース内容)。</summary>
        private void RecordLedger(string sourceAbsolutePath, string targetFolderVirtual, bool isScene,
            object? options, string primaryAssetVirtual = "")
        {
            if (_ledger == null)
            {
                return;
            }
            var entry = new ImportLedgerEntry
            {
                Source = sourceAbsolutePath,
                TargetFolder = targetFolderVirtual,
                PrimaryAsset = primaryAssetVirtual,
                IsScene = isScene,
                OptionsJson = ImportOptionsJson.Serialize(options),
                ImportedAtUtc = DateTime.UtcNow,
            };
            if (entry.TryStamp())
            {
                _ledger.Record(entry);
            }
        }

        /// <summary>シーン取り込みの配置先: 既定は &lt;対象&gt;/&lt;ソース名&gt;(Import Into Level と同じ規約)。設定で対象直下へ。</summary>
        private string ResolveSceneFolder(string targetFolderVirtual, string sourceAbsolutePath, object? options)
        {
            if (options is SceneImportOptions { CreateSubfolder: false })
            {
                return targetFolderVirtual;
            }
            string baseName = Path.GetFileNameWithoutExtension(sourceAbsolutePath);
            string folderVirtual = targetFolderVirtual + "/" + baseName;
            if (!_content.FolderExists(folderVirtual)
                && !_content.TryCreateFolder(targetFolderVirtual, baseName, out folderVirtual))
            {
                folderVirtual = targetFolderVirtual; // 作れなければ対象直下(致命ではない)
            }
            return folderVirtual;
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

        public string? ImportInto(string targetFolderVirtual, string sourceAbsolutePath, object? options = null)
        {
            if (!File.Exists(sourceAbsolutePath) || _importers.FindImporter(sourceAbsolutePath) is not { } importer)
            {
                return null;
            }
            options = ResolveOptions(importer, sourceAbsolutePath, options);
            // 外部インポータ: ツールが出力ディレクトリへ .znasset(native フォーマット)を 1 個以上生成する。
            // 生成物を**すべて**対象フォルダへ採用する(FBX のノード分割で 1 ソース→多アセットになる。
            // C# で再シリアライズしない。payload/bulk は native が書く)。
            if (importer is IExternalAssetImporter external)
            {
                ExternalImportCommand cmd = external.BuildCommand(new AssetImportContext
                {
                    SourcePath = sourceAbsolutePath,
                    Options = options,
                });
                if (!RunExternal(cmd).Success)
                {
                    return null;
                }
                string? first = AdoptProducedAssets(cmd.OutputDirectory, targetFolderVirtual, sourcePath: sourceAbsolutePath, options: options);
                if (first != null)
                {
                    RecordLedger(sourceAbsolutePath, targetFolderVirtual, isScene: true, options);
                }
                return first;
            }

            // インプロセス: 生成 Asset を C# シリアライズして書き出す(単一アセット・ソース名を使う)。
            string fileName = Path.GetFileNameWithoutExtension(sourceAbsolutePath) + AssetFile.Extension;
            AssetImportOutcome outcome = Import(sourceAbsolutePath, options);
            if (!outcome.Success || outcome.Result.Assets.Count == 0)
            {
                return null;
            }
            string editorMetadata = AssetImportInfo.SerializeStamped(sourceAbsolutePath, options, _roots);
            byte[] bytes = _serializer.Write(outcome.Result.Assets[0], AssetId.New(), editorMetadata);
            if (!_content.TryWriteAsset(targetFolderVirtual, fileName, bytes, out string newVirtual))
            {
                return null;
            }
            RecordLedger(sourceAbsolutePath, targetFolderVirtual, isScene: false, options, primaryAssetVirtual: newVirtual);
            return newVirtual;
        }

        public async System.Threading.Tasks.Task<string?> ImportIntoAsync(string targetFolderVirtual, string sourceAbsolutePath, object? options = null)
        {
            if (!File.Exists(sourceAbsolutePath) || _importers.FindImporter(sourceAbsolutePath) is not { } importer)
            {
                return null;
            }
            options = ResolveOptions(importer, sourceAbsolutePath, options);
            // 外部インポータ(別 exe): プロセス待機を非同期化して UI を塞がない。生成物の採用(TryWriteAsset=
            // コンテンツ索引更新)は await 継続として UI スレッド上で行う(ContentDatabase は UI スレッド前提)。
            if (importer is IExternalAssetImporter external)
            {
                ExternalImportCommand cmd = external.BuildCommand(new AssetImportContext
                {
                    SourcePath = sourceAbsolutePath,
                    Options = options,
                });
                if (!(await RunExternalAsync(cmd)).Success)
                {
                    return null;
                }

                // シーン出力(scene.json)ならアセット合成まで行う: <対象>/<ソース名>/ フォルダに
                // skeleton/clip を採用し、マテリアル復元+メッシュ組み立て(共有パイプライン)を回す。
                // これが無いとコンテンツブラウザからの FBX インポートで「skeleton/clip だけ現れて
                // メッシュが組み上がらない」(geometry artifact は一時物=採用対象外)。
                FbxSceneManifest? manifest = FbxSceneManifest.TryLoad(
                    Path.Combine(cmd.OutputDirectory, FbxSceneManifest.FileName));
                ISceneAssetPipeline? pipeline = manifest != null ? _scenePipeline?.Invoke() : null;
                if (manifest != null && pipeline != null)
                {
                    // Import Into Level と同じフォルダ規約(<対象フォルダ>/<FBX名>。設定で対象直下)。
                    string folderVirtual = ResolveSceneFolder(targetFolderVirtual, sourceAbsolutePath, options);
                    var adopted = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
                    AdoptProducedAssets(cmd.OutputDirectory, folderVirtual, adopted,
                        deleteOutputDirectory: false, sourcePath: sourceAbsolutePath, options: options);
                    // geometry の読み出しが終わるまで一時ディレクトリを保持(Dispose が削除)。
                    using var outcome = new SceneImportOutcome
                    {
                        Manifest = manifest,
                        AdoptedAssets = adopted,
                        TempDirectory = cmd.OutputDirectory,
                        Options = options,
                    };
                    SceneAssetComposeResult composed = await pipeline.ComposeAsync(outcome, sourceAbsolutePath, folderVirtual, progress: null);
                    if (_log != null)
                    {
                        composed.LogGaps(_log);
                    }
                    RecordLedger(sourceAbsolutePath, folderVirtual, isScene: true, options);
                    return folderVirtual;
                }
                string? first = AdoptProducedAssets(cmd.OutputDirectory, targetFolderVirtual, sourcePath: sourceAbsolutePath, options: options);
                if (first != null)
                {
                    RecordLedger(sourceAbsolutePath, targetFolderVirtual, isScene: true, options);
                }
                return first;
            }

            // インプロセスは高速なので同期版に委譲(UI スレッド上で実行)。
            return ImportInto(targetFolderVirtual, sourceAbsolutePath, options);
        }

        public async System.Threading.Tasks.Task<SceneImportOutcome> ImportSceneAsync(string targetFolderVirtual, string sourceAbsolutePath, object? options = null)
        {
            if (!File.Exists(sourceAbsolutePath))
            {
                throw new AssetImportException($"Source file not found: {sourceAbsolutePath}");
            }
            if (_importers.FindImporter(sourceAbsolutePath) is not IExternalAssetImporter external)
            {
                throw new AssetImportException(
                    $"No scene importer for '{Path.GetExtension(sourceAbsolutePath)}' files: {sourceAbsolutePath}");
            }
            options = ResolveOptions(external, sourceAbsolutePath, options);
            ExternalImportCommand cmd = external.BuildCommand(new AssetImportContext
            {
                SourcePath = sourceAbsolutePath,
                Options = options,
            });
            AssetImportResult run = await RunExternalAsync(cmd);
            if (!run.Success)
            {
                // 出力ディレクトリは調べられるように残す(場所はメッセージに入れる)
                throw new AssetImportException(
                    $"Importer failed for {sourceAbsolutePath}: {string.Join("; ", run.Errors)} (output: {cmd.OutputDirectory})");
            }

            string manifestPath = Path.Combine(cmd.OutputDirectory, FbxSceneManifest.FileName);
            FbxSceneManifest? manifest = FbxSceneManifest.TryLoad(manifestPath);
            if (manifest == null)
            {
                try { Directory.Delete(cmd.OutputDirectory, recursive: true); } catch (IOException) { }
                throw new AssetImportException(
                    $"The importer wrote no readable scene manifest ({FbxSceneManifest.FileName}) for {sourceAbsolutePath}");
            }

            // skeleton/clip 等の .znasset のみ採用(メッシュは geometry artifact → C# composer)。
            // 一時ディレクトリは geometry の読み出しが終わるまで保持する(outcome.Dispose が削除)。
            var adopted = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
            AdoptProducedAssets(cmd.OutputDirectory, targetFolderVirtual, adopted, deleteOutputDirectory: false,
                sourcePath: sourceAbsolutePath, options: options);
            // 呼び出し側(Import Into Level)は続けて Compose するが、台帳は「このフォルダへこの設定で」を
            // ここで確定してよい(合成の失敗はログで別途見える)。
            RecordLedger(sourceAbsolutePath, targetFolderVirtual, isScene: true, options);
            return new SceneImportOutcome
            {
                Manifest = manifest,
                AdoptedAssets = adopted,
                TempDirectory = cmd.OutputDirectory,
                Options = options,
            };
        }

        public async System.Threading.Tasks.Task<SceneReimportResult?> ReimportSceneInPlaceAsync(
            string targetFolderVirtual, string sourceAbsolutePath, object? options = null)
        {
            if (!File.Exists(sourceAbsolutePath)
                || _importers.FindImporter(sourceAbsolutePath) is not IExternalAssetImporter external)
            {
                return null;
            }
            options = ResolveOptions(external, sourceAbsolutePath, options);
            ExternalImportCommand cmd = external.BuildCommand(new AssetImportContext
            {
                SourcePath = sourceAbsolutePath,
                Options = options,
            });
            if (!(await RunExternalAsync(cmd)).Success)
            {
                return null;
            }

            var result = new SceneReimportResult();
            try
            {
                FbxSceneManifest? manifest = FbxSceneManifest.TryLoad(
                    Path.Combine(cmd.OutputDirectory, FbxSceneManifest.FileName));

                // 出力ノード名(拡張子除く)→ 出力ファイル(skeleton/clip 等の native .znasset)。
                // キーは TryWriteAsset と同じサニタイズ後の名前(AdoptProducedAssets と同規約)—
                // ツール出力の空白等は採用時に除去されるため、既存側のファイル名はサニタイズ済み。
                // 生の出力名で突き合わせると同一ノードが unmatched + 「name 2」増殖になる。
                // サニタイズ後の名前は衝突し得る(ツール側の除去規則が違う旧 exe の出力等)ので、
                // ToDictionary(重複キーで例外=再インポート全体が落ちる)ではなく先勝ちで登録する。
                var produced = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
                foreach (string producedFile in Directory.EnumerateFiles(cmd.OutputDirectory, "*" + AssetFile.Extension))
                {
                    produced.TryAdd(
                        Path.GetFileNameWithoutExtension(AssetNaming.SanitizeFileName(Path.GetFileName(producedFile))),
                        producedFile);
                }
                // ノード名 → geometry artifact(メッシュは composer で in-place マージ)。
                var meshNodes = new Dictionary<string, FbxSceneNode>(StringComparer.OrdinalIgnoreCase);
                foreach (FbxSceneNode node in manifest?.Nodes ?? new List<FbxSceneNode>())
                {
                    if (node.Geometry != null)
                    {
                        meshNodes.TryAdd(AssetNaming.Sanitize(node.Name), node);
                    }
                }
                // geometry 読み出し用の一時ビュー(一時ディレクトリの削除は下の finally が担う)。
                var artifacts = new SceneImportOutcome
                {
                    Manifest = manifest,
                    AdoptedAssets = new Dictionary<string, string>(),
                    TempDirectory = cmd.OutputDirectory,
                    Options = options,
                };

                // Skeleton/AnimClip 関係(clip→既定骨格)の索引記録用(AdoptProducedAssets と同じ契約:
                // キー=ツール出力ファイル名)。エディタ経路だけ記録され CLI 経路で欠ける非対称を作らない。
                var adopted = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
                var existingNames = new System.Collections.Generic.HashSet<string>(StringComparer.OrdinalIgnoreCase);
                foreach (string virtualPath in _content.EnumerateFiles(targetFolderVirtual))
                {
                    if (!virtualPath.EndsWith(AssetFile.Extension, StringComparison.OrdinalIgnoreCase))
                    {
                        continue;
                    }
                    string fileName = virtualPath[(virtualPath.LastIndexOf('/') + 1)..];
                    existingNames.Add(Path.GetFileNameWithoutExtension(fileName));

                    if (!_mount.TryResolve(virtualPath, out string real) || string.IsNullOrEmpty(real)
                        || !File.Exists(real) || !AssetFile.TryReadHeader(real, out AssetFileHeader existing))
                    {
                        continue;
                    }
                    string nodeName = StripCopySuffix(Path.GetFileNameWithoutExtension(fileName));

                    // 1) メッシュ(StaticMesh/SkinnedMesh)は composer で in-place マージ
                    //    (ImportedName で割当保持・geometry 差し替え・同一 AssetId で焼き直し)。
                    // Core は ZenEditor.Mesh を参照できないため正典型名から引く(値は複写しない)。
                    if (existing.AssetTypeId == AssetTypeId.Hash("Zen.StaticMesh")
                        || existing.AssetTypeId == AssetTypeId.Hash("Zen.SkinnedMesh"))
                    {
                        if (_meshComposer == null || !meshNodes.TryGetValue(nodeName, out FbxSceneNode? node)
                            || node.Geometry == null || !artifacts.TryReadGeometry(node.Geometry, out byte[] geo))
                        {
                            result.Unmatched.Add(virtualPath);
                            continue;
                        }
                        // 離散 LOD(skinned のみ・個数任意)も全量差し替え(構成の真実はソース FBX)。
                        List<byte[]>? lodGeometries = node.Skinned && node.Lods.Count > 0
                            ? artifacts.ReadLodGeometries(node)
                            : null;
                        if (_meshComposer.MergeReimport(real, geo, node.Materials, lodGeometries))
                        {
                            StampImportSource(real, sourceAbsolutePath, options); // composer は記録を持たないので後刻印
                            result.Overwritten++;
                        }
                        else
                        {
                            result.Unmatched.Add(virtualPath); // 旧形式(native source)= 再 import で作り直し対象
                        }
                        continue;
                    }

                    // 1.5) Skeleton/AnimClip はツール出力が artifact(scene.json 参照)なので、この .znasset 走査では
                    //      扱わない(下の AdoptAnimationArtifacts が merge/移行/新規採用する)。
                    if (_animationComposer != null && _animationComposer.Owns(existing.AssetTypeId))
                    {
                        continue;
                    }

                    // 2) C# 系(編集されている可能性のある tagged payload)は触らない。
                    if (AssetFile.PayloadLooksTagged(real, existing))
                    {
                        result.SkippedMigrated++;
                        continue;
                    }

                    // 3) native-opaque(skeleton/clip)は GUID 保存でバイト焼き直し(従来どおり)。
                    if (!produced.TryGetValue(nodeName, out string? producedPath))
                    {
                        result.Unmatched.Add(virtualPath);
                        continue;
                    }
                    byte[] bytes = File.ReadAllBytes(producedPath);
                    PatchAssetGuid(bytes, existing.AssetId);
                    File.WriteAllBytes(real, bytes);
                    StampImportSource(real, sourceAbsolutePath, options); // ツール出力は封筒に記録を持たない
                    result.Overwritten++;
                    adopted.TryAdd(Path.GetFileName(producedPath), virtualPath);
                }

                // 4) 既存に対応が無い新規: native .znasset(skeleton/clip)は採用、新規メッシュノードは
                //    compose(マテリアル未割当=名前のみ。割当は Import Into Level か手動で)。
                foreach (System.Collections.Generic.KeyValuePair<string, string> pair in produced)
                {
                    if (existingNames.Contains(pair.Key))
                    {
                        continue;
                    }
                    if (_content.TryWriteAsset(targetFolderVirtual, Path.GetFileName(pair.Value),
                        File.ReadAllBytes(pair.Value), out string adoptedVirtual))
                    {
                        if (_mount.TryResolve(adoptedVirtual, out string adoptedReal))
                        {
                            StampImportSource(adoptedReal, sourceAbsolutePath, options); // ツール出力は封筒に記録を持たない
                        }
                        result.AdoptedNew++;
                        adopted.TryAdd(Path.GetFileName(pair.Value), adoptedVirtual);
                    }
                }
                foreach (System.Collections.Generic.KeyValuePair<string, FbxSceneNode> pair in meshNodes)
                {
                    if (existingNames.Contains(pair.Key) || _meshComposer == null
                        || pair.Value.Geometry == null
                        || !artifacts.TryReadGeometry(pair.Value.Geometry, out byte[] geo))
                    {
                        continue;
                    }
                    var slots = pair.Value.Materials
                        .Select(name => (name, AssetId.Empty))
                        .ToList();
                    List<byte[]>? newLods = pair.Value.Skinned && pair.Value.Lods.Count > 0
                        ? artifacts.ReadLodGeometries(pair.Value)
                        : null;
                    if (_meshComposer.ComposeInto(targetFolderVirtual, pair.Key + AssetFile.Extension,
                        pair.Value.Name, geo, pair.Value.Skinned, AssetId.Empty, slots, newLods) != null)
                    {
                        if (_mount.TryResolve(targetFolderVirtual + "/" + pair.Key + AssetFile.Extension, out string composedReal))
                        {
                            StampImportSource(composedReal, sourceAbsolutePath, options);
                        }
                        result.AdoptedNew++;
                    }
                }

                // Skeleton/AnimClip(authoring artifact): 既存は merge(編集プロパティ/identity 維持・旧形式は移行)、無ければ新規採用。
                string? animFirst = null;
                (int animOverwritten, int animNew) = AdoptAnimationArtifacts(
                    cmd.OutputDirectory, targetFolderVirtual, adopted, sourceAbsolutePath, options, ref animFirst);
                result.Overwritten += animOverwritten;
                result.AdoptedNew += animNew;

            }
            finally
            {
                try { Directory.Delete(cmd.OutputDirectory, recursive: true); } catch (IOException) { }
            }
            // 台帳: 取り込み先はこのフォルダ・設定はこの options・スタンプは今の内容(外部更新検知の基準を更新)。
            RecordLedger(sourceAbsolutePath, targetFolderVirtual, isScene: true, options);
            return result;
        }

        /// <summary>「name 2」「name 3」形式(重複回避サフィックス)を元ノード名へ戻す。</summary>
        private static string StripCopySuffix(string name)
        {
            int space = name.LastIndexOf(' ');
            if (space > 0 && space < name.Length - 1)
            {
                bool allDigits = true;
                for (int i = space + 1; i < name.Length; ++i)
                {
                    if (!char.IsAsciiDigit(name[i])) { allDigits = false; break; }
                }
                if (allDigits)
                {
                    return name[..space];
                }
            }
            return name;
        }

        private static void PatchAssetGuid(byte[] envelopeBytes, AssetId id) => AssetFile.PatchAssetId(envelopeBytes, id);

        public bool ReimportInPlace(string assetRealPath)
        {
            if (!AssetFile.TryReadHeader(assetRealPath, out AssetFileHeader header)
                || string.IsNullOrEmpty(header.EditorMetadata))
            {
                return false;
            }
            if (!TryResolveImportSource(header, out string source))
            {
                return false; // 記録なし/ソース欠落(relink 要)
            }

            // 設定は台帳の記録(前回と同条件)→ 既定。Import(source) は null を「既定」と解釈するので明示的に解決する。
            object? options = CreateOptions(source);
            AssetImportOutcome outcome = Import(source, options);
            if (!outcome.Success || outcome.Result.Assets.Count == 0)
            {
                return false;
            }

            // identity(AssetId)と import 情報を保ったまま、その場の .znasset を再生成。
            Asset reimported = outcome.Result.Assets[0];
            try
            {
                // 封筒の取り込み記録は今のソース内容でスタンプし直す(外部更新検知の共有基準を更新)。
                byte[] bytes = _serializer.Write(reimported, header.AssetId, AssetImportInfo.SerializeStamped(source, options, _roots));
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
            // 台帳のスタンプを今の内容へ(外部更新検知のローカル基準)。取り込み先/生成物は既存記録を引き継ぎ、
            // 記録が無い(別マシン取り込み・台帳導入前)ときはこのアセット自身を生成物として記録する。
            if (_ledger != null)
            {
                if (_ledger.TryGet(source, out ImportLedgerEntry entry))
                {
                    RecordLedger(source, entry.TargetFolder, isScene: false, options, primaryAssetVirtual: entry.PrimaryAsset);
                }
                else if (_content.TryGetVirtualPath(assetRealPath, out string assetVirtual))
                {
                    RecordLedger(source, ParentVirtualFolder(assetVirtual), isScene: false, options, primaryAssetVirtual: assetVirtual);
                }
            }
            return true;
        }

        public bool ReplaceInPlace(string assetRealPath, string sourceAbsolutePath, out string error)
        {
            if (!File.Exists(assetRealPath) || !AssetFile.TryReadHeader(assetRealPath, out AssetFileHeader header))
            {
                error = $"Not an asset file: {assetRealPath}";
                return false;
            }
            if (!File.Exists(sourceAbsolutePath))
            {
                error = $"Source file not found: {sourceAbsolutePath}";
                return false;
            }
            if (_importers.FindImporter(sourceAbsolutePath) is not { } importer)
            {
                error = $"No importer for: {Path.GetExtension(sourceAbsolutePath)}";
                return false;
            }
            if (importer is IExternalAssetImporter)
            {
                // 外部インポータは 1 ソース → 複数アセット(シーン)になりうるので 1 アセットの差し替えに当てない。
                error = $"Replacing is supported only for single-asset importers ({Path.GetExtension(sourceAbsolutePath)} produces a scene)";
                return false;
            }
            object? options = ResolveOptions(importer, sourceAbsolutePath, null);
            AssetImportOutcome outcome = Import(sourceAbsolutePath, options);
            if (!outcome.Success || outcome.Result.Assets.Count == 0)
            {
                error = $"Import failed for {sourceAbsolutePath}: {string.Join("; ", outcome.Result.Errors)}";
                return false;
            }
            Asset replaced = outcome.Result.Assets[0];
            AssetTypeId newType = AssetTypeId.Of(replaced.GetType());
            if (newType != header.AssetTypeId)
            {
                // 型が変わると参照側(マテリアルのテクスチャ欄など)の期待が崩れる。2D とキューブの取り違えもここで止める。
                error = $"The source imports as {replaced.GetType().Name}, but the existing asset is another type ({header.AssetTypeId})";
                return false;
            }
            // 既存アセットで編集した設定(詳細パネルに出る欄)は残し、取り込んだ中身(非表示の欄)だけを新しいソースのものにする。
            Asset? existing;
            try
            {
                existing = _serializer.Read(assetRealPath);
            }
            catch (InvalidDataException e)
            {
                error = $"Cannot read the existing asset to keep its settings: {e.Message}";
                return false;
            }
            if (existing == null || existing.GetType() != replaced.GetType())
            {
                error = $"Cannot read the existing asset to keep its settings: {assetRealPath}";
                return false;
            }
            CopyEditableSettings(existing, replaced);
            try
            {
                byte[] bytes = _serializer.Write(replaced, header.AssetId, AssetImportInfo.SerializeStamped(sourceAbsolutePath, options, _roots));
                File.WriteAllBytes(assetRealPath, bytes);
            }
            catch (IOException e)
            {
                error = $"Cannot write {assetRealPath}: {e.Message}";
                return false;
            }
            // ReimportInPlace と同じ事後処理(ロード済みキャッシュの差し替え・dirty 解除・ホットリロード)と台帳の記録。
            _manager.NotifyExternalOverwrite(header.AssetId, replaced);
            if (_ledger != null && _content.TryGetVirtualPath(assetRealPath, out string assetVirtual))
            {
                RecordLedger(sourceAbsolutePath, ParentVirtualFolder(assetVirtual), isScene: false, options, primaryAssetVirtual: assetVirtual);
            }
            error = string.Empty;
            return true;
        }

        /// <summary>
        /// 差し替えで残す設定 = 保存される欄(<see cref="ZenEditor.Core.Serialization.ZnPropertyAttribute"/>)のうち、詳細パネルで
        /// 編集できるもの(<c>[Browsable(false)]</c> でも <c>[ReadOnly(true)]</c> でもない、公開の setter を持つ欄)。
        /// 非表示の欄は取り込んだ中身(ソースのピクセル・元ファイル・名前など)なので、新しいソースのものを使う。
        /// </summary>
        internal static void CopyEditableSettings(Asset from, Asset to)
        {
            foreach (System.Reflection.PropertyInfo property in to.GetType().GetProperties(
                System.Reflection.BindingFlags.Public | System.Reflection.BindingFlags.Instance))
            {
                if (!property.CanRead || property.SetMethod is not { IsPublic: true }
                    || property.GetIndexParameters().Length != 0
                    || !Attribute.IsDefined(property, typeof(ZenEditor.Core.Serialization.ZnPropertyAttribute))
                    || property.GetCustomAttributes(typeof(System.ComponentModel.BrowsableAttribute), true)
                        .OfType<System.ComponentModel.BrowsableAttribute>().Any(b => !b.Browsable)
                    || property.GetCustomAttributes(typeof(System.ComponentModel.ReadOnlyAttribute), true)
                        .OfType<System.ComponentModel.ReadOnlyAttribute>().Any(r => r.IsReadOnly))
                {
                    continue;
                }
                property.SetValue(to, property.GetValue(from));
            }
        }

        public async System.Threading.Tasks.Task<bool> ReimportAssetAsync(string assetVirtualPath)
        {
            if (!_mount.TryResolve(assetVirtualPath, out string real) || string.IsNullOrEmpty(real)
                || !AssetFile.TryReadHeader(real, out AssetFileHeader header)
                || !TryResolveImportSource(header, out string source))
            {
                return false; // 取り込み記録なし/ソース欠落(relink 要)
            }
            if (_importers.FindImporter(source) is not IExternalAssetImporter)
            {
                return ReimportInPlace(real);
            }
            // シーン: 取り込み先フォルダは台帳の記録が真実(設定で FBX 名サブフォルダ有無が変わる)。
            // 台帳に無い(別マシンで取り込んだ等)ときはこのアセットの親フォルダ = 兄弟が並ぶ場所。
            string targetFolder = _ledger != null && _ledger.TryGet(source, out ImportLedgerEntry entry)
                && entry.IsScene && !string.IsNullOrEmpty(entry.TargetFolder)
                ? entry.TargetFolder
                : ParentVirtualFolder(assetVirtualPath);
            return await ReimportSceneInPlaceAsync(targetFolder, source) != null;
        }

        /// <summary>封筒の取り込み記録 → ソース絶対パス(可搬参照の解決 + 存在確認)。記録なし/未解決/欠落は false。</summary>
        private bool TryResolveImportSource(AssetFileHeader header, out string sourceAbsolutePath)
        {
            sourceAbsolutePath = string.Empty;
            return AssetImportInfo.TryParse(header.EditorMetadata) is { } info
                && info.TryResolveSource(_roots, out sourceAbsolutePath)
                && File.Exists(sourceAbsolutePath);
        }

        private static string ParentVirtualFolder(string virtualPath)
        {
            int slash = virtualPath.LastIndexOf('/');
            return slash > 0 ? virtualPath[..slash] : virtualPath;
        }

        /// <summary>
        /// シーン由来アセット(ツール産 native / composer 産メッシュ)の封筒へ取り込み記録(ソース)を刻む。
        /// 単一アセット経路が <see cref="AssetSerializer.Write"/> の editorMetadata で刻むのと同じ内容を、
        /// バイト採用の経路でも持たせる = 右クリック Reimport / relink がシーン由来でも成立する。
        /// payload/bulk はバイト保存(native-opaque に安全)。失敗は致命ではない(記録が無いだけ)。
        /// </summary>
        private void StampImportSource(string assetRealPath, string? sourceAbsolutePath, object? options)
        {
            if (string.IsNullOrEmpty(sourceAbsolutePath) || string.IsNullOrEmpty(assetRealPath))
            {
                return;
            }
            try
            {
                AssetFile.ReplaceEditorMetadata(assetRealPath, AssetImportInfo.SerializeStamped(sourceAbsolutePath, options, _roots));
            }
            catch (IOException) { }
            catch (InvalidDataException) { }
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

        private static string HashFile(string path) => AssetHash.OfFileHex(path);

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
            // インプロセス(native DLL)版: スレッドプールで回して UI を塞がない。並列インポート時は同時に複数走る。
            if (cmd.InProcessRun != null)
            {
                return await System.Threading.Tasks.Task.Run(() => RunInProcessCommand(cmd));
            }
            if (!File.Exists(cmd.ExecutablePath))
            {
                return AssetImportResult.Fail(Path.IsPathRooted(cmd.ExecutablePath)
                    ? $"Importer executable not found: {cmd.ExecutablePath}"
                    : EngineTools.MissingToolMessage(cmd.ExecutablePath)); // EngineTools.ResolveTool が解決できなかった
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

        // インプロセス(native DLL)コマンドの実行。生成物の有無判定は exe 版と同じ。
        private static AssetImportResult RunInProcessCommand(ExternalImportCommand cmd)
        {
            AssetImportResult result;
            try
            {
                result = cmd.InProcessRun!();
            }
            catch (Exception ex)
            {
                return AssetImportResult.Fail($"Importer threw: {ex.Message}");
            }
            if (!result.Success)
            {
                return result;
            }
            if (!HasProducedAssets(cmd.OutputDirectory))
            {
                return AssetImportResult.Fail($"Importer produced no assets in: {cmd.OutputDirectory}");
            }
            return AssetImportResult.Ok(Array.Empty<Asset>());
        }

        private static AssetImportResult RunExternal(ExternalImportCommand cmd)
        {
            if (cmd.InProcessRun != null)
            {
                return RunInProcessCommand(cmd);
            }
            if (!File.Exists(cmd.ExecutablePath))
            {
                return AssetImportResult.Fail(Path.IsPathRooted(cmd.ExecutablePath)
                    ? $"Importer executable not found: {cmd.ExecutablePath}"
                    : EngineTools.MissingToolMessage(cmd.ExecutablePath)); // EngineTools.ResolveTool が解決できなかった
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

        // 成果物判定: .znasset(skeleton/clip 等)または scene.json(geometry artifact 構成)。
        // メッシュは artifact(manifest 記述の一時ファイル)になったため *.znasset 必須をやめた。
        private static bool HasProducedAssets(string outputDirectory) =>
            Directory.Exists(outputDirectory)
            && (Directory.EnumerateFiles(outputDirectory, "*" + AssetFile.Extension).Any()
                || File.Exists(Path.Combine(outputDirectory, FbxSceneManifest.FileName)));

        /// <summary>
        /// 外部インポータの生成物(出力ディレクトリの *.znasset)をすべて対象フォルダへ採用し、
        /// 最初に採用した仮想パスを返す(0 件なら null)。ファイル名はツールが決めた名前(FBX ノード名等)を使う。
        /// 対象フォルダに<b>同名の native-opaque アセット</b>(ツール産=C# で編集されない)が既にあれば、
        /// 「name 2」の重複を作らず<b>既存 AssetId を引き継いでバイト上書き</b>する(再インポートの正道。
        /// 参照は同じ GUID のまま生き続ける)。tagged payload(C# 系=編集され得る)は
        /// 上書きせず従来どおり衝突リネームへ落とす。
        /// 一時ディレクトリは後始末する(best-effort)。
        /// </summary>
        private string? AdoptProducedAssets(string outputDirectory, string targetFolderVirtual,
            Dictionary<string, string>? adoptedByFileName = null, bool deleteOutputDirectory = true,
            string? sourcePath = null, object? options = null)
        {
            string? firstVirtual = null;
            // Skeleton/AnimClip 関係の索引記録に使うため、呼び出し側が要らなくても採用表は常に作る。
            Dictionary<string, string> adopted = adoptedByFileName ?? new(StringComparer.OrdinalIgnoreCase);
            Dictionary<string, (string VirtualPath, string RealPath, AssetFileHeader Header)> overwritable =
                BuildNativeOverwriteIndex(targetFolderVirtual);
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
                    string producedName = Path.GetFileName(produced);
                    // TryWriteAsset と同じサニタイズ後の名前で既存と突き合わせる(ツール出力の
                    // 空白等は採用時に除去されるため、既存側のファイル名はサニタイズ済み)。
                    string stem = Path.GetFileNameWithoutExtension(AssetNaming.SanitizeFileName(producedName));
                    if (overwritable.TryGetValue(stem, out (string VirtualPath, string RealPath, AssetFileHeader Header) existing)
                        && AssetFile.TryReadHeader(produced, out AssetFileHeader producedHeader)
                        && producedHeader.AssetTypeId == existing.Header.AssetTypeId)
                    {
                        PatchAssetGuid(bytes, existing.Header.AssetId);
                        try
                        {
                            File.WriteAllBytes(existing.RealPath, bytes);
                        }
                        catch (IOException)
                        {
                            continue;
                        }
                        StampImportSource(existing.RealPath, sourcePath, options); // ツール出力は封筒に記録を持たない
                        firstVirtual ??= existing.VirtualPath;
                        adopted.TryAdd(producedName, existing.VirtualPath);
                        continue;
                    }
                    if (_content.TryWriteAsset(targetFolderVirtual, producedName, bytes, out string virtualPath))
                    {
                        if (_mount.TryResolve(virtualPath, out string writtenReal))
                        {
                            StampImportSource(writtenReal, sourcePath, options); // ツール出力は封筒に記録を持たない
                        }
                        firstVirtual ??= virtualPath;
                        adopted.TryAdd(producedName, virtualPath);
                    }
                }
                // Skeleton/AnimClip はツールが authoring artifact(scene.json の skeleton/clips)で出す。
                // C# source(bulk 付き .znasset)に包んで採用する(同名既存は merge。メッシュの composer と同じ契約)。
                AdoptAnimationArtifacts(outputDirectory, targetFolderVirtual, adopted, sourcePath, options, ref firstVirtual);
            }
            finally
            {
                if (deleteOutputDirectory)
                {
                    try { Directory.Delete(outputDirectory, recursive: true); } catch (IOException) { }
                }
            }
            return firstVirtual;
        }

        /// <summary>
        /// scene.json が指す Skeleton/AnimClip の authoring artifact('ZSKA' / 'ZANA')を source アセットへ包んで採用する。
        /// 同名(stem)の既存 .znasset(source 形式 / 旧 product 直置き)は <see cref="ISceneAnimationComposer.MergeReimport"/>
        /// (identity・編集プロパティ維持・旧形式は移行)、無ければ新規採番で書く。クリップには同ソースの骨格を結ぶ。
        /// adopted には artifact ファイル名 → 仮想パスを積む(pipeline の node.Skeleton 解決のキー)。
        /// composer 無し(ヘッドレス/テスト)・マニフェスト無し・骨格無しは何もしない。戻り値 = (merge 数, 新規数)。
        /// </summary>
        private (int Overwritten, int AdoptedNew) AdoptAnimationArtifacts(string outputDirectory, string targetFolderVirtual,
            Dictionary<string, string> adopted, string? sourcePath, object? options, ref string? firstVirtual)
        {
            if (_animationComposer == null)
            {
                return (0, 0);
            }
            FbxSceneManifest? manifest = FbxSceneManifest.TryLoad(Path.Combine(outputDirectory, FbxSceneManifest.FileName));
            if (manifest == null || string.IsNullOrEmpty(manifest.Skeleton))
            {
                return (0, 0);
            }
            string? editorMetadata = string.IsNullOrEmpty(sourcePath) ? null : AssetImportInfo.SerializeStamped(sourcePath, options, _roots);
            int overwritten = 0, adoptedNew = 0;
            AssetId skeletonId = default;
            if (TryAdoptAnimationArtifact(outputDirectory, manifest.Skeleton, SceneAnimationKind.Skeleton, targetFolderVirtual,
                    editorMetadata, default, adopted, out string skeletonVirtual, out bool skeletonNew))
            {
                firstVirtual ??= skeletonVirtual;
                if (skeletonNew) { adoptedNew++; } else { overwritten++; }
                if (_mount.TryResolve(skeletonVirtual, out string skeletonReal)
                    && AssetFile.TryReadHeader(skeletonReal, out AssetFileHeader skeletonHeader))
                {
                    skeletonId = skeletonHeader.AssetId;
                }
            }
            foreach (FbxSceneClip clip in manifest.Clips)
            {
                if (TryAdoptAnimationArtifact(outputDirectory, clip.File, SceneAnimationKind.Clip, targetFolderVirtual,
                        editorMetadata, skeletonId, adopted, out string clipVirtual, out bool clipNew))
                {
                    firstVirtual ??= clipVirtual;
                    if (clipNew) { adoptedNew++; } else { overwritten++; }
                }
            }
            return (overwritten, adoptedNew);
        }

        private bool TryAdoptAnimationArtifact(string outputDirectory, string artifactFile, SceneAnimationKind kind,
            string targetFolderVirtual, string? editorMetadata, AssetId skeleton, Dictionary<string, string> adopted,
            out string virtualPath, out bool isNew)
        {
            virtualPath = string.Empty;
            isNew = false;
            string artifactPath = Path.Combine(outputDirectory, artifactFile);
            if (string.IsNullOrEmpty(artifactFile) || !File.Exists(artifactPath) || _animationComposer == null)
            {
                return false;
            }
            byte[] artifact;
            try
            {
                artifact = File.ReadAllBytes(artifactPath);
            }
            catch (IOException)
            {
                return false;
            }
            // アセット名 = artifact の stem(TryWriteAsset と同じサニタイズ)。同名既存があれば merge。
            string stem = Path.GetFileNameWithoutExtension(AssetNaming.SanitizeFileName(Path.GetFileName(artifactFile)));
            string assetFileName = stem + AssetFile.Extension;
            if (_content.FolderExists(targetFolderVirtual))
            {
                foreach (string existingVirtual in _content.EnumerateFiles(targetFolderVirtual))
                {
                    string tail = existingVirtual[(existingVirtual.LastIndexOf('/') + 1)..];
                    if (!string.Equals(tail, assetFileName, StringComparison.OrdinalIgnoreCase)
                        || !_mount.TryResolve(existingVirtual, out string existingReal) || string.IsNullOrEmpty(existingReal)
                        || !File.Exists(existingReal) || !AssetFile.TryReadHeader(existingReal, out AssetFileHeader existingHeader))
                    {
                        continue;
                    }
                    if (existingHeader.AssetTypeId != _animationComposer.TypeIdOf(kind))
                    {
                        break; // 同名でも型が違えば別物 = 衝突リネームで新規採用(誤破壊防止)
                    }
                    if (!_animationComposer.MergeReimport(kind, existingReal, artifact, editorMetadata, skeleton))
                    {
                        return false;
                    }
                    virtualPath = existingVirtual;
                    adopted.TryAdd(artifactFile, existingVirtual);
                    return true;
                }
            }
            byte[]? wrapped = _animationComposer.Compose(kind, artifact, stem, AssetId.New(), editorMetadata, skeleton);
            if (wrapped == null || !_content.TryWriteAsset(targetFolderVirtual, assetFileName, wrapped, out virtualPath))
            {
                return false;
            }
            isNew = true;
            adopted.TryAdd(artifactFile, virtualPath);
            return true;
        }

        /// <summary>
        /// 対象フォルダの native-opaque(ツール産)アセットの「stem → 実体」表。
        /// tagged payload(C# 系)は編集されている可能性があるため含めない=上書き対象外。
        /// </summary>
        private Dictionary<string, (string VirtualPath, string RealPath, AssetFileHeader Header)>
            BuildNativeOverwriteIndex(string targetFolderVirtual)
        {
            var map = new Dictionary<string, (string, string, AssetFileHeader)>(StringComparer.OrdinalIgnoreCase);
            if (!_content.FolderExists(targetFolderVirtual))
            {
                return map;
            }
            foreach (string virtualPath in _content.EnumerateFiles(targetFolderVirtual))
            {
                if (!virtualPath.EndsWith(AssetFile.Extension, StringComparison.OrdinalIgnoreCase))
                {
                    continue;
                }
                string stem = Path.GetFileNameWithoutExtension(virtualPath[(virtualPath.LastIndexOf('/') + 1)..]);
                if (!_mount.TryResolve(virtualPath, out string real) || string.IsNullOrEmpty(real)
                    || !File.Exists(real) || !AssetFile.TryReadHeader(real, out AssetFileHeader header))
                {
                    continue;
                }
                if (AssetFile.PayloadLooksTagged(real, header))
                {
                    continue;
                }
                map.TryAdd(stem, (virtualPath, real, header));
            }
            return map;
        }

    }
}
