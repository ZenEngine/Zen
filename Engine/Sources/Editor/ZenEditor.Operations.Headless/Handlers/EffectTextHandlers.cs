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

namespace ZenEditor.Operations.Headless.Handlers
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

    /// <summary>
    /// <c>effect.apply</c>(読む → 検査 → エラーが無ければ確定)。検査(コンパイル)は時間がかかるので、保存済みのファイルに対して
    /// 先に済ませ、通ってから <see cref="IAssetEditHost"/> で開いて書き換える。エディタでエフェクトのタブが開いている場合は拒否する
    /// (開いている文書へは <c>effect.edit</c>)。
    /// </summary>
    internal sealed class EffectApplyHandler(IContentMount mount, AssetSerializer serializer, IAssetRegistry registry, IAssetEditHost host)
        : IOperationHandler<EffectApplyRequest, EffectApplyResponse>
    {
        private static readonly AssetOpenOptions Open = new()
        {
            Kind = "Effect",
            OpenSessionHint = "The effect is open in the editor: use effect.edit to change the open document, or close the tab first.",
        };

        public async Task<EffectApplyResponse> HandleAsync(EffectApplyRequest request, OperationContext context)
        {
            (EffectAsset effect, string real, AssetFileHeader header) = EffectAssetFiles.Read(mount, serializer, request.AssetPath);
            if (!File.Exists(request.TomlFile))
            {
                throw new OperationException($"TOML file not found: {request.TomlFile}", OperationExitCode.InvalidArguments);
            }

            // 検査(シェーダのコンパイルを含む)はワーカーで走らせる: エディタではこの op は UI スレッドで呼ばれるので、ここで塞がない。
            // 触るのは TOML のファイルと読み取りだけ(索引・シリアライザの読みはスレッドセーフ)。続き(開く → 書き換え → 確定)は元の文脈へ戻る。
            var diagnostics = new List<EffectDiagnostic>();
            EffectAsset? parsed = await Task.Run(() =>
            {
                EffectAsset? read = EffectToml.Read(File.ReadAllText(request.TomlFile), diagnostics);
                if (read != null)
                {
                    var compiler = new EffectCompiler(EffectModuleLibrary.Load(null));
                    EffectCompileResult result = compiler.Compile(
                        read, Path.GetFileNameWithoutExtension(real), new EffectCompileOptions
                        {
                            CompileShaders = !request.NoShader,
                            ResolveReference = EffectReferenceResolvers.FromRegistry(registry, mount, serializer),
                            SelfId = header.AssetId,
                        });
                    diagnostics.AddRange(result.Diagnostics);
                }
                return read;
            }, context.Cancellation).ConfigureAwait(true);
            EffectDiagnosticInfo[] infos = EffectAssetFiles.Report(diagnostics, parsed ?? effect, context);
            int errors = diagnostics.Count(d => d.Severity == EffectDiagnosticSeverity.Error);
            int warnings = diagnostics.Count(d => d.Severity == EffectDiagnosticSeverity.Warning);

            bool write = parsed != null && (errors == 0 || request.Force);
            if (write)
            {
                AssetEdit<EffectAsset> edit = await host.OpenAsync<EffectAsset>(request.AssetPath, Open, context.Cancellation).ConfigureAwait(true);
                EffectToml.CopyInto(parsed!, edit.Asset);
                await edit.CommitAsync(new AssetCommit("Apply Effect (operation)"), context.Cancellation).ConfigureAwait(true);
            }
            return new EffectApplyResponse(request.AssetPath, write, errors, warnings, infos);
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
