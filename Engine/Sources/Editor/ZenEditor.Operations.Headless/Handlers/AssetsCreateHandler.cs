using System;
using System.Linq;
using System.Threading.Tasks;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Operations;
using ZenEditor.Operations.Contracts;

namespace ZenEditor.Operations.Headless.Handlers
{
    /// <summary><c>assets.create</c> の headless 実装(<see cref="IAssetTools.CreateAsset(SubclassOf{Asset}, string, string?, Action{Asset}?)"/> の薄い皮)。</summary>
    internal sealed class AssetsCreateHandler(IAssetTools tools, IAssetTypeRegistry types)
        : IOperationHandler<AssetsCreateRequest, AssetsCreateResponse>
    {
        public Task<AssetsCreateResponse> HandleAsync(AssetsCreateRequest request, OperationContext context)
        {
            AssetTypeDescriptor? descriptor = types.CreatableTypes.FirstOrDefault(d =>
                string.Equals(d.DisplayName, request.Type, StringComparison.OrdinalIgnoreCase)
                || string.Equals(d.Type.Name, request.Type, StringComparison.OrdinalIgnoreCase));
            if (descriptor == null)
            {
                string known = string.Join(", ", types.CreatableTypes.Select(d => d.DisplayName));
                throw new OperationException($"Unknown creatable asset type: {request.Type} (known: {known})", OperationExitCode.InvalidArguments);
            }
            string? created = tools.CreateAsset(new SubclassOf<Asset>(descriptor.Type), request.Folder, request.Name, configure: null);
            if (created == null)
            {
                throw new OperationException($"Failed to create {descriptor.DisplayName} in {request.Folder} (folder missing or not writable).");
            }
            return Task.FromResult(new AssetsCreateResponse(created, descriptor.DisplayName));
        }
    }
}
