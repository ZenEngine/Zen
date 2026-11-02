using System;
using System.Collections.Generic;
using System.IO;
using System.Threading.Tasks;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Operations;
using ZenEditor.Operations.Contracts;

namespace ZenEditor.Operations.Headless.Handlers
{
    /// <summary>
    /// <c>cook</c> の headless 実装。出力先(命名/配置)はここが決め、in-proc/外部 cooker を共通ドライバで駆動する。
    /// <list type="bullet">
    /// <item>既定: <c>&lt;Saved&gt;/Cooked/&lt;name&gt;.cooked</c>(人間向け。1 アセット)</item>
    /// <item><c>--runtime</c>: <c>&lt;Project&gt;/Intermediate/Cooked/&lt;guid&gt;.znasset</c>(エディタの cook-on-resolve と同じ配置
    /// = <c>Zen-Entry --level</c> のスタンドアロン起動が読む場所)</item>
    /// <item><c>--closure</c>: 産物ヘッダの Hard import を辿り、cooked を読む型(RuntimeUsesCookedOutput)を推移的に焼く。
    /// 産物がソースより新しければスキップ(簡易鮮度。厳密なマニフェスト照合はエディタ側の cook-on-resolve)</item>
    /// </list>
    /// <c>--runtime</c> ではプロジェクト設定(ゲーム。<c>Config/Game.toml</c>)も毎回焼く(固定 id。スタンドアロン起動が読む。
    /// 参照する既定の Experience は閉包の起点に入る。Docs/Design/GameFramework.md §3)。
    /// </summary>
    internal sealed class CookHandler(IContentMount mount, IAssetTypeRegistry types, IAssetRegistry registry)
        : IOperationHandler<CookRequest, CookResponse>
    {
        public Task<CookResponse> HandleAsync(CookRequest request, OperationContext context)
        {
            string virtualPath = request.AssetPath;
            if (!mount.TryResolve(virtualPath, out string real) || string.IsNullOrEmpty(real) || !File.Exists(real))
            {
                throw new OperationException($"Asset not found: {virtualPath}");
            }
            if (!AssetFile.TryReadHeader(real, out AssetFileHeader header))
            {
                throw new OperationException($"Not a Zen asset file: {real}");
            }
            IAssetCooker cooker = ResolveCooker(header.AssetTypeId, out Type type);

            // ランタイム向けの cook(スタンドアロン起動が読む配置・閉包)は、型ごとの「プロジェクト内の数の上限」を先に確かめる
            // (ランタイムが固定の枠で持つ型。超えたまま進むと、実行時に初めて枠切れが分かる)。
            if (request.Runtime || request.Closure)
            {
                IReadOnlyList<string> limitErrors = AssetProjectLimits.Validate(registry, types);
                if (limitErrors.Count > 0)
                {
                    throw new OperationException("Cook failed: " + string.Join("; ", limitErrors));
                }
            }

            string outDir = request.Runtime
                ? RuntimeCookedDirectory()
                : request.Out ?? EditorPaths.SavedSubDir("Cooked");
            Directory.CreateDirectory(outDir);
            string outFile = request.Runtime
                ? Path.Combine(outDir, header.AssetId.ToString() + AssetFile.Extension)
                : Path.Combine(outDir, Path.GetFileNameWithoutExtension(real) + ".cooked");

            CookServiceResult cook = CookOne(header.AssetId, cooker, real, outFile, context.Info);
            if (!cook.Success)
            {
                throw new OperationException("Cook failed: " + string.Join("; ", cook.Errors));
            }
            if (cook.Reuse != CookReuse.Cooked)
            {
                context.Info($"[cook] {virtualPath}: up to date ({cook.Reuse})");
            }

            var closureRoots = new List<string> { outFile };
            if (request.Runtime)
            {
                closureRoots.Add(CookProjectSettings(outDir, context));
            }

            int closureCooked = 0;
            int closureSkipped = 0;
            if (request.Closure)
            {
                if (!request.Runtime)
                {
                    context.Info("--closure without --runtime: closure outputs go to the runtime layout regardless.");
                }
                CookClosure(closureRoots, context, ref closureCooked, ref closureSkipped);
            }

            if (request.Runtime)
            {
                WriteCookRunRecord(outDir, virtualPath, closureCooked, closureSkipped, context);
            }
            long size = File.Exists(outFile) ? new FileInfo(outFile).Length : 0;
            return Task.FromResult(new CookResponse(virtualPath, outFile, size, closureCooked, closureSkipped));
        }

        /// <summary>
        /// ランタイム向け cook の記録 <c>CookRun.json</c> を cooked ディレクトリへ書く(実験条件とビルド情報。MeshletCookQuality.md §51.12)。
        /// 条件 = コマンド行・cook のキャッシュ置き場・cook 用ツールの構成・メッシュレット cook の変種、ビルド情報 = cook ツールのソース閉包スタンプ・
        /// リポジトリの HEAD(.git から読めたときだけ)。失敗しても cook は失敗にしない(警告を出す)。
        /// </summary>
        private static void WriteCookRunRecord(string cookedDirectory, string rootAsset, int closureCooked, int closureSkipped, OperationContext context)
        {
            try
            {
                var record = new Dictionary<string, object?>
                {
                    ["utc"] = DateTime.UtcNow.ToString("o"),
                    ["commandLine"] = Environment.GetCommandLineArgs(),
                    ["project"] = EditorPaths.ProjectDir,
                    ["cookCacheDir"] = EditorPaths.CookCacheDir,
                    ["cookedDir"] = cookedDirectory,
                    ["cookToolsConfiguration"] = EngineTools.CookToolsConfiguration.ToString(),
                    ["meshletVariant"] = EngineTools.MeshletCookVariant,
                    ["meshCookToolStamp"] = EngineTools.ToolSourceStamp("Zen-MeshCookHost.dll"),
                    ["gitHead"] = TryReadGitHead(EditorPaths.EngineDir),
                    ["rootAsset"] = rootAsset,
                    ["closureCooked"] = closureCooked,
                    ["closureSkipped"] = closureSkipped,
                };
                string json = System.Text.Json.JsonSerializer.Serialize(record, new System.Text.Json.JsonSerializerOptions { WriteIndented = true });
                File.WriteAllText(Path.Combine(cookedDirectory, "CookRun.json"), json, new System.Text.UTF8Encoding(false));
            }
            catch (Exception e) when (e is IOException or UnauthorizedAccessException)
            {
                context.Warning($"CookRun.json could not be written: {e.Message}");
            }
        }

        /// <summary>
        /// 起点(Engine のディレクトリ。zen.exe では実行ファイルの場所)から上へ辿って最初に見つかった <c>.git/HEAD</c> を読み、参照なら参照先のハッシュへ解決する。
        /// 見つからない・読めなければ null(配布物では無い)。
        /// </summary>
        private static string? TryReadGitHead(string engineDir)
        {
            try
            {
                string? repo = engineDir.TrimEnd(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar);
                string? headFile = null;
                for (int depth = 0; repo != null && depth < 8; ++depth)
                {
                    string candidate = Path.Combine(repo, ".git", "HEAD");
                    if (File.Exists(candidate))
                    {
                        headFile = candidate;
                        break;
                    }
                    repo = Path.GetDirectoryName(repo);
                }
                if (headFile == null || repo == null)
                {
                    return null;
                }
                string head = File.ReadAllText(headFile).Trim();
                const string refPrefix = "ref: ";
                if (!head.StartsWith(refPrefix, StringComparison.Ordinal))
                {
                    return head;
                }
                string reference = head[refPrefix.Length..];
                string refFile = Path.Combine(repo, ".git", reference.Replace('/', Path.DirectorySeparatorChar));
                string hash = File.Exists(refFile) ? File.ReadAllText(refFile).Trim() : "(unresolved)";
                return reference + " " + hash;
            }
            catch (Exception e) when (e is IOException or UnauthorizedAccessException)
            {
                return null;
            }
        }

        /// <summary>プロジェクト設定(ゲーム)を読み、cooked ディレクトリへ固定 id で書く。戻り値 = 書いたファイル。</summary>
        private static string CookProjectSettings(string cookedDirectory, OperationContext context)
        {
            // 読むのはプロジェクト単位の層だけ(User 層は PerProject の設定に関与しない。ConfigService の規約)。
            var config = new ZenEditor.Settings.ConfigService(
                Path.Combine(EditorPaths.SavedDir, "UserEditor.toml"), projectConfigDir: EditorPaths.ConfigDir);
            (string path, ZenEditor.ScriptData.GameProjectSettings settings, ZenEditor.ScriptData.CollisionProjectSettings collision) =
                ZenEditor.ScriptData.Cook.ProjectSettingsCook.WriteFromConfig(config, cookedDirectory);
            context.Info($"project settings: experience={settings.DefaultExperience.Value} rules='{settings.DefaultGameRules}' "
                + $"collision channels={collision.Channels.Count} presets={collision.Presets.Count} -> {path}");
            return path;
        }

        private static string RuntimeCookedDirectory()
        {
            if (!EditorPaths.HasProject)
            {
                throw new OperationException("--runtime requires a project (--project <dir|.znproj>).");
            }
            return Path.Combine(EditorPaths.CookCacheDir, "Cooked");
        }

        private IAssetCooker ResolveCooker(AssetTypeId assetTypeId, out Type type)
        {
            if (!types.TryGetTypeByWireId(assetTypeId, out Type? resolved) || resolved == null)
            {
                throw new OperationException($"Asset type (id={assetTypeId}) is not registered.");
            }
            type = resolved;
            if (!types.TryGetType(type, out AssetTypeDescriptor descriptor) || descriptor.Cooker == null)
            {
                string hint = File.Exists(EditorPaths.ReflectionSchemaFile)
                    ? string.Empty
                    : $" (reflection schema not found: {EditorPaths.ReflectionSchemaFile}; run Zen-Entry.exe --run=SchemaDump --out=\"{EditorPaths.ReflectionSchemaFile}\")";
                throw new OperationException($"Asset type '{type.Name}' has no cooker.{hint}");
            }
            return descriptor.Cooker;
        }

        /// <summary>依存鍵 ⇔ 実パス(エディタの cook-on-resolve と同じ locator = 同じ鍵・同じ鮮度判定)。</summary>
        private CookDependencyLocator MakeLocator() => CookDependencyLocator.FromEditorPaths(mount, registry);

        private CookService? _cookService;

        /// <summary>
        /// cook の手順は Core の <see cref="CookService"/>(エディタの cook-on-resolve と同じ 1 本): 記録の照合 → 派生キャッシュ →
        /// temp へ cook → 検証 → atomic 公開 → 記録。CLI が最終パスへ直接書くことはない。同じ出力へのエディタとの同時書き込みは
        /// プロセス横断のロックで直列化される。
        /// </summary>
        private CookServiceResult CookOne(AssetId id, IAssetCooker cooker, string sourcePath, string outputPath, Action<string> log)
        {
            _cookService ??= new CookService(MakeLocator);
            return _cookService.EnsureCooked(id, sourcePath, cooker, cooker.CreateDefaultOptions(), outputPath, log);
        }

        /// <summary>
        /// 産物ヘッダの Hard import を幅優先で辿り、cooked を読む型を焼く(既に新しければスキップ)。
        /// 同じ深さの依存(= 互いに独立)は 1 つの波としてまとめ、波の中を並列に cook する。
        /// cooker はスレッドセーフ契約(in-proc は呼び出しごとの状態のみ・native は再入可能・外部ツールは別プロセス)。
        /// 同じアセットが複数の親から参照される場合は visited で 1 回に畳むので、同じ出力へ同時に書くことはない。
        /// </summary>
        private void CookClosure(IEnumerable<string> rootOutputs, OperationContext context, ref int cooked, ref int skipped)
        {
            string outDir = RuntimeCookedDirectory();
            var visited = new HashSet<AssetId>();
            var wave = new List<string>(rootOutputs);
            var infoLock = new object();
            void Info(string message) { lock (infoLock) { context.Info(message); } }

            while (wave.Count > 0)
            {
                // 1) この波の産物が参照する未訪問の依存を集める(直列。visited は単一スレッドで更新する)。
                var jobs = new List<(AssetId Id, IAssetCooker Cooker, string Source, string Output, string Path)>();
                var next = new List<string>();
                foreach (string productPath in wave)
                {
                    if (!AssetFile.TryReadHeader(productPath, out AssetFileHeader product))
                    {
                        continue;
                    }
                    foreach (AssetImport import in product.Imports)
                    {
                        // Hard と、使われ方が宣言された Soft(ランタイムが依存解決の時点で先読みする = cook 済みでなければならない)。
                        // Streaming(World Partition のセルだけが使う資産)も辿る: 実行時にセルの準備で読む = cook 済みでなければならない。
                        bool followed = import.Kind == AssetRefKind.Hard || import.Kind == AssetRefKind.Streaming
                            || (import.Kind == AssetRefKind.Soft && import.Usage != AssetRefUsage.None);
                        if (!followed || !visited.Add(import.Id))
                        {
                            continue;
                        }
                        if (!registry.TryGetAsset(import.Id, out AssetRecord record)
                            || !mount.TryResolve(record.Path, out string sourceReal) || !File.Exists(sourceReal)
                            || !AssetFile.TryReadHeader(sourceReal, out AssetFileHeader sourceHeader))
                        {
                            Info($"[closure] unresolved import {import.Id} (skipped)");
                            continue;
                        }
                        if (!types.TryGetTypeByWireId(sourceHeader.AssetTypeId, out Type? depType) || depType == null
                            || !types.TryGetType(depType, out AssetTypeDescriptor depDescriptor)
                            || depDescriptor.Cooker == null || !depDescriptor.RuntimeUsesCookedOutput)
                        {
                            continue; // source=runtime 兼用の型(mesh 等)は cook 不要。スタンドアロンは source を読む
                        }
                        string outFile = Path.Combine(outDir, import.Id.ToString() + AssetFile.Extension);
                        // 鮮度判定は CookService の中(記録の照合 = ソース内容+cooker+product レイアウト版+記録済み依存
                        // +記録と product の一致)。ファイル時刻は見ない: コピー/チェックアウトで時刻が揃うと旧形式の
                        // cooked が「最新」に化け、ランタイムが読めないまま closure が素通りする(2026-09-20 の T_Sine)。
                        jobs.Add((import.Id, depDescriptor.Cooker, sourceReal, outFile, record.Path));
                    }
                }

                // 2) 波の中を並列に解決する(新鮮なら何もしない/派生キャッシュ/cook)。失敗は最初の 1 件で全体を止める。
                if (jobs.Count > 0)
                {
                    var failures = new System.Collections.Concurrent.ConcurrentQueue<string>();
                    int waveCooked = 0;
                    int waveSkipped = 0;
                    System.Threading.Tasks.Parallel.ForEach(
                        jobs,
                        new System.Threading.Tasks.ParallelOptions { MaxDegreeOfParallelism = Environment.ProcessorCount },
                        job =>
                        {
                            CookServiceResult result = CookOne(job.Id, job.Cooker, job.Source, job.Output, Info);
                            if (!result.Success)
                            {
                                failures.Enqueue($"Cook failed for {job.Path}: " + string.Join("; ", result.Errors));
                            }
                            else if (result.Reuse == CookReuse.Cooked)
                            {
                                System.Threading.Interlocked.Increment(ref waveCooked);
                            }
                            else
                            {
                                System.Threading.Interlocked.Increment(ref waveSkipped);
                            }
                        });
                    if (failures.TryDequeue(out string? firstFailure))
                    {
                        throw new OperationException(firstFailure);
                    }
                    cooked += waveCooked;
                    skipped += waveSkipped;
                    foreach (var job in jobs)
                    {
                        next.Add(job.Output);
                    }
                }
                wave = next;
            }
        }
    }
}
