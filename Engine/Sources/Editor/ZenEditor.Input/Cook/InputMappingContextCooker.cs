using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using ZenEditor.Core.Assets;
using ZenEditor.Generated.Cpp;

namespace ZenEditor.Input.Cook
{
    /// <summary>
    /// <see cref="InputMappingContextAsset"/> を cook する: 編集表現 → 自己完結の <c>InputMappingContextProduct</c>(ZPRB)。
    /// <list type="bullet">
    ///   <item>参照先 InputAction は <c>OpenDependencySource</c>(Include 依存)で開き、名前と型を product に畳む。
    ///   アクションを編集すると参照元コンテキストが自動で再 cook される。product の ImportMap には出さない
    ///   (ランタイムは InputAction を別ロードしない=自己完結)。</item>
    ///   <item>未解決/未設定のアクションを指すバインドは警告して落とす(黙って別アクションへ吸い込まない)。</item>
    ///   <item>control 文字列は検査せずそのまま焼く(文法の真実は C++ input::ParseControlId。ロード時に fail-loud)。
    ///   空文字列だけはここで落とす。</item>
    ///   <item>名前が空ならソースファイル名(拡張子なし)をコンテキスト名にする。</item>
    /// </list>
    /// </summary>
    public sealed class InputMappingContextCooker : AssetCooker<InputMappingContextAsset>
    {
        /// <summary>変換閉包 = この cooker のコード + product レイアウト。レイアウトが変わると自動で stale になる。</summary>
        public override string CacheStamp => $"InputMappingContextCooker/1/{InputMappingContextProductWriter.ProductVersion:X8}";

        private readonly IAssetTypeRegistry _types;

        public InputMappingContextCooker(IAssetTypeRegistry types) : base(types) => _types = types;

        public override AssetCookResult Cook(InputMappingContextAsset asset, AssetCookContext context)
        {
            if (!AssetFile.TryReadHeader(context.AssetFilePath, out AssetFileHeader src))
            {
                return AssetCookResult.Fail($"Could not read source header '{context.AssetFilePath}'.");
            }
            var serializer = new AssetSerializer(_types);
            var warnings = new List<string>();
            string fallbackName = Path.GetFileNameWithoutExtension(context.AssetFilePath);
            InputMappingContextProductWriter product = Build(
                asset, fallbackName,
                id => context.OpenDependencySource(id) is { } path ? serializer.Read(path) as InputActionAsset : null,
                warnings);
            byte[] payload = product.Build();

            var header = new AssetFileHeader
            {
                AssetId = src.AssetId,
                AssetTypeId = src.AssetTypeId,
                SchemaVersion = InputMappingContextProductWriter.ProductVersion,
                IsProduct = true,
            };
            // Import は無し(自己完結)。InputAction は Include(cook 入力)であって Reference(ランタイム閉包)ではない。
            string? directory = Path.GetDirectoryName(context.OutputPath);
            if (!string.IsNullOrEmpty(directory)) { Directory.CreateDirectory(directory); }
            File.WriteAllBytes(context.OutputPath, AssetFile.ToBytes(header, payload));
            return AssetCookResult.Ok(warnings.ToArray());
        }

        /// <summary>編集表現 → product writer(ファイル I/O なし。テストがここを共有する)。</summary>
        public static InputMappingContextProductWriter Build(
            InputMappingContextAsset asset, string fallbackName,
            Func<AssetId, InputActionAsset?> resolveAction, List<string> warnings)
        {
            var w = new InputMappingContextProductWriter
            {
                Name = string.IsNullOrWhiteSpace(asset.Name) ? fallbackName : asset.Name,
                Priority = asset.Priority,
            };

            // アクション表: 参照される InputAction を id 順に一意化して畳む(名前重複は警告=C# の名前引きが曖昧になる)。
            var actionIndex = new Dictionary<AssetId, uint>();
            var usedNames = new Dictionary<string, AssetId>(StringComparer.Ordinal);
            foreach (InputBindingEntry binding in asset.Bindings)
            {
                AssetId id = binding.Action.Value;
                if (!id.IsValid || actionIndex.ContainsKey(id)) { continue; }
                InputActionAsset? action = resolveAction(id);
                if (action == null)
                {
                    warnings.Add($"InputAction {id} を開けません(バインド '{binding.Control}' を落としました)。");
                    continue;
                }
                if (string.IsNullOrWhiteSpace(action.Name))
                {
                    warnings.Add($"InputAction {id} の Name が空です(バインド '{binding.Control}' を落としました)。");
                    continue;
                }
                if (usedNames.TryGetValue(action.Name, out AssetId other) && other != id)
                {
                    warnings.Add($"アクション名 '{action.Name}' が複数の InputAction({other}, {id})で使われています。C# の名前引きは最後に登録された方になります。");
                }
                usedNames[action.Name] = id;
                actionIndex[id] = (uint)w.Actions.Count;
                w.Actions.Add(new InputProductActionData
                {
                    Id = id, // 生成 writer は C++ Guid を AssetId で受ける
                    Name = action.Name,
                    ValueType = (byte)action.ValueType,
                });
            }

            foreach (InputBindingEntry binding in asset.Bindings)
            {
                if (!actionIndex.TryGetValue(binding.Action.Value, out uint index))
                {
                    if (!binding.Action.Value.IsValid)
                    {
                        warnings.Add($"バインド '{binding.Control}' にアクションが設定されていません(落としました)。");
                    }
                    continue; // 開けなかったアクションは上で警告済み
                }
                if (string.IsNullOrWhiteSpace(binding.Control))
                {
                    warnings.Add("control が空のバインドを落としました。");
                    continue;
                }
                uint modifierStart = (uint)w.Modifiers.Count;
                foreach (InputModifierEntry modifier in binding.Modifiers)
                {
                    w.Modifiers.Add(new InputProductModifierData
                    {
                        Kind = (byte)modifier.Kind, Parameter0 = modifier.P0, Parameter1 = modifier.P1,
                    });
                }
                uint triggerStart = (uint)w.Triggers.Count;
                foreach (InputTriggerEntry trigger in binding.Triggers)
                {
                    w.Triggers.Add(new InputProductTriggerData
                    {
                        Kind = (byte)trigger.Kind, ActuationThreshold = trigger.Threshold, DurationSeconds = trigger.Duration,
                    });
                }
                w.Bindings.Add(new InputProductBindingData
                {
                    Action = index,
                    Control = binding.Control.Trim(),
                    ScaleX = binding.ScaleX,
                    ScaleY = binding.ScaleY,
                    ScaleZ = binding.ScaleZ,
                    ModifierStart = modifierStart,
                    ModifierCount = (uint)binding.Modifiers.Count,
                    TriggerStart = triggerStart,
                    TriggerCount = (uint)binding.Triggers.Count,
                    Consume = binding.Consume ? (byte)1 : (byte)0,
                });
            }
            return w;
        }
    }
}
