using System;
using System.Collections.Generic;
using System.Linq;
using System.Text.Json.Nodes;
using ZenEditor.Core.Assets;
using ZenEditor.Material.Model;
using ZenEditor.Material.Model.Nodes;
using ZenEditor.Mathematics;

namespace ZenEditor.Material.Authoring
{
    /// <summary>
    /// マテリアルインスタンスの override を<b>パラメータ名</b>で書く(Operation <c>material.instance</c> の中身)。
    /// override のキーは Guid なので、名前は根のグラフのパラメータノードで Guid へ引き直してから書く
    /// (名前は表示用の写しとして一緒に残す)。値に null を渡すとその override を消す(親の値へ戻る)。
    /// </summary>
    public static class MaterialInstanceOverrideSpec
    {
        public sealed record Change(string Kind, string Name, string? Before, string? After);

        /// <summary>
        /// <paramref name="textures"/> / <paramref name="scalars"/> / <paramref name="vectors"/>(名前 → 値)を
        /// <paramref name="instance"/> へ適用する。名前は <paramref name="rootGraph"/>(チェーンの根)で解決する。
        /// 誤りは全部集め、1 つでもあれば何も書かない。
        /// </summary>
        public static IReadOnlyList<Change>? Apply(
            MaterialInstanceAsset instance, MaterialGraph rootGraph,
            JsonObject? textures, JsonObject? scalars, JsonObject? vectors,
            JsonPropertyWriter.AssetResolver resolveAsset, out IReadOnlyList<string> errors)
        {
            var problems = new List<string>();
            MaterialParameterIds.Normalize(rootGraph.Nodes);
            List<IParameterNode> parameters = rootGraph.Nodes.OfType<IParameterNode>().ToList();

            var textureWrites = new List<(Guid Id, string Name, AssetId? Texture)>();
            var scalarWrites = new List<(Guid Id, string Name, float? Value)>();
            var vectorWrites = new List<(Guid Id, string Name, LinearColor? Value)>();

            foreach (KeyValuePair<string, JsonNode?> entry in textures ?? new JsonObject())
            {
                if (!TryFindParameter(parameters, "texture", entry.Key, problems, out Guid id, out string name))
                {
                    continue;
                }
                if (entry.Value == null)
                {
                    textureWrites.Add((id, name, null));
                    continue;
                }
                if (entry.Value is not JsonValue v || !v.TryGetValue(out string? path))
                {
                    problems.Add($"texture '{entry.Key}': expected a virtual asset path or null");
                    continue;
                }
                AssetId? texture = resolveAsset(path, typeof(Texture2DAsset), out string? error);
                if (texture == null)
                {
                    problems.Add($"texture '{entry.Key}': {error ?? "asset not found: " + path}");
                    continue;
                }
                textureWrites.Add((id, name, texture));
            }

            foreach (KeyValuePair<string, JsonNode?> entry in scalars ?? new JsonObject())
            {
                Guid id;
                string name;
                if (string.Equals(entry.Key, MaterialParameterIds.OpacityMaskClipValueName, StringComparison.OrdinalIgnoreCase))
                {
                    if (rootGraph.Output.BlendMode != MaterialBlendMode.Masked)
                    {
                        problems.Add($"scalar '{entry.Key}': the parent material is not Masked");
                        continue;
                    }
                    id = MaterialParameterIds.OpacityMaskClipValueId;
                    name = MaterialParameterIds.OpacityMaskClipValueName;
                }
                else if (!TryFindParameter(parameters, "scalar", entry.Key, problems, out id, out name))
                {
                    continue;
                }
                if (entry.Value == null)
                {
                    scalarWrites.Add((id, name, null));
                    continue;
                }
                if (entry.Value is not JsonValue v || !v.TryGetValue(out double d))
                {
                    problems.Add($"scalar '{entry.Key}': expected a number or null");
                    continue;
                }
                scalarWrites.Add((id, name, (float)d));
            }

            foreach (KeyValuePair<string, JsonNode?> entry in vectors ?? new JsonObject())
            {
                if (!TryFindParameter(parameters, "vector", entry.Key, problems, out Guid id, out string name))
                {
                    continue;
                }
                if (entry.Value == null)
                {
                    vectorWrites.Add((id, name, null));
                    continue;
                }
                if (entry.Value is not JsonArray array || array.Count is not (3 or 4))
                {
                    problems.Add($"vector '{entry.Key}': expected [r, g, b] / [r, g, b, a] or null");
                    continue;
                }
                var c = new float[4] { 0, 0, 0, 1 };
                bool ok = true;
                for (int i = 0; i < array.Count; i++)
                {
                    if (array[i] is not JsonValue component || !component.TryGetValue(out double d))
                    {
                        ok = false;
                        break;
                    }
                    c[i] = (float)d;
                }
                if (!ok)
                {
                    problems.Add($"vector '{entry.Key}': components must be numbers");
                    continue;
                }
                vectorWrites.Add((id, name, new LinearColor(c[0], c[1], c[2], c[3])));
            }

            errors = problems;
            if (problems.Count > 0)
            {
                return null;
            }

            var changes = new List<Change>();
            foreach ((Guid id, string name, AssetId? texture) in textureWrites)
            {
                MaterialTextureOverride? existing = instance.TextureOverrides.FirstOrDefault(o => o.ParameterId == id);
                string? before = existing?.Texture.Value.ToString();
                if (texture == null)
                {
                    instance.TextureOverrides.RemoveAll(o => o.ParameterId == id);
                }
                else if (existing != null)
                {
                    existing.ParameterName = name;
                    existing.Texture = new HardAssetId<Texture2DAsset>(texture.Value);
                }
                else
                {
                    instance.TextureOverrides.Add(new MaterialTextureOverride
                        { ParameterId = id, ParameterName = name, Texture = new HardAssetId<Texture2DAsset>(texture.Value) });
                }
                changes.Add(new Change("texture", name, before, texture?.ToString()));
            }
            foreach ((Guid id, string name, float? value) in scalarWrites)
            {
                MaterialScalarOverride? existing = instance.ScalarOverrides.FirstOrDefault(o => o.ParameterId == id);
                string? before = existing?.Value.ToString(System.Globalization.CultureInfo.InvariantCulture);
                if (value == null)
                {
                    instance.ScalarOverrides.RemoveAll(o => o.ParameterId == id);
                }
                else if (existing != null)
                {
                    existing.ParameterName = name;
                    existing.Value = value.Value;
                }
                else
                {
                    instance.ScalarOverrides.Add(new MaterialScalarOverride { ParameterId = id, ParameterName = name, Value = value.Value });
                }
                changes.Add(new Change("scalar", name, before, value?.ToString(System.Globalization.CultureInfo.InvariantCulture)));
            }
            foreach ((Guid id, string name, LinearColor? value) in vectorWrites)
            {
                MaterialVectorOverride? existing = instance.VectorOverrides.FirstOrDefault(o => o.ParameterId == id);
                string? before = existing?.Value.ToString();
                if (value == null)
                {
                    instance.VectorOverrides.RemoveAll(o => o.ParameterId == id);
                }
                else if (existing != null)
                {
                    existing.ParameterName = name;
                    existing.Value = value.Value;
                }
                else
                {
                    instance.VectorOverrides.Add(new MaterialVectorOverride { ParameterId = id, ParameterName = name, Value = value.Value });
                }
                changes.Add(new Change("vector", name, before, value?.ToString()));
            }
            return changes;
        }

        private static bool TryFindParameter(
            List<IParameterNode> parameters, string kind, string name, List<string> problems, out Guid id, out string canonicalName)
        {
            // 同名・同種のノードは同じ Guid(1 バインディングへ集約)なので、最初の 1 個で決まる。
            IParameterNode? match = parameters.FirstOrDefault(p => p.ParameterKind == kind
                && string.Equals(p.ParameterName, name, StringComparison.OrdinalIgnoreCase));
            if (match == null)
            {
                string known = string.Join(", ", parameters.Where(p => p.ParameterKind == kind).Select(p => p.ParameterName).Distinct());
                problems.Add($"{kind} parameter '{name}' not found in the parent material (available: {(known.Length > 0 ? known : "none")})");
                id = Guid.Empty;
                canonicalName = name;
                return false;
            }
            id = match.ParameterId;
            canonicalName = match.ParameterName;
            return true;
        }
    }
}
