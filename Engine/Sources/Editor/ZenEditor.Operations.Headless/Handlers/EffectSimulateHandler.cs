using System;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Threading.Tasks;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Effect;
using ZenEditor.Effect.Compile;
using ZenEditor.Effect.Modules;
using ZenEditor.Effect.Simulate;
using ZenEditor.Operations;
using ZenEditor.Operations.Contracts;

namespace ZenEditor.Operations.Headless.Handlers
{
    /// <summary>
    /// <c>effect.simulate</c> の headless 実装: cook → ランタイム(Zen-Entry)を画面外のウィンドウで起動し
    /// (<c>--embedded --noeditorlink</c>)、固定 dt で N フレーム回して <c>effect.record</c> の JSON を集計する。
    /// </summary>
    internal sealed class EffectSimulateHandler(IContentMount mount, AssetSerializer serializer, IAssetTypeRegistry types, IAssetRegistry registry)
        : IOperationHandler<EffectSimulateRequest, EffectSimulateResponse>
    {
        public async Task<EffectSimulateResponse> HandleAsync(EffectSimulateRequest request, OperationContext context)
        {
            if (!EditorPaths.HasProject)
            {
                throw new OperationException("effect.simulate requires a project (--project <dir|.znproj>).");
            }
            if (!mount.TryResolve(request.AssetPath, out string real) || string.IsNullOrEmpty(real) || !File.Exists(real))
            {
                throw new OperationException($"Effect asset not found: {request.AssetPath}");
            }
            if (serializer.Read(real) is not EffectAsset effect)
            {
                throw new OperationException($"Not an Effect asset: {request.AssetPath}");
            }
            if (request.Frames < 1 || request.Dt <= 0.0)
            {
                throw new OperationException("--frames must be >= 1 and --dt > 0.", OperationExitCode.InvalidArguments);
            }

            // 1. cook(ランタイムは cook 産物を読む)。
            if (!types.TryGetType(typeof(EffectAsset), out AssetTypeDescriptor descriptor) || descriptor.Cooker == null)
            {
                throw new OperationException("Zen.Effect has no cooker.");
            }
            string cookedDir = EditorPaths.SavedSubDir("Cooked");
            Directory.CreateDirectory(cookedDir);
            string cooked = Path.GetFullPath(Path.Combine(cookedDir, Path.GetFileNameWithoutExtension(real) + ".cooked"));
            AssetCookResult cook = AssetCookDriver.Cook(descriptor.Cooker, new AssetCookContext
            {
                AssetFilePath = real,
                OutputPath = cooked,
                Options = descriptor.Cooker.CreateDefaultOptions(),
                // 参照先 Effect(EffectSystem.md §1-1)をソースから読む。
                DependencyPathResolver = depId =>
                    registry.TryGetAsset(depId, out AssetRecord depRecord)
                    && mount.TryResolve(depRecord.Path, out string depReal) && !string.IsNullOrEmpty(depReal)
                        ? Path.GetFullPath(depReal) : null,
            }, context.Info);
            if (!cook.Success)
            {
                throw new OperationException("Cook failed: " + string.Join("; ", cook.Errors));
            }

            // 2. ランタイムで回す(Effect はワールド原点。統計が届くまでの遅れ分だけ余分に回す)。
            string runtime = FindRuntime() ?? throw new OperationException(
                "Zen-Entry.exe が見つかりません(Engine/binaries/win64/{profile,debug}/)。エンジンをビルドしてください。");
            string recordPath = Path.Combine(Path.GetTempPath(), $"zen_effect_sim_{Guid.NewGuid():N}.json");
            string dt = request.Dt.ToString("R", CultureInfo.InvariantCulture);
            string exec = $"r.Effect.FixedDeltaTime {dt};effect.record {ToForward(recordPath)};effect.spawn {ToForward(cooked)} origin";
            var psi = new ProcessStartInfo
            {
                FileName = runtime,
                WorkingDirectory = Path.GetFullPath(Path.Combine(Path.GetDirectoryName(runtime)!, "..", "..")), // Engine/binaries
                UseShellExecute = false,
                RedirectStandardOutput = true,
                RedirectStandardError = true,
                CreateNoWindow = true,
            };
            psi.ArgumentList.Add($"--project={EditorPaths.ProjectDir}");
            psi.ArgumentList.Add("--noeditorlink");
            psi.ArgumentList.Add("--embedded"); // 画面外にウィンドウを作る
            if (!string.IsNullOrEmpty(request.Level))
            {
                psi.ArgumentList.Add($"--level={request.Level}");
            }
            psi.ArgumentList.Add($"--exec-at=1:{exec}");
            psi.ArgumentList.Add($"--exit-frame={request.Frames + 8}");
            context.Info($"Running {Path.GetFileName(runtime)} for {request.Frames} frames (dt={dt}s)…");

            using Process process = Process.Start(psi) ?? throw new OperationException("Zen-Entry を起動できませんでした。");
            Task<string> stdout = process.StandardOutput.ReadToEndAsync();
            Task<string> stderr = process.StandardError.ReadToEndAsync();
            int timeoutMs = 60_000 + request.Frames * 100;
            if (!process.WaitForExit(timeoutMs))
            {
                try { process.Kill(entireProcessTree: true); } catch { /* best effort */ }
                throw new OperationException($"Zen-Entry が {timeoutMs / 1000} 秒で終わりませんでした。", OperationExitCode.Timeout);
            }
            string log = (await stderr) + (await stdout);
            if (!File.Exists(recordPath))
            {
                string tail = string.Join("\n", log.Split('\n').TakeLast(15));
                throw new OperationException($"統計の JSON が書かれませんでした(exit={process.ExitCode})。ランタイムのログ末尾:\n{tail}");
            }

            // 3. 集計と診断。
            string json = await File.ReadAllTextAsync(recordPath);
            string? raw = null;
            if (!string.IsNullOrEmpty(request.Out))
            {
                raw = Path.GetFullPath(request.Out);
                File.Copy(recordPath, raw, overwrite: true);
            }
            try { File.Delete(recordPath); } catch { /* best effort */ }

            // 統計の並び = cook の並び(参照から展開した Part を含む)。名前と合成した bounds を解析で求める(シェーダは通さない)。
            EffectCompileResult layout = new EffectCompiler(EffectModuleLibrary.Load(null)).Compile(
                effect, Path.GetFileNameWithoutExtension(real), new EffectCompileOptions
                {
                    CompileShaders = false,
                    ResolveReference = EffectReferenceResolvers.FromRegistry(registry, mount, serializer),
                    SelfId = AssetFile.TryReadHeader(real, out AssetFileHeader header) ? header.AssetId : AssetId.Empty,
                });
            EffectSimulationReport report = EffectSimulationReport.Analyze(
                json, effect, hasSceneDepth: !string.IsNullOrEmpty(request.Level), layout: layout);
            string? PartName(Guid? id) => id == null ? null : effect.Parts.FirstOrDefault(p => p.Id == id)?.Name;
            var diagnostics = report.Diagnostics.Select(d => new EffectDiagnosticInfo(
                d.Severity.ToString(), d.Message, d.Code, d.File, d.Line, d.Column, PartName(d.Part), null, d.Hint)).ToArray();
            foreach (EffectDiagnostic d in report.Diagnostics)
            {
                switch (d.Severity)
                {
                    case EffectDiagnosticSeverity.Error: context.Error(d.Describe()); break;
                    case EffectDiagnosticSeverity.Warning: context.Warning(d.Describe()); break;
                    default: context.Info(d.Describe()); break;
                }
            }
            static double[]? V(ZenEditor.Mathematics.Vector3? v) => v is { } x ? new double[] { x.X, x.Y, x.Z } : null;
            return new EffectSimulateResponse(
                request.AssetPath,
                !report.HasErrors,
                report.Samples,
                report.SimulatedSeconds,
                report.Parts.Select(p => new EffectSimulatePartSummary(p.Index, p.Capacity, p.MaxAlive, p.FinalAlive,
                    p.TotalSpawned, p.NanParticles, p.FramesAtCapacity, V(p.BoundsMin), V(p.BoundsMax))).ToArray(),
                report.Channels.Select(c => new EffectSimulateChannelSummary(c.Index, c.Written, c.Overflow, c.DroppedByGeneration)).ToArray(),
                diagnostics,
                raw);
        }

        private static string ToForward(string path) => path.Replace('\\', '/');

        /// <summary>Engine/binaries/win64/{profile,debug,retail}/Zen-Entry.exe のうち最新のもの。</summary>
        private static string? FindRuntime()
        {
            foreach (string start in new[] { AppContext.BaseDirectory, Directory.GetCurrentDirectory(), EditorPaths.EngineDir })
            {
                if (string.IsNullOrEmpty(start))
                {
                    continue;
                }
                for (DirectoryInfo? dir = new(start); dir != null; dir = dir.Parent)
                {
                    string win64 = Path.Combine(dir.FullName, "Engine", "binaries", "win64");
                    if (!Directory.Exists(win64))
                    {
                        win64 = Path.Combine(dir.FullName, "binaries", "win64");
                    }
                    if (!Directory.Exists(win64))
                    {
                        continue;
                    }
                    string? newest = new[] { "profile", "debug", "retail" }
                        .Select(c => Path.Combine(win64, c, "Zen-Entry.exe"))
                        .Where(File.Exists)
                        .OrderByDescending(File.GetLastWriteTimeUtc)
                        .FirstOrDefault();
                    if (newest != null)
                    {
                        return newest;
                    }
                }
            }
            return null;
        }
    }
}
