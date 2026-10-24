using System;
using System.Threading.Tasks;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Effect;
using ZenEditor.Operations;
using ZenEditor.Operations.Contracts;

namespace ZenEditor.Operations.Headless.Handlers
{
    /// <summary><c>effect.preset</c> の headless 実装(New Asset と同じ作成経路に、プリセットの中身を流し込む)。</summary>
    internal sealed class EffectPresetHandler(IAssetTools tools)
        : IOperationHandler<EffectPresetRequest, EffectPresetResponse>
    {
        public Task<EffectPresetResponse> HandleAsync(EffectPresetRequest request, OperationContext context)
        {
            EffectAsset preset = request.Preset.ToLowerInvariant() switch
            {
                "sparks" => EffectPresets.Sparks(),
                "smoke" => EffectPresets.MovingSmoke(),
                "debris" => EffectPresets.Debris(),
                _ => throw new OperationException(
                    $"Unknown preset: {request.Preset} (sparks | smoke | debris)", OperationExitCode.InvalidArguments),
            };
            string? created = tools.CreateAsset(new SubclassOf<Asset>(typeof(EffectAsset)), request.Folder, request.Name, asset =>
            {
                var effect = (EffectAsset)asset;
                effect.Inputs = preset.Inputs;
                effect.Parts = preset.Parts;
                effect.BoundsMin = preset.BoundsMin;
                effect.BoundsMax = preset.BoundsMax;
                effect.Channels = preset.Channels;
                effect.ChannelCapacity = preset.ChannelCapacity;
                effect.MaxGeneration = preset.MaxGeneration;
            });
            if (created == null)
            {
                throw new OperationException($"Failed to create effect in {request.Folder} (folder missing or not writable).");
            }
            return Task.FromResult(new EffectPresetResponse(created, request.Preset));
        }
    }
}
