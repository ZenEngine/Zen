using System.Collections.Generic;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Generated.Cpp;
using ZenEditor.Input;
using ZenEditor.Input.Cook;
using Xunit;

namespace ZenEditor.Tests
{
    /// <summary>InputMappingContext の cook(編集表現 → 自己完結 product)の規則。</summary>
    public sealed class InputAssetTests
    {
        private static (InputMappingContextAsset Context, Dictionary<AssetId, InputActionAsset> Actions) MakeSample()
        {
            var move = new InputActionAsset { Name = "Move", ValueType = InputValueType.Axis2D };
            var jump = new InputActionAsset { Name = "Jump", ValueType = InputValueType.Bool };
            AssetId moveId = AssetId.New();
            AssetId jumpId = AssetId.New();
            var actions = new Dictionary<AssetId, InputActionAsset> { [moveId] = move, [jumpId] = jump };

            var context = new InputMappingContextAsset { Name = "Gameplay", Priority = 7 };
            context.Bindings.Add(new InputBindingEntry
            {
                Action = new HardAssetId<InputActionAsset>(moveId),
                Control = "Key.W",
                Modifiers = { new InputModifierEntry { Kind = InputModifierKind.SwizzleYX } },
                Triggers = { new InputTriggerEntry { Kind = InputTriggerKind.Down, Threshold = 0.0f } },
            });
            context.Bindings.Add(new InputBindingEntry
            {
                Action = new HardAssetId<InputActionAsset>(moveId),
                Control = "GamepadAxis.LeftX",
                Modifiers = { new InputModifierEntry { Kind = InputModifierKind.DeadZone, P0 = 0.24f } },
                Triggers = { new InputTriggerEntry { Kind = InputTriggerKind.Down, Threshold = 0.0f } },
            });
            context.Bindings.Add(new InputBindingEntry
            {
                Action = new HardAssetId<InputActionAsset>(jumpId),
                Control = "Key.Space",
                Triggers = { new InputTriggerEntry { Kind = InputTriggerKind.Pressed } },
                Consume = false,
            });
            return (context, actions);
        }

        [Fact]
        public void Build_FoldsReferencedActionsAndIndexesRanges()
        {
            (InputMappingContextAsset context, Dictionary<AssetId, InputActionAsset> actions) = MakeSample();
            var warnings = new List<string>();
            InputMappingContextProductWriter w = InputMappingContextCooker.Build(
                context, "fallback", id => actions.TryGetValue(id, out InputActionAsset? a) ? a : null, warnings);

            Assert.Empty(warnings);
            Assert.Equal("Gameplay", w.Name);
            Assert.Equal(7, w.Priority);
            Assert.Equal(2, w.Actions.Count); // Move は 2 バインドから参照されるが 1 回だけ畳む
            Assert.Equal("Move", w.Actions[0].Name);
            Assert.Equal((byte)InputValueType.Axis2D, w.Actions[0].ValueType);
            Assert.Equal(3, w.Bindings.Count);
            Assert.Equal(0u, w.Bindings[0].Action);
            Assert.Equal(1u, w.Bindings[2].Action);
            Assert.Equal("Key.W", w.Bindings[0].Control);
            // modifiers/triggers は索引範囲で畳む。
            Assert.Equal(0u, w.Bindings[0].ModifierStart);
            Assert.Equal(1u, w.Bindings[0].ModifierCount);
            Assert.Equal(1u, w.Bindings[1].ModifierStart);
            Assert.Equal(2, w.Modifiers.Count);
            Assert.Equal((byte)InputModifierKind.DeadZone, w.Modifiers[1].Kind);
            Assert.Equal(0.24f, w.Modifiers[1].Parameter0);
            Assert.Equal(3, w.Triggers.Count);
            Assert.Equal(2u, w.Bindings[2].TriggerStart);
            Assert.Equal((byte)InputTriggerKind.Pressed, w.Triggers[2].Kind);
            Assert.Equal((byte)0, w.Bindings[2].Consume);
            Assert.Equal((byte)1, w.Bindings[0].Consume);

            byte[] blob = w.Build();
            Assert.True(blob.Length > 16);
            Assert.NotEqual(0u, InputMappingContextProductWriter.ProductVersion);
        }

        [Fact]
        public void Build_DropsBindingsWithMissingOrUnresolvedActionsAndUsesFallbackName()
        {
            (InputMappingContextAsset context, Dictionary<AssetId, InputActionAsset> actions) = MakeSample();
            context.Name = string.Empty;
            context.Bindings.Add(new InputBindingEntry { Control = "Key.Q" }); // アクション未設定
            context.Bindings.Add(new InputBindingEntry { Action = new HardAssetId<InputActionAsset>(AssetId.New()), Control = "Key.E" }); // 開けない
            context.Bindings.Add(new InputBindingEntry { Action = context.Bindings[0].Action, Control = "  " }); // control 空

            var warnings = new List<string>();
            InputMappingContextProductWriter w = InputMappingContextCooker.Build(
                context, "IMC_Fallback", id => actions.TryGetValue(id, out InputActionAsset? a) ? a : null, warnings);

            Assert.Equal("IMC_Fallback", w.Name);
            Assert.Equal(3, w.Bindings.Count); // 元の 3 本だけ残る
            Assert.Equal(3, warnings.Count);
        }

        [Fact]
        public void Migration_ConvertsLegacyJsonIntoAssets()
        {
            const string json = """
            {
              "actions": [ { "name": "Move", "type": "Axis2D" }, { "name": "Jump" } ],
              "contexts": [ { "name": "Gameplay", "priority": 0, "activeByDefault": true,
                "bindings": [
                  { "action": "Move", "control": "Key.W", "scale": 1, "modifiers": ["SwizzleYX"], "triggers": [{ "kind": "Down", "threshold": 0 }] },
                  { "action": "Jump", "control": "Key.Space", "triggers": ["Pressed"] },
                  { "action": "Nope", "control": "Key.X" } ] } ]
            }
            """;
            var tools = new RecordingAssetTools();
            InputJsonMigration.Result result = InputJsonMigration.Run(json, "/Game/Input", tools);

            Assert.Equal(3, result.CreatedAssets.Count); // IA_Move, IA_Jump, IMC_Gameplay
            Assert.Single(result.Warnings); // 不明なアクション Nope
            InputMappingContextAsset context = Assert.IsType<InputMappingContextAsset>(tools.Saved["IMC_Gameplay"]);
            Assert.Equal(2, context.Bindings.Count);
            Assert.Equal(InputModifierKind.SwizzleYX, context.Bindings[0].Modifiers[0].Kind);
            Assert.Equal(0.0f, context.Bindings[0].Triggers[0].Threshold);
            Assert.Equal(InputTriggerKind.Pressed, context.Bindings[1].Triggers[0].Kind);
            InputActionAsset move = Assert.IsType<InputActionAsset>(tools.Saved["IA_Move"]);
            Assert.Equal(InputValueType.Axis2D, move.ValueType);
            Assert.Equal(tools.Ids["IA_Move"], context.Bindings[0].Action.Value);
        }

        /// <summary>SaveAsNewAsset だけを記録する IAssetTools(移行はそれしか使わない)。</summary>
        private sealed class RecordingAssetTools : IAssetTools
        {
            public Dictionary<string, Asset> Saved { get; } = new();
            public Dictionary<string, AssetId> Ids { get; } = new();

            public string? SaveAsNewAsset(Asset asset, string targetFolderVirtual, string baseName, string? editorMetadata, out AssetId newId)
            {
                newId = AssetId.New();
                Saved[baseName] = asset;
                Ids[baseName] = newId;
                return $"{targetFolderVirtual}/{baseName}.znasset";
            }

            public string? CreateAsset(SubclassOf<Asset> assetType, string targetFolderVirtual) => null;
            public string? CreateAsset(SubclassOf<Asset> assetType, string targetFolderVirtual, string? baseName, System.Action<Asset>? configure) => null;
            public string? CreateAsset(SubclassOf<Asset> assetType, string targetFolderVirtual, string? baseName, object? options, System.Action<Asset>? configure) => null;
            public string? CreateAsset<T>(string targetFolderVirtual) where T : Asset => null;
            public string? DuplicateAsset(string assetVirtualPath) => null;
            public string? CreateFolder(string parentVirtualPath, string folderName) => null;
            public bool DeleteAsset(string assetVirtualPath) => false;
            public bool DeleteFolder(string folderVirtualPath) => false;
            public string? RenameAsset(string assetVirtualPath, string newBaseName) => null;
            public string? RenameFolder(string folderVirtualPath, string newName) => null;
        }
    }
}
