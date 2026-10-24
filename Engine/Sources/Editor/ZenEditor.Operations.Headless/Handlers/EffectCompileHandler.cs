using System;
using System.IO;
using System.Linq;
using System.Threading.Tasks;
using ZenEditor.Core.Assets;
using ZenEditor.Effect;
using ZenEditor.Effect.Compile;
using ZenEditor.Effect.Modules;
using ZenEditor.Operations;
using ZenEditor.Operations.Contracts;

namespace ZenEditor.Operations.Headless.Handlers
{
    /// <summary><c>effect.compile</c> の headless 実装(資産を読むだけ。書き戻さない)。</summary>
    internal sealed class EffectCompileHandler(IContentMount mount, AssetSerializer serializer, IAssetRegistry registry)
        : IOperationHandler<EffectCompileRequest, EffectCompileResponse>
    {
        public Task<EffectCompileResponse> HandleAsync(EffectCompileRequest request, OperationContext context)
        {
            if (!mount.TryResolve(request.AssetPath, out string real) || string.IsNullOrEmpty(real) || !File.Exists(real))
            {
                throw new OperationException($"Effect asset not found: {request.AssetPath}");
            }
            if (serializer.Read(real) is not EffectAsset effect)
            {
                throw new OperationException($"Not an Effect asset: {request.AssetPath}");
            }

            EffectModuleLibrary library = EffectModuleLibrary.Load(request.Modules);
            var compiler = new EffectCompiler(library);
            string name = Path.GetFileNameWithoutExtension(real);
            EffectCompileResult result = compiler.Compile(effect, name, new EffectCompileOptions
            {
                CompileShaders = !request.NoShader,
                ResolveReference = EffectReferenceResolvers.FromRegistry(registry, mount, serializer),
                SelfId = AssetFile.TryReadHeader(real, out AssetFileHeader header) ? header.AssetId : AssetId.Empty,
            });

            if (!string.IsNullOrEmpty(request.SourceDir))
            {
                Directory.CreateDirectory(request.SourceDir);
            }
            var parts = result.Parts.Select(p =>
            {
                string? sourceFile = null;
                if (!string.IsNullOrEmpty(request.SourceDir))
                {
                    sourceFile = Path.GetFullPath(Path.Combine(request.SourceDir, p.Source.VirtualPath));
                    File.WriteAllText(sourceFile, p.Source.Text);
                }
                return new EffectPartSummary(
                    p.Plan.Part.Name,
                    p.Plan.Capacity,
                    p.Plan.StoredBytesPerParticle,
                    p.Plan.ParticleBufferBytes,
                    p.Plan.DisplayBufferBytes,
                    p.Plan.ParamBlob.Length,
                    p.Plan.Modules.Select(m => $"{m.Stage}:{m.Source.Id}").ToArray(),
                    p.Plan.Attributes.Select(a => new EffectAttributeInfo(
                        a.Name, EffectTypes.SlangName(a.Type), a.Class.ToString(), a.IsStored, a.IsDisplayed)).ToArray(),
                    p.Kernels.Keys.OrderBy(k => k, StringComparer.Ordinal).ToArray(),
                    sourceFile);
            }).ToArray();

            string? PartName(Guid? id) => id == null ? null : effect.Parts.FirstOrDefault(p => p.Id == id)?.Name;
            string? ModuleName(Guid? id) => id == null
                ? null
                : effect.Parts.SelectMany(p => p.Behavior).FirstOrDefault(m => m.Id == id) is { } m ? $"{m.Module} ({m.Id})" : null;

            var diagnostics = result.Diagnostics.Select(d => new EffectDiagnosticInfo(
                d.Severity.ToString(), d.Message, d.Code, d.File, d.Line, d.Column, PartName(d.Part), ModuleName(d.ModuleInstance), d.Hint)).ToArray();
            foreach (EffectDiagnostic d in result.Diagnostics)
            {
                switch (d.Severity)
                {
                    case EffectDiagnosticSeverity.Error: context.Error(d.Describe()); break;
                    case EffectDiagnosticSeverity.Warning: context.Warning(d.Describe()); break;
                }
            }

            int errors = result.Diagnostics.Count(d => d.Severity == EffectDiagnosticSeverity.Error);
            int warnings = result.Diagnostics.Count(d => d.Severity == EffectDiagnosticSeverity.Warning);
            return Task.FromResult(new EffectCompileResponse(request.AssetPath, errors == 0, errors, warnings, parts, diagnostics));
        }
    }
}
