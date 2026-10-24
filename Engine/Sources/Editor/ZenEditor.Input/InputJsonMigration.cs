using System;
using System.Collections.Generic;
using System.IO;
using System.Text.Json;
using ZenEditor.Core.Assets;

namespace ZenEditor.Input
{
    /// <summary>
    /// 旧 <c>Config/Input.json</c>(アセット化前の入力定義)を InputAction / InputMappingContext アセットへ変換する
    /// (一度きりの移行ツール。<c>zen migrate-input</c>)。JSON の文法は旧ローダと同じ:
    /// actions[]{name,type} / contexts[]{name,priority,bindings[]{action,control,scale,modifiers[],triggers[],consume}}。
    /// 旧 <c>activeByDefault</c> は無視する(積む/積まないはレベル側の PlayerInputComponent が決める)。
    /// </summary>
    public static class InputJsonMigration
    {
        public sealed record Result(IReadOnlyList<string> CreatedAssets, IReadOnlyList<string> Warnings);

        /// <param name="jsonText">Input.json の中身。</param>
        /// <param name="targetFolderVirtual">出力先フォルダ(仮想パス。例 "/Game/Input")。</param>
        public static Result Run(string jsonText, string targetFolderVirtual, IAssetTools tools)
        {
            var created = new List<string>();
            var warnings = new List<string>();
            using JsonDocument document = JsonDocument.Parse(jsonText, new JsonDocumentOptions { AllowTrailingCommas = true, CommentHandling = JsonCommentHandling.Skip });
            JsonElement root = document.RootElement;

            // ---- actions → InputActionAsset(名前 → id)----
            var actionIds = new Dictionary<string, HardAssetId<InputActionAsset>>(StringComparer.Ordinal);
            if (root.TryGetProperty("actions", out JsonElement actions) && actions.ValueKind == JsonValueKind.Array)
            {
                foreach (JsonElement action in actions.EnumerateArray())
                {
                    string name = action.TryGetProperty("name", out JsonElement n) ? n.GetString() ?? string.Empty : string.Empty;
                    if (string.IsNullOrWhiteSpace(name))
                    {
                        warnings.Add("actions[]: name が空の項目を飛ばしました。");
                        continue;
                    }
                    var asset = new InputActionAsset { Name = name, ValueType = ParseEnum(action, "type", InputValueType.Bool, warnings) };
                    string? path = tools.SaveAsNewAsset(asset, targetFolderVirtual, "IA_" + name, editorMetadata: null, out AssetId id);
                    if (path == null)
                    {
                        warnings.Add($"InputAction '{name}' を書き出せませんでした({targetFolderVirtual})。");
                        continue;
                    }
                    actionIds[name] = new HardAssetId<InputActionAsset>(id);
                    created.Add(path);
                }
            }

            // ---- contexts → InputMappingContextAsset ----
            if (root.TryGetProperty("contexts", out JsonElement contexts) && contexts.ValueKind == JsonValueKind.Array)
            {
                foreach (JsonElement context in contexts.EnumerateArray())
                {
                    string name = context.TryGetProperty("name", out JsonElement n) ? n.GetString() ?? string.Empty : string.Empty;
                    if (string.IsNullOrWhiteSpace(name))
                    {
                        warnings.Add("contexts[]: name が空の項目を飛ばしました。");
                        continue;
                    }
                    var asset = new InputMappingContextAsset
                    {
                        Name = name,
                        Priority = context.TryGetProperty("priority", out JsonElement p) && p.TryGetInt32(out int priority) ? priority : 0,
                    };
                    if (context.TryGetProperty("bindings", out JsonElement bindings) && bindings.ValueKind == JsonValueKind.Array)
                    {
                        foreach (JsonElement binding in bindings.EnumerateArray())
                        {
                            string actionName = binding.TryGetProperty("action", out JsonElement a) ? a.GetString() ?? string.Empty : string.Empty;
                            if (!actionIds.TryGetValue(actionName, out HardAssetId<InputActionAsset> actionId))
                            {
                                warnings.Add($"contexts[{name}]: 不明なアクション '{actionName}' のバインドを飛ばしました。");
                                continue;
                            }
                            var entry = new InputBindingEntry
                            {
                                Action = actionId,
                                Control = binding.TryGetProperty("control", out JsonElement c) ? c.GetString() ?? string.Empty : string.Empty,
                                Consume = !binding.TryGetProperty("consume", out JsonElement consume) || consume.ValueKind != JsonValueKind.False,
                            };
                            if (binding.TryGetProperty("scale", out JsonElement scale))
                            {
                                if (scale.ValueKind == JsonValueKind.Number)
                                {
                                    entry.ScaleX = scale.GetSingle();
                                }
                                else if (scale.ValueKind == JsonValueKind.Array)
                                {
                                    int i = 0;
                                    foreach (JsonElement component in scale.EnumerateArray())
                                    {
                                        float v = component.ValueKind == JsonValueKind.Number ? component.GetSingle() : 0.0f;
                                        if (i == 0) { entry.ScaleX = v; } else if (i == 1) { entry.ScaleY = v; } else if (i == 2) { entry.ScaleZ = v; }
                                        i++;
                                    }
                                }
                            }
                            if (binding.TryGetProperty("modifiers", out JsonElement modifiers) && modifiers.ValueKind == JsonValueKind.Array)
                            {
                                foreach (JsonElement modifier in modifiers.EnumerateArray())
                                {
                                    entry.Modifiers.Add(new InputModifierEntry
                                    {
                                        Kind = ParseKind(modifier, InputModifierKind.None, warnings),
                                        P0 = GetSingle(modifier, "p0", 0.0f),
                                        P1 = GetSingle(modifier, "p1", 0.0f),
                                    });
                                }
                            }
                            if (binding.TryGetProperty("triggers", out JsonElement triggers) && triggers.ValueKind == JsonValueKind.Array)
                            {
                                foreach (JsonElement trigger in triggers.EnumerateArray())
                                {
                                    entry.Triggers.Add(new InputTriggerEntry
                                    {
                                        Kind = ParseKind(trigger, InputTriggerKind.Down, warnings),
                                        Threshold = GetSingle(trigger, "threshold", 0.5f),
                                        Duration = GetSingle(trigger, "duration", 0.3f),
                                    });
                                }
                            }
                            asset.Bindings.Add(entry);
                        }
                    }
                    string? path = tools.SaveAsNewAsset(asset, targetFolderVirtual, "IMC_" + name, editorMetadata: null, out _);
                    if (path == null)
                    {
                        warnings.Add($"InputMappingContext '{name}' を書き出せませんでした({targetFolderVirtual})。");
                        continue;
                    }
                    created.Add(path);
                }
            }
            return new Result(created, warnings);
        }

        // 文字列短縮形("SwizzleYX")か { "kind": "..." } のどちらも受ける。
        private static TEnum ParseKind<TEnum>(JsonElement element, TEnum fallback, List<string> warnings) where TEnum : struct, Enum
        {
            string? text = element.ValueKind == JsonValueKind.String
                ? element.GetString()
                : element.TryGetProperty("kind", out JsonElement kind) ? kind.GetString() : null;
            if (string.IsNullOrEmpty(text)) { return fallback; }
            if (Enum.TryParse(text, ignoreCase: true, out TEnum value)) { return value; }
            warnings.Add($"不明な {typeof(TEnum).Name}: '{text}'(既定値にしました)。");
            return fallback;
        }

        private static TEnum ParseEnum<TEnum>(JsonElement element, string property, TEnum fallback, List<string> warnings) where TEnum : struct, Enum
        {
            if (!element.TryGetProperty(property, out JsonElement value) || value.ValueKind != JsonValueKind.String) { return fallback; }
            if (Enum.TryParse(value.GetString(), ignoreCase: true, out TEnum parsed)) { return parsed; }
            warnings.Add($"不明な {typeof(TEnum).Name}: '{value.GetString()}'(既定値にしました)。");
            return fallback;
        }

        private static float GetSingle(JsonElement element, string property, float fallback)
            => element.ValueKind == JsonValueKind.Object && element.TryGetProperty(property, out JsonElement value) && value.ValueKind == JsonValueKind.Number ? value.GetSingle() : fallback; // 文字列短縮形(オブジェクトでない)は既定値
    }
}
