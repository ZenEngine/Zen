using System.Threading.Tasks;
using Xunit;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Operations;
using ZenEditor.Operations.Contracts;
using ZenEditor.Operations.Headless.Handlers;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Schema;
using ZenEditor.ScriptData;

namespace ZenEditor.Tests
{
    /// <summary>
    /// <c>assets.create "Script Data" --class</c>(#74): エディタ無しでもクラスを指定して ScriptData 資産を作れる。クラスは作るときに決まり、
    /// 無い・schema に無い・ScriptData の派生でない・作れない(抽象・基底そのもの)・ScriptData 以外の型への指定は、書き出す前に失敗する。
    /// </summary>
    public sealed class AssetsCreateScriptDataTests
    {
        private static readonly string Json = """
        { "schemaVersion":1, "types":[
          { "name":"ZenManaged.ScriptData", "id":1, "category":"record", "isClass":true, "constructible":false, "fields":[] },
          { "name":"Game.ItemDefinition", "id":2, "category":"record", "super":"ZenManaged.ScriptData", "constructible":true,
            "fields":[ { "name":"Price", "kind":"Int32", "default":10 } ] },
          { "name":"Game.NotData", "id":3, "category":"record", "isClass":true, "constructible":true, "fields":[] },
          { "name":"Game.AbstractData", "id":4, "category":"record", "super":"ZenManaged.ScriptData", "constructible":false, "fields":[] }
        ] }
        """;

        private sealed class TextAsset : Asset;

        private sealed class TextFactory : IAssetFactory
        {
            public object? CreateDefaultOptions() => null;
            public Task<bool> ConfigureAsync(object? options, string targetFolderVirtual) => Task.FromResult(true);
            public Asset Create(object? options) => new TextAsset();
        }

        /// <summary>作った資産を書き出さずに受け取る(ファクトリは本物を通す)。</summary>
        private sealed class CapturingAssetTools(IAssetTypeRegistry types) : IAssetTools
        {
            public Asset? Created { get; private set; }

            public string? CreateAsset(SubclassOf<Asset> assetType, string targetFolderVirtual, string? baseName, object? options, System.Action<Asset>? configure)
            {
                if (assetType.Type is null || !types.TryGetType(assetType.Type, out AssetTypeDescriptor descriptor) || descriptor.Factory is null)
                {
                    return null;
                }
                Created = descriptor.Factory.Create(options ?? descriptor.Factory.CreateDefaultOptions());
                configure?.Invoke(Created);
                return $"{targetFolderVirtual}/{baseName}.znasset";
            }

            public string? SaveAsNewAsset(Asset asset, string targetFolderVirtual, string baseName, string? editorMetadata, out AssetId newId)
            {
                newId = AssetId.Empty;
                return null;
            }

            public string? CreateAsset(SubclassOf<Asset> assetType, string targetFolderVirtual) => null;
            public string? CreateAsset(SubclassOf<Asset> assetType, string targetFolderVirtual, string? baseName, System.Action<Asset>? configure) => null;
            public string? CreateAsset<T>(string targetFolderVirtual) where T : Asset => null;
            public string? DuplicateAsset(string assetVirtualPath) => null;
            public string? CreateFolder(string parentVirtualPath, string folderName) => null;
            public bool DeleteAsset(string assetVirtualPath) => false;
            public bool DeleteFolder(string folderVirtualPath) => false;
            public string? RenameAsset(string assetVirtualPath, string newBaseName) => null;
            public string? RenameFolder(string folderVirtualPath, string newName) => null;
        }

        private static (AssetsCreateHandler Handler, CapturingAssetTools Tools) Make()
        {
            var types = new AssetTypeRegistry();
            types.RegisterType(new AssetTypeDescriptor { Type = typeof(ScriptDataAsset), DisplayName = "Script Data", Factory = new ScriptDataFactory() });
            types.RegisterType(new AssetTypeDescriptor { Type = typeof(TextAsset), DisplayName = "Text", Factory = new TextFactory() });
            TypeRegistry registry = ReflectionSchemaLoader.LoadFromJson(Json);
            var tools = new CapturingAssetTools(types);
            return (new AssetsCreateHandler(tools, types, registry), tools);
        }

        private static AssetsCreateRequest Request(string type, string? cls) => new() { Type = type, Folder = "/Game/Data", Name = "IT_Sword", Class = cls };

        [Fact]
        public async Task ScriptData_WithClass_CreatesAssetOfThatClass()
        {
            (AssetsCreateHandler handler, CapturingAssetTools tools) = Make();
            AssetsCreateResponse response = await handler.HandleAsync(Request("Script Data", "Game.ItemDefinition"), null!);
            Assert.Equal("/Game/Data/IT_Sword.znasset", response.AssetPath);
            ScriptDataAsset asset = Assert.IsType<ScriptDataAsset>(tools.Created);
            Assert.Equal("Game.ItemDefinition", asset.TypeName);
            Assert.Empty(asset.Values); // 値はクラスの既定値
        }

        [Theory]
        [InlineData(null)]                 // クラスの指定が無い(クラスの無い資産は作らない)
        [InlineData("Game.Missing")]       // schema に無い
        [InlineData("Game.NotData")]       // ScriptData の派生でない
        [InlineData("Game.AbstractData")]  // 作れない(抽象)派生 = cook が拒否する
        [InlineData("ZenManaged.ScriptData")] // 基底そのもの
        public async Task ScriptData_WithoutValidClass_FailsBeforeCreating(string? cls)
        {
            (AssetsCreateHandler handler, CapturingAssetTools tools) = Make();
            OperationException error = await Assert.ThrowsAsync<OperationException>(() => handler.HandleAsync(Request("Script Data", cls), null!));
            Assert.Equal(OperationExitCode.InvalidArguments, error.ExitCode);
            Assert.Null(tools.Created);
        }

        [Fact]
        public async Task ClassForOtherAssetType_Fails()
        {
            (AssetsCreateHandler handler, CapturingAssetTools tools) = Make();
            await Assert.ThrowsAsync<OperationException>(() => handler.HandleAsync(Request("Text", "Game.ItemDefinition"), null!));
            Assert.Null(tools.Created);
            await handler.HandleAsync(Request("Text", null), null!);
            Assert.IsType<TextAsset>(tools.Created);
        }
    }
}
