using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Threading.Tasks;
using ZenEditor.Core.Assets;
using ZenEditor.Effect;
using ZenEditor.Effect.Compile;
using ZenEditor.Effect.Editing;
using ZenEditor.Effect.Inspect;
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

    /// <summary>
    /// <c>effect.particles</c>: プレビューの粒を読み戻して表で返す。要求はセッションが結んだ口(<see cref="EffectPreviewState.RequestCapture"/>)
    /// から出し、届くまで待つ(UI スレッドを塞がない)。表は属性スプレッドシートと同じ組み立て。
    /// </summary>
    internal sealed class EffectParticlesHandler(IContentMount mount, EffectPreviewRegistry previews)
        : IOperationHandler<EffectParticlesRequest, EffectParticlesResponse>
    {
        public async Task<EffectParticlesResponse> HandleAsync(EffectParticlesRequest request, OperationContext context)
        {
            AssetId id = EffectOperationPaths.Resolve(mount, request.AssetPath);
            if (!previews.TryGet(id, out EffectPreviewState state) || state.RequestCapture == null || state.Layout == null)
            {
                throw EffectOperationPaths.NotOpen(request.AssetPath);
            }
            int before = state.SnapshotsReceived;
            state.RequestCapture(request.Pause ? true : request.Resume ? false : null);
            var deadline = DateTime.UtcNow + TimeSpan.FromSeconds(10);
            while (state.SnapshotsReceived == before)
            {
                if (DateTime.UtcNow > deadline)
                {
                    throw new InvalidOperationException("The runtime did not return the particles (is the preview running?).");
                }
                await Task.Delay(50).ConfigureAwait(true); // UI スレッドへ戻る(状態は UI スレッドで書かれる)
            }
            EffectParticleSnapshot snapshot = state.LastSnapshot!;
            (IReadOnlyList<string> names, IReadOnlyList<EffectPartPlan> plans) = state.Layout();
            if (request.Part < 0 || request.Part >= plans.Count || request.Part >= snapshot.Parts.Count)
            {
                throw new ArgumentException($"Part {request.Part} does not exist (the effect has {plans.Count}, the preview {snapshot.Parts.Count}).");
            }
            EffectParticleSheet sheet = EffectParticleSheetBuilder.Build(plans[request.Part], snapshot.Parts[request.Part],
                Math.Max(request.Rows, 0));
            string[] columns = new[] { "#", "slot" }.Concat(sheet.Columns.Select(c => c.Header)).ToArray();
            string[][] rows = sheet.Rows.Select(r => new[] { r.Index.ToString(System.Globalization.CultureInfo.InvariantCulture),
                r.Slot.ToString(System.Globalization.CultureInfo.InvariantCulture) }.Concat(r.Texts).ToArray()).ToArray();
            return new EffectParticlesResponse(request.AssetPath, names[request.Part], snapshot.Step, snapshot.Time, sheet.Alive,
                sheet.Capacity, sheet.NanRows, state.Paused, sheet.Problem, columns, rows);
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
