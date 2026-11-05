using System;
using System.Linq;
using System.Threading.Tasks;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Operations;
using ZenEditor.Operations.Contracts;
using ZenEditor.Reflection;
using ZenEditor.ScriptData;

namespace ZenEditor.Operations.Headless.Handlers
{
    /// <summary>
    /// <c>assets.create</c> の headless 実装(<see cref="IAssetTools.CreateAsset(SubclassOf{Asset}, string, string?, object?, Action{Asset}?)"/> の薄い皮)。
    /// Script Data はクラスを <c>--class</c> で受け取り、スクリプト型 schema で ScriptData の派生か確かめてから作る(クラスの無い資産は作らない)。
    /// </summary>
    internal sealed class AssetsCreateHandler(IAssetTools tools, IAssetTypeRegistry types, TypeRegistry? registry = null)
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
            object? options = CreateOptions(descriptor, request.Class);
            string? created = tools.CreateAsset(new SubclassOf<Asset>(descriptor.Type), request.Folder, request.Name, options, configure: null);
            if (created == null)
            {
                throw new OperationException($"Failed to create {descriptor.DisplayName} in {request.Folder} (folder missing or not writable).");
            }
            return Task.FromResult(new AssetsCreateResponse(created, descriptor.DisplayName));
        }

        /// <summary>作成オプション(Script Data はクラス。ほかは既定 = null)。</summary>
        private object? CreateOptions(AssetTypeDescriptor descriptor, string? className)
        {
            if (descriptor.Type != typeof(ScriptDataAsset))
            {
                if (!string.IsNullOrEmpty(className))
                {
                    throw new OperationException($"--class is only for Script Data assets (not {descriptor.DisplayName})", OperationExitCode.InvalidArguments);
                }
                return null;
            }
            if (string.IsNullOrEmpty(className))
            {
                throw new OperationException("a Script Data asset needs its class: pass --class <full C# name>", OperationExitCode.InvalidArguments)
                    { Hint = "The class decides the fields; it cannot be changed later." };
            }
            TypeRegistry schema = AssetsValueFiles.RequireRegistry(registry);
            ZnClass cls = ScriptDataValueOperations.ResolveClass(schema, className, out string error)
                ?? throw new OperationException(error, OperationExitCode.InvalidArguments)
                    { Hint = "Build the game scripts (Scripts.Build) so the class appears in the schema." };
            // 作れないクラス(基底の ScriptData・抽象クラス)は cook が拒否する。GUI の候補(ScriptDataTypes.Candidates)と同じく作る前に弾く。
            if (!cls.Constructible || cls.Name == ScriptDataAsset.BaseTypeName)
            {
                throw new OperationException($"the ScriptData class '{cls.Name}' cannot be instantiated (abstract or the ScriptData base itself)",
                    OperationExitCode.InvalidArguments) { Hint = "Pass a concrete ScriptData class." };
            }
            return new ScriptDataCreateOptions { TypeName = cls.Name };
        }
    }
}
