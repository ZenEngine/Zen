using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Threading.Tasks;
using ZenEditor.Core.Assets;
using ZenEditor.Effect;
using ZenEditor.Effect.Compile;
using ZenEditor.Effect.Modules;
using ZenEditor.Effect.Text;
using ZenEditor.Operations;
using ZenEditor.Operations.Contracts;

namespace ZenEditor.CLI.Handlers
{
    /// <summary><c>effect.dump</c> の headless 実装。</summary>
    internal sealed class EffectDumpHandler(IContentMount mount, AssetSerializer serializer)
        : IOperationHandler<EffectDumpRequest, EffectDumpResponse>
    {
        public Task<EffectDumpResponse> HandleAsync(EffectDumpRequest request, OperationContext context)
        {
            (EffectAsset effect, _, _) = EffectAssetFiles.Read(mount, serializer, request.AssetPath);
            string text = EffectToml.Write(effect, EffectModuleLibrary.Load(null));
            if (!string.IsNullOrEmpty(request.Out))
            {
                string path = Path.GetFullPath(request.Out);
                File.WriteAllText(path, text);
                return Task.FromResult(new EffectDumpResponse(request.AssetPath, null, path));
            }
            return Task.FromResult(new EffectDumpResponse(request.AssetPath, text, null));
        }
    }

    /// <summary><c>effect.apply</c> の headless 実装(読む → 検査 → エラーが無ければ書く)。</summary>
    internal sealed class EffectApplyHandler(IContentMount mount, AssetSerializer serializer, IAssetRegistry registry)
        : IOperationHandler<EffectApplyRequest, EffectApplyResponse>
    {
        public Task<EffectApplyResponse> HandleAsync(EffectApplyRequest request, OperationContext context)
        {
            (EffectAsset effect, string real, AssetFileHeader header) = EffectAssetFiles.Read(mount, serializer, request.AssetPath);
            if (!File.Exists(request.TomlFile))
            {
                throw new OperationException($"TOML file not found: {request.TomlFile}", OperationExitCode.InvalidArguments);
            }

            var diagnostics = new List<EffectDiagnostic>();
            EffectAsset? parsed = EffectToml.Read(File.ReadAllText(request.TomlFile), diagnostics);
            if (parsed != null)
            {
                var compiler = new EffectCompiler(EffectModuleLibrary.Load(null));
                EffectCompileResult result = compiler.Compile(
                    parsed, Path.GetFileNameWithoutExtension(real), new EffectCompileOptions
                    {
                        CompileShaders = !request.NoShader,
                        ResolveReference = EffectReferenceResolvers.FromRegistry(registry, mount, serializer),
                        SelfId = header.AssetId,
                    });
                diagnostics.AddRange(result.Diagnostics);
            }
            EffectDiagnosticInfo[] infos = EffectAssetFiles.Report(diagnostics, parsed ?? effect, context);
            int errors = diagnostics.Count(d => d.Severity == EffectDiagnosticSeverity.Error);
            int warnings = diagnostics.Count(d => d.Severity == EffectDiagnosticSeverity.Warning);

            bool write = parsed != null && (errors == 0 || request.Force);
            if (write)
            {
                EffectToml.CopyInto(parsed!, effect);
                File.WriteAllBytes(real, serializer.Write(effect, header.AssetId, header.EditorMetadata));
            }
            return Task.FromResult(new EffectApplyResponse(request.AssetPath, write, errors, warnings, infos));
        }
    }

    internal static class EffectAssetFiles
    {
        public static (EffectAsset Effect, string RealPath, AssetFileHeader Header) Read(IContentMount mount, AssetSerializer serializer, string assetPath)
        {
            if (!mount.TryResolve(assetPath, out string real) || string.IsNullOrEmpty(real) || !File.Exists(real)
                || !AssetFile.TryReadHeader(real, out AssetFileHeader header))
            {
                throw new OperationException($"Effect asset not found: {assetPath}");
            }
            if (serializer.Read(real) is not EffectAsset effect)
            {
                throw new OperationException($"Not an Effect asset: {assetPath}");
            }
            return (effect, real, header);
        }

        /// <summary>診断を応答の形にし、エラーと警告を CLI へも流す(effect.compile と同じ見せ方)。</summary>
        public static EffectDiagnosticInfo[] Report(IReadOnlyList<EffectDiagnostic> diagnostics, EffectAsset effect, OperationContext context)
        {
            string? PartName(Guid? id) => id == null ? null : effect.Parts.FirstOrDefault(p => p.Id == id)?.Name;
            string? ModuleName(Guid? id) => id == null
                ? null
                : effect.Parts.SelectMany(p => p.Behavior).FirstOrDefault(m => m.Id == id) is { } m ? $"{m.Module} ({m.Id})" : null;
            foreach (EffectDiagnostic d in diagnostics)
            {
                switch (d.Severity)
                {
                    case EffectDiagnosticSeverity.Error: context.Error(d.Describe()); break;
                    case EffectDiagnosticSeverity.Warning: context.Warning(d.Describe()); break;
                }
            }
            return diagnostics.Select(d => new EffectDiagnosticInfo(
                d.Severity.ToString(), d.Message, d.Code, d.File, d.Line, d.Column, PartName(d.Part), ModuleName(d.ModuleInstance), d.Hint)).ToArray();
        }
    }
}
