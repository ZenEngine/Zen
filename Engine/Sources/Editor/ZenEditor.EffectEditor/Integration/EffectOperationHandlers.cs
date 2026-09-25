using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Threading.Tasks;
using ZenEditor.Core.Assets;
using ZenEditor.Effect;
using ZenEditor.Effect.Compile;
using ZenEditor.Effect.Editing;
using ZenEditor.Operations;
using ZenEditor.Operations.Contracts;

namespace ZenEditor.EffectEditor.Integration
{
    internal static class EffectOperationPaths
    {
        /// <summary>仮想パス → AssetId(ヘッダ)。見つからなければ OperationException。</summary>
        public static AssetId Resolve(IContentMount mount, string assetPath)
        {
            if (!mount.TryResolve(assetPath, out string real) || string.IsNullOrEmpty(real) || !File.Exists(real)
                || !AssetFile.TryReadHeader(real, out AssetFileHeader header))
            {
                throw new OperationException($"Effect asset not found: {assetPath}", OperationExitCode.InvalidArguments);
            }
            return header.AssetId;
        }

        public static OperationException NotOpen(string assetPath) =>
            new($"{assetPath} is not open in the editor (open it first: zen assets open {assetPath}).", OperationExitCode.InvalidArguments);
    }

    /// <summary>
    /// <c>effect.edit</c>: 開いているドキュメントへ TOML を適用する(<see cref="EffectDocument.ApplyText"/> = Text タブの Apply と同じ)。
    /// 変更は Document のイベントでエディタの VM に届き、Undo・dirty・Live プレビューは VM 側の既存の経路で動く。
    /// </summary>
    internal sealed class EffectEditHandler(IContentMount mount, IEffectDocumentRegistry documents)
        : IOperationHandler<EffectEditRequest, EffectEditResponse>
    {
        public Task<EffectEditResponse> HandleAsync(EffectEditRequest request, OperationContext context)
        {
            AssetId id = EffectOperationPaths.Resolve(mount, request.AssetPath);
            if (!documents.TryGet(id, out EffectDocument document))
            {
                throw EffectOperationPaths.NotOpen(request.AssetPath);
            }
            if (!File.Exists(request.TomlFile))
            {
                throw new OperationException($"TOML file not found: {request.TomlFile}", OperationExitCode.InvalidArguments);
            }
            var diagnostics = new List<EffectDiagnostic>();
            bool applied = document.ApplyText(File.ReadAllText(request.TomlFile), diagnostics);
            if (applied)
            {
                diagnostics.AddRange(document.Analyze(Path.GetFileNameWithoutExtension(request.AssetPath)));
            }
            var infos = diagnostics.Select(d => new EffectDiagnosticInfo(
                d.Severity.ToString(), d.Message, d.Code, d.File, d.Line, d.Column, null, null, d.Hint)).ToArray();
            return Task.FromResult(new EffectEditResponse(request.AssetPath, applied,
                diagnostics.Count(d => d.Severity == EffectDiagnosticSeverity.Error),
                diagnostics.Count(d => d.Severity == EffectDiagnosticSeverity.Warning), infos));
        }
    }

    /// <summary><c>effect.preview-status</c>: <see cref="EffectPreviewRegistry"/> の状態を返す(VM は見ない)。</summary>
    internal sealed class EffectPreviewStatusHandler(IContentMount mount, EffectPreviewRegistry previews, IAssetManager assets)
        : IOperationHandler<EffectPreviewStatusRequest, EffectPreviewStatusResponse>
    {
        public Task<EffectPreviewStatusResponse> HandleAsync(EffectPreviewStatusRequest request, OperationContext context)
        {
            AssetId id = EffectOperationPaths.Resolve(mount, request.AssetPath);
            if (!previews.TryGet(id, out EffectPreviewState state))
            {
                throw EffectOperationPaths.NotOpen(request.AssetPath);
            }
            return Task.FromResult(new EffectPreviewStatusResponse(
                request.AssetPath, (long)state.SessionId, state.Live, state.LiveRegistrations, state.LiveStatus, assets.IsDirty(id),
                state.StatsReceived, state.Time, state.Restarts,
                state.Parts.Select(p => new EffectPreviewPartInfo(p.Capacity, p.Alive, p.SpawnedPerSecond, p.MaxAlive, p.NanCount, p.OutOfBounds)).ToArray(),
                state.Channels.Select(c => new EffectPreviewChannelInfo(c.Written, c.Overflow, c.DroppedByGeneration)).ToArray()));
        }
    }
}
