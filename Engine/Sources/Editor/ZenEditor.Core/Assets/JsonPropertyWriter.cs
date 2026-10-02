using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.Globalization;
using System.Linq;
using System.Reflection;
using System.Text.Json.Nodes;
using ZenEditor.Mathematics;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// JSON の値をオブジェクトの「詳細パネルで編集できる面」(public 読み書き・<c>Browsable(false)</c> でない)へ書く。
    /// エディタ外からアセットやノードの設定を変える Operation(material.create / texture.set)が共有する。
    /// 値の書き方: string / bool / 数値 / enum は名前 / <see cref="LinearColor"/> は [r,g,b(,a)] /
    /// アセット参照(<c>HardAssetId&lt;T&gt;</c>・<see cref="AssetId"/>)は仮想パス(空文字・null で未設定)。
    /// </summary>
    public static class JsonPropertyWriter
    {
        /// <summary>仮想パス → AssetId。期待する型(<c>HardAssetId&lt;T&gt;</c> の T、AssetId なら null)と合わなければ null。</summary>
        public delegate AssetId? AssetResolver(string virtualPath, Type? expectedAssetType, out string? error);

        /// <summary>詳細パネルで編集できる面(public 読み書き・<c>Browsable(false)</c> でない)へ JSON の値を書く。</summary>
        public static void Apply(object target, string label, JsonObject values, AssetResolver resolveAsset, List<string> problems)
        {
            Type type = target.GetType();
            foreach (KeyValuePair<string, JsonNode?> entry in values)
            {
                PropertyInfo? property = type.GetProperty(entry.Key, BindingFlags.Public | BindingFlags.Instance | BindingFlags.IgnoreCase);
                bool editable = property != null && property.CanWrite && property.SetMethod!.IsPublic
                    && property.GetCustomAttribute<BrowsableAttribute>()?.Browsable != false;
                // 編集座標は詳細パネルに出ないが、配置の指定として受け付ける。
                bool layout = property != null && property.Name is "EditorX" or "EditorY";
                if (property == null || !(editable || layout))
                {
                    string known = string.Join(", ", type.GetProperties(BindingFlags.Public | BindingFlags.Instance)
                        .Where(p => p.CanWrite && p.SetMethod!.IsPublic && p.GetCustomAttribute<BrowsableAttribute>()?.Browsable != false)
                        .Select(p => p.Name));
                    problems.Add($"{label}: unknown or read-only property '{entry.Key}' (editable: {known})");
                    continue;
                }
                if (!TryConvert(entry.Value, property.PropertyType, resolveAsset, out object? value, out string? error))
                {
                    problems.Add($"{label}.{property.Name}: {error}");
                    continue;
                }
                property.SetValue(target, value);
            }
        }

        private static bool TryConvert(JsonNode? json, Type type, AssetResolver resolveAsset, out object? value, out string? error)
        {
            value = null;
            error = null;
            if (type == typeof(string))
            {
                if (json is JsonValue v && v.TryGetValue(out string? s))
                {
                    value = s;
                    return true;
                }
                error = "expected a string";
                return false;
            }
            if (type == typeof(bool))
            {
                if (json is JsonValue v && v.TryGetValue(out bool b))
                {
                    value = b;
                    return true;
                }
                error = "expected true/false";
                return false;
            }
            if (type == typeof(float) || type == typeof(double) || type == typeof(int) || type == typeof(uint))
            {
                if (!TryGetDouble(json, out double d))
                {
                    error = "expected a number";
                    return false;
                }
                if ((type == typeof(int) || type == typeof(uint)) && d != Math.Floor(d))
                {
                    error = "expected an integer";
                    return false;
                }
                if (type == typeof(uint) && d < 0)
                {
                    error = "expected a non-negative integer";
                    return false;
                }
                value = Convert.ChangeType(d, type, CultureInfo.InvariantCulture);
                return true;
            }
            if (type.IsEnum)
            {
                if (json is JsonValue v && v.TryGetValue(out string? name)
                    && Enum.TryParse(type, name, ignoreCase: true, out object? parsed) && Enum.IsDefined(type, parsed!))
                {
                    value = parsed;
                    return true;
                }
                error = $"{json?.ToJsonString() ?? "null"} is not one of {string.Join(", ", Enum.GetNames(type))}";
                return false;
            }
            if (type == typeof(LinearColor))
            {
                if (json is JsonArray array && array.Count is 3 or 4)
                {
                    var c = new float[4] { 0, 0, 0, 1 };
                    for (int i = 0; i < array.Count; i++)
                    {
                        if (!TryGetFloat(array[i], out c[i]))
                        {
                            error = "expected [r, g, b] or [r, g, b, a] numbers";
                            return false;
                        }
                    }
                    value = new LinearColor(c[0], c[1], c[2], c[3]);
                    return true;
                }
                error = "expected [r, g, b] or [r, g, b, a]";
                return false;
            }
            bool isHard = type.IsGenericType && type.GetGenericTypeDefinition() == typeof(HardAssetId<>);
            if (isHard || type == typeof(AssetId))
            {
                Type? expected = isHard ? type.GetGenericArguments()[0] : null;
                if (json == null || (json is JsonValue empty && empty.TryGetValue(out string? e) && e.Length == 0))
                {
                    value = isHard ? Activator.CreateInstance(type, AssetId.Empty) : AssetId.Empty;
                    return true;
                }
                if (json is not JsonValue pathValue || !pathValue.TryGetValue(out string? path))
                {
                    error = "expected a virtual asset path string";
                    return false;
                }
                AssetId? id = resolveAsset(path, expected, out string? resolveError);
                if (id == null)
                {
                    error = resolveError ?? $"asset not found: {path}";
                    return false;
                }
                value = isHard ? Activator.CreateInstance(type, id.Value) : id.Value;
                return true;
            }
            error = $"properties of type {type.Name} cannot be set from JSON";
            return false;
        }

        public static bool TryGetDouble(JsonNode? json, out double value)
        {
            value = 0;
            return json is JsonValue v && v.TryGetValue(out value);
        }

        public static bool TryGetFloat(JsonNode? json, out float value)
        {
            bool ok = TryGetDouble(json, out double d);
            value = (float)d;
            return ok;
        }
    }
}
