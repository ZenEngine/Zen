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

            int closureCooked = 0;
            int closureSkipped = 0;
            if (request.Closure)
            {
                if (!request.Runtime)
                {
                    context.Info("--closure without --runtime: closure outputs go to the runtime layout regardless.");
                }
                CookClosure(outFile, context, ref closureCooked, ref closureSkipped);
            }

            long size = File.Exists(outFile) ? new FileInfo(outFile).Length : 0;
            return Task.FromResult(new CookResponse(virtualPath, outFile, size, closureCooked, closureSkipped));
        }

        private static string RuntimeCookedDirectory()
        {
            if (!EditorPaths.HasProject)
            {
                throw new OperationException("--runtime requires a project (--project <dir|.znproj>).");
            }
            return Path.Combine(EditorPaths.IntermediateDir, "Cooked");
        }

        private IAssetCooker ResolveCooker(uint assetTypeId, out Type type)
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
        {
            var cookContext = new AssetCookContext
            {
                AssetFilePath = sourcePath,
                OutputPath = outputPath,
                Options = cooker.CreateDefaultOptions(),
                DependencyPathResolver = depId =>
                    registry.TryGetAsset(depId, out AssetRecord depRecord)
                    && mount.TryResolve(depRecord.Path, out string depReal) && !string.IsNullOrEmpty(depReal)
                        ? Path.GetFullPath(depReal) : null,
            };
            return AssetCookDriver.Cook(cooker, cookContext, context.Info);
        }

        /// <summary>産物ヘッダの Hard import を幅優先で辿り、cooked を読む型を焼く(既に新しければスキップ)。</summary>
        private void CookClosure(string rootOutput, OperationContext context, ref int cooked, ref int skipped)
        {
            string outDir = RuntimeCookedDirectory();
            var visited = new HashSet<AssetId>();
            var queue = new Queue<string>();
            queue.Enqueue(rootOutput);
            while (queue.Count > 0)
            {
                string productPath = queue.Dequeue();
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
                        context.Info($"[closure] unresolved import {import.Id} (skipped)");
                        continue;
                    }
                    if (!types.TryGetTypeByWireId(sourceHeader.AssetTypeId, out Type? depType) || depType == null
                        || !types.TryGetType(depType, out AssetTypeDescriptor depDescriptor)
                        || depDescriptor.Cooker == null || !depDescriptor.RuntimeUsesCookedOutput)
                    {
                        continue; // source=runtime 兼用の型(mesh 等)は cook 不要。スタンドアロンは source を読む
                    }
                    string outFile = Path.Combine(outDir, import.Id.ToString() + AssetFile.Extension);
                    if (File.Exists(outFile) && File.GetLastWriteTimeUtc(outFile) >= File.GetLastWriteTimeUtc(sourceReal))
                    {
                        skipped++;
                        queue.Enqueue(outFile); // 既存産物の import も辿る
                        continue;
                    }
                    AssetCookResult result = CookOne(depDescriptor.Cooker, sourceReal, outFile, context);
                    if (!result.Success)
                    {
                        throw new OperationException($"Cook failed for {record.Path}: " + string.Join("; ", result.Errors));
                    }
                    cooked++;
                    queue.Enqueue(outFile);
                }
            }
        }
    }
}
