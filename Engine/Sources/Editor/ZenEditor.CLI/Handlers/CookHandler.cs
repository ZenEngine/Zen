using System;
using System.Collections.Generic;
using System.IO;
using System.Threading.Tasks;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Operations;
using ZenEditor.Operations.Contracts;

namespace ZenEditor.CLI.Handlers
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

            string outDir = request.Runtime
                ? RuntimeCookedDirectory()
                : request.Out ?? EditorPaths.SavedSubDir("Cooked");
            Directory.CreateDirectory(outDir);
            string outFile = request.Runtime
                ? Path.Combine(outDir, header.AssetId.ToString() + AssetFile.Extension)
                : Path.Combine(outDir, Path.GetFileNameWithoutExtension(real) + ".cooked");

            AssetCookResult cook = CookOne(cooker, real, outFile, context);
            if (!cook.Success)
            {
                throw new OperationException("Cook failed: " + string.Join("; ", cook.Errors));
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

            long size = File.Exists(outFile) ? new FileInfo(outFile).Length : 0;
            return Task.FromResult(new CookResponse(virtualPath, outFile, size, closureCooked, closureSkipped));
        }

        /// <summary>プロジェクト設定(ゲーム)を読み、cooked ディレクトリへ固定 id で書く。戻り値 = 書いたファイル。</summary>
        private static string CookProjectSettings(string cookedDirectory, OperationContext context)
        {
            // 読むのはプロジェクト単位の層だけ(User 層は PerProject の設定に関与しない。ConfigService の規約)。
            var config = new ZenEditor.Settings.ConfigService(
                Path.Combine(EditorPaths.SavedDir, "UserEditor.toml"), projectConfigDir: EditorPaths.ConfigDir);
            ZenEditor.ScriptData.GameProjectSettings settings = config.Load<ZenEditor.ScriptData.GameProjectSettings>();
            ZenEditor.ScriptData.CollisionProjectSettings collision = config.Load<ZenEditor.ScriptData.CollisionProjectSettings>();
            string path = ZenEditor.ScriptData.Cook.ProjectSettingsCook.Write(settings, cookedDirectory, collision);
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
            return Path.Combine(EditorPaths.IntermediateDir, "Cooked");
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

        private AssetCookResult CookOne(IAssetCooker cooker, string sourcePath, string outputPath, OperationContext context)
            => CookOne(cooker, sourcePath, outputPath, context.Info);

        /// <summary>依存鍵 ⇔ 実パス(エディタの cook-on-resolve と同じ locator = 同じ鍵・同じ鮮度判定)。</summary>
        private CookDependencyLocator MakeLocator() => CookDependencyLocator.FromEditorPaths(mount, registry);

        private AssetCookResult CookOne(IAssetCooker cooker, string sourcePath, string outputPath, Action<string> log)
        {
            CookDependencyLocator locator = MakeLocator();
            var cookContext = new AssetCookContext
            {
                AssetFilePath = sourcePath,
                OutputPath = outputPath,
                Options = cooker.CreateDefaultOptions(),
                DependencyPathResolver = locator.ResolveAsset,
                Locator = locator,
            };
            // staticKey は cook の**前**に確定する入力だけで決まる(cook 後に取ると、cook 中のソース書き換えを
            // 「新鮮」と記録してしまう)。
            string staticKey = StaticKeyFor(cooker, sourcePath);
            AssetCookResult result = AssetCookDriver.Cook(cooker, cookContext, log);
            if (result.Success && File.Exists(outputPath))
            {
                // 鮮度の真実 = マニフェスト(エディタの cook-on-resolve と同じ形式・同じキー)。これを書かないと
                // 次の closure 判定もエディタも、この成果物の鮮度を知る手段が無い(古いマニフェストが残ると逆に誤判定する)。
                try
                {
                    CookManifest.Create(staticKey, cookContext.SourceDependencies,
                        CookManifest.HashFileHex(outputPath), result.Warnings).Save(outputPath + CookManifest.Extension);
                }
                catch (IOException e)
                {
                    log($"[cook] manifest save failed for {outputPath}: {e.Message}");
                }
            }
            return result;
        }

        private static string StaticKeyFor(IAssetCooker cooker, string sourcePath)
        {
            uint sourceSchemaVersion = AssetFile.TryReadHeader(sourcePath, out AssetFileHeader sourceHeader)
                ? sourceHeader.SchemaVersion : 0u;
            return CookManifest.BuildStaticKey(cooker, sourcePath, cooker.CreateDefaultOptions(), sourceSchemaVersion);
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
                var jobs = new List<(IAssetCooker Cooker, string Source, string Output, string Path)>();
                var next = new List<string>();
                foreach (string productPath in wave)
                {
                    if (!AssetFile.TryReadHeader(productPath, out AssetFileHeader product))
                    {
                        continue;
                    }
                    foreach (AssetImport import in product.Imports)
                    {
                        if (import.Kind != AssetRefKind.Hard || !visited.Add(import.Id))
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
                        // 鮮度はマニフェスト照合(staticKey = ソース内容+cooker+product レイアウト版、+記録済み依存)。
                        // ファイル時刻は見ない: コピー/チェックアウトで時刻が揃うと旧形式の cooked が「最新」に化け、
                        // ランタイムが version 不一致で読めないまま closure が素通りする(2026-09-20 の T_Sine)。
                        if (CookManifest.IsProductFresh(outFile, StaticKeyFor(depDescriptor.Cooker, sourceReal), MakeLocator()))
                        {
                            skipped++;
                            next.Add(outFile); // 既存産物の import も辿る
                            continue;
                        }
                        jobs.Add((depDescriptor.Cooker, sourceReal, outFile, record.Path));
                    }
                }

                // 2) 波の中を並列に焼く。失敗は最初の 1 件で全体を止める(従来どおり例外)。
                if (jobs.Count > 0)
                {
                    var failures = new System.Collections.Concurrent.ConcurrentQueue<string>();
                    System.Threading.Tasks.Parallel.ForEach(
                        jobs,
                        new System.Threading.Tasks.ParallelOptions { MaxDegreeOfParallelism = Environment.ProcessorCount },
                        job =>
                        {
                            AssetCookResult result = CookOne(job.Cooker, job.Source, job.Output, Info);
                            if (!result.Success)
                            {
                                failures.Enqueue($"Cook failed for {job.Path}: " + string.Join("; ", result.Errors));
                            }
                        });
                    if (failures.TryDequeue(out string? firstFailure))
                    {
                        throw new OperationException(firstFailure);
                    }
                    cooked += jobs.Count;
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
