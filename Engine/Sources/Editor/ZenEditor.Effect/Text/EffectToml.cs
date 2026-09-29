using System;
using System.Collections.Generic;
using System.Globalization;
using System.Linq;
using Tomlyn;
using Tomlyn.Model;
using ZenEditor.Effect.Compile;
using ZenEditor.Effect.Modules;
using ZenEditor.Mathematics;

namespace ZenEditor.Effect.Text
{
    /// <summary>
    /// Effect ⇔ TOML(<c>effect.dump</c> / <c>effect.apply</c>。EffectSystem.md §6)。資産本体はバイナリ + ロックのまま、
    /// AI と人間はこのテキストで読み書きする。形:
    /// <code>
    /// bounds_min = [-1.0, -1.0, -1.0]
    /// channels = ["Impacts"]
    /// [[inputs]] name = "Strength"  type = "float"  default = [1.0]  display = "linear_color"(float3 / float4 を色見本 + 強さで編集。省略 = 数値)
    /// [[parts]]  id = "…"  name = "Sparks"  capacity = 512
    ///   [[parts.renderers]]  id = "…"  kind = "sprite"  enabled = true  facing = "velocity"  soft_fade = 0.25  size_scale = 1.0
    ///                        material = "<AssetId>"(省略 = 既定のスプライト)  subuv = [4, 4](列, 行)
    ///                        kind = "mesh"  mesh = "<AssetId>"  orientation = "velocity" | "world" | "camera"(Mesh Renderer)
    ///                        kind = "ribbon"  uv_tiles = 1.0(Ribbon Renderer)
    ///                        lighting = "per_particle" | "per_pixel"(どの kind でも。省略 = unlit)
    ///                        sort = false(奥行きソートしない。省略 = する。Sprite / Mesh)
    ///                        (1 つ以上。並び = 描画順。旧形式 [parts.look] は 1 つの renderer として読む)
    ///   [[parts.spawn]]  kind = "burst"  count = 60  time = 0.0  interval = 0.5
    ///   [[parts.behavior]]  module = "Zen.Lifetime"
    ///     [parts.behavior.params]
    ///     lifetime = { range = [0.4, 0.9] }          # 乱数範囲(スカラ)/ { min = [..], max = [..] }(ベクトル)
    ///     color = [4.0, 2.4, 0.8, 1.0]               # 定数(スカラは数値、ベクトルは配列、bool は true/false)
    ///     alpha = { input = "Strength", capture = "current" }
    ///     hitChannel = { channel = "Impacts" }
    ///     color = { ramp = [[0.0, 1.0, 1.0, 1.0, 1.0], [1.0, 1.0, 0.3, 0.1, 0.0]] }  # [時刻, 値…]
    /// [[references]]  id = "…"  name = "SmokeA"  effect = "<AssetId>"  position = [x, y, z]  rotation = [度…]  scale = 1.0
    ///   [references.inputs]                        # 参照先の Input へ渡す値(書かない Input は参照先の既定値)
    ///   Color = [1.0, 0.2, 0.2, 1.0]               # 定数(4 成分)
    ///   Strength = { input = "Strength" }          # 親の Input(型が同じもの)
    /// </code>
    /// id(Part / 行 / spawner の Guid)は省略可。省略すると新しい Guid を振る(= 乱数の salt が変わる)ので、dump した id は残す。
    /// </summary>
    public static class EffectToml
    {
        public static string Write(EffectAsset asset, EffectModuleLibrary? library = null)
        {
            asset.EnsureShape();
            var root = new TomlTable
            {
                ["bounds_min"] = Vec(asset.BoundsMin.X, asset.BoundsMin.Y, asset.BoundsMin.Z),
                ["bounds_max"] = Vec(asset.BoundsMax.X, asset.BoundsMax.Y, asset.BoundsMax.Z),
            };
            if (asset.Channels.Count > 0)
            {
                var channels = new TomlArray();
                foreach (EffectChannelDef c in asset.Channels)
                {
                    channels.Add(c.Name);
                }
                root["channels"] = channels;
                root["channel_capacity"] = (long)asset.ChannelCapacity;
                root["max_generation"] = (long)asset.MaxGeneration;
            }
            if (asset.Inputs.Count > 0)
            {
                var inputs = new TomlTableArray();
                foreach (EffectInput input in asset.Inputs)
                {
                    var t = new TomlTable
                    {
                        ["name"] = input.Name,
                        ["type"] = TypeName(input.Type),
                        ["default"] = Components(input.Default, EffectTypes.ComponentCount(input.Type)),
                    };
                    if (input.Display != EffectValueDisplay.Value)
                    {
                        t["display"] = "linear_color";
                    }
                    inputs.Add(t);
                }
                root["inputs"] = inputs;
            }

            var parts = new TomlTableArray();
            foreach (EffectPart part in asset.Parts)
            {
                var p = new TomlTable
                {
                    ["id"] = part.Id.ToString(),
                    ["name"] = part.Name,
                    ["enabled"] = part.Enabled,
                    ["capacity"] = (long)part.Capacity,
                };
                var spawn = new TomlTableArray();
                foreach (EffectSpawner s in part.Spawn)
                {
                    var t = new TomlTable { ["id"] = s.Id.ToString(), ["kind"] = SpawnerName(s.Kind), ["enabled"] = s.Enabled };
                    switch (s.Kind)
                    {
                        case EffectSpawnerKind.Rate: t["rate"] = D(s.Rate); break;
                        case EffectSpawnerKind.Burst:
                            t["count"] = (long)s.Count;
                            t["time"] = D(s.Time);
                            t["interval"] = D(s.Interval);
                            break;
                        case EffectSpawnerKind.PerDistance: t["spacing"] = D(s.Spacing); break;
                        case EffectSpawnerKind.FromChannel:
                            t["channel"] = s.Channel;
                            t["count"] = (long)s.Count;
                            break;
                    }
                    spawn.Add(t);
                }
                p["spawn"] = spawn;

                var behavior = new TomlTableArray();
                foreach (EffectModuleInstance m in part.Behavior)
                {
                    var t = new TomlTable { ["id"] = m.Id.ToString(), ["module"] = m.Module, ["enabled"] = m.Enabled };
                    EffectModuleSource? source = null;
                    library?.TryGet(m.Module, out source!);
                    if (m.Params.Count > 0)
                    {
                        var values = new TomlTable();
                        foreach (EffectParamValue v in m.Params)
                        {
                            EffectValueType? type = source?.FindParam(v.Name)?.Type;
                            values[v.Name] = WriteParam(v, type);
                        }
                        t["params"] = values;
                    }
                    behavior.Add(t);
                }
                p["behavior"] = behavior;
                var renderers = new TomlTableArray();
                foreach (EffectRenderer r in part.Renderers)
                {
                    var t = new TomlTable
                    {
                        ["id"] = r.Id.ToString(),
                        ["kind"] = r.Kind switch
                        {
                            EffectRendererKind.Mesh => "mesh",
                            EffectRendererKind.Ribbon => "ribbon",
                            EffectRendererKind.WaterDisplacement => "water",
                            _ => "sprite",
                        },
                        ["enabled"] = r.Enabled,
                    };
                    if (!r.SortByDepth && r.Kind != EffectRendererKind.Ribbon)
                    {
                        t["sort"] = false;
                    }
                    if (r.Lighting != EffectLightingMode.Unlit)
                    {
                        t["lighting"] = r.Lighting == EffectLightingMode.PerParticle ? "per_particle" : "per_pixel";
                    }
                    if (r.Kind == EffectRendererKind.Ribbon)
                    {
                        if (r.RibbonUvTiles != 1f)
                        {
                            t["uv_tiles"] = D(r.RibbonUvTiles);
                        }
                    }
                    else if (r.Kind == EffectRendererKind.WaterDisplacement)
                    {
                        t["profile"] = r.WaterProfile == EffectWaterProfile.Ring ? "ring" : "bump";
                        t["amplitude"] = D(r.WaterAmplitude);
                        if (r.WaterFoam != 0f)
                        {
                            t["foam"] = D(r.WaterFoam);
                        }
                    }
                    else if (r.Kind == EffectRendererKind.Mesh)
                    {
                        if (r.Mesh.IsValid)
                        {
                            t["mesh"] = r.Mesh.Value.ToString();
                        }
                        t["orientation"] = OrientationName(r.Orientation);
                    }
                    else
                    {
                        t["facing"] = r.Facing == EffectSpriteFacing.Velocity ? "velocity" : "camera";
                    }
                    t["soft_fade"] = D(r.SoftFade);
                    if (r.SizeScale != 1f)
                    {
                        t["size_scale"] = D(r.SizeScale);
                    }
                    if (r.Material.IsValid)
                    {
                        t["material"] = r.Material.Value.ToString();
                    }
                    if (r.SubUVColumns > 1 || r.SubUVRows > 1)
                    {
                        t["subuv"] = new TomlArray { (long)r.SubUVColumns, (long)r.SubUVRows };
                    }
                    renderers.Add(t);
                }
                p["renderers"] = renderers;
                parts.Add(p);
            }
            root["parts"] = parts;

            if (asset.References.Count > 0)
            {
                var references = new TomlTableArray();
                foreach (EffectReference r in asset.References)
                {
                    var t = new TomlTable
                    {
                        ["id"] = r.Id.ToString(),
                        ["name"] = r.Name,
                        ["enabled"] = r.Enabled,
                        ["effect"] = r.Effect.ToString(),
                        ["position"] = Vec(r.Position.X, r.Position.Y, r.Position.Z),
                        ["rotation"] = Vec(r.Rotation.X, r.Rotation.Y, r.Rotation.Z),
                        ["scale"] = D(r.Scale),
                    };
                    if (r.Inputs.Count > 0)
                    {
                        var inputs = new TomlTable();
                        foreach (EffectReferenceInput i in r.Inputs)
                        {
                            inputs[i.Name] = i.Source == EffectReferenceInputSource.Input
                                ? new TomlTable { ["input"] = i.Input }
                                : Components(i.Value, 4);
                        }
                        t["inputs"] = inputs;
                    }
                    references.Add(t);
                }
                root["references"] = references;
            }
            return Toml.FromModel(root);
        }

        /// <summary>TOML を読む。失敗は null(理由は <paramref name="diagnostics"/>)。構文・語彙の検査だけで、モジュールの検査は effect.compile が行う。</summary>
        public static EffectAsset? Read(string text, List<EffectDiagnostic> diagnostics)
        {
            TomlTable root;
            try
            {
                root = Toml.ToModel(text);
            }
            catch (Exception ex)
            {
                diagnostics.Add(EffectDiagnostic.Error($"TOML を読めません: {ex.Message}"));
                return null;
            }
            int before = diagnostics.Count(d => d.Severity == EffectDiagnosticSeverity.Error);
            var asset = new EffectAsset();
            if (TryVec3(root, "bounds_min", out Vector3 min, diagnostics)) { asset.BoundsMin = min; }
            if (TryVec3(root, "bounds_max", out Vector3 max, diagnostics)) { asset.BoundsMax = max; }
            if (root.TryGetValue("channels", out object? ch) && ch is TomlArray channels)
            {
                foreach (object? c in channels)
                {
                    asset.Channels.Add(new EffectChannelDef { Name = c?.ToString() ?? string.Empty });
                }
            }
            asset.ChannelCapacity = (int)Long(root, "channel_capacity", asset.ChannelCapacity);
            asset.MaxGeneration = (int)Long(root, "max_generation", asset.MaxGeneration);

            if (root.TryGetValue("inputs", out object? ins))
            {
                foreach (TomlTable t in Tables(ins))
                {
                    string typeName = Str(t, "type", "float");
                    if (!TryTypeName(typeName, out EffectValueType type))
                    {
                        diagnostics.Add(EffectDiagnostic.Error($"inputs: 型 '{typeName}' は使えません(float / float2 / float3 / float4 / int / uint / bool)。"));
                        continue;
                    }
                    string display = Str(t, "display", "value");
                    if (display is not ("value" or "linear_color"))
                    {
                        diagnostics.Add(EffectDiagnostic.Error($"inputs: display '{display}' は使えません(value / linear_color)。"));
                        continue;
                    }
                    asset.Inputs.Add(new EffectInput
                    {
                        Name = Str(t, "name", string.Empty),
                        Type = type,
                        Default = t.TryGetValue("default", out object? d) ? ToVector(d) : default,
                        Display = display == "linear_color" ? EffectValueDisplay.LinearColor : EffectValueDisplay.Value,
                    });
                }
            }

            if (root.TryGetValue("parts", out object? ps))
            {
                foreach (TomlTable t in Tables(ps))
                {
                    var part = new EffectPart
                    {
                        Id = GuidOr(t, "id"),
                        Name = Str(t, "name", "Part"),
                        Enabled = Bool(t, "enabled", true),
                        Capacity = (int)Long(t, "capacity", EffectPart.DefaultCapacity),
                    };
                    if (t.TryGetValue("renderers", out object? rendererTables))
                    {
                        part.Renderers.Clear();
                        foreach (TomlTable r in Tables(rendererTables))
                        {
                            part.Renderers.Add(ReadRenderer(r, part, diagnostics));
                        }
                    }
                    else if (t.TryGetValue("look", out object? lk) && lk is TomlTable look)
                    {
                        part.Renderers.Clear(); // 旧形式(Renderer が 1 つだった時代)
                        part.Renderers.Add(ReadRenderer(look, part, diagnostics));
                    }
                    if (part.Renderers.Count == 0)
                    {
                        diagnostics.Add(EffectDiagnostic.Error($"Part '{part.Name}': renderers が空です(1 つ以上。描かないなら enabled = false)。", part: part.Id));
                        part.Renderers.Add(new EffectRenderer());
                    }
                    if (t.TryGetValue("spawn", out object? sp))
                    {
                        foreach (TomlTable s in Tables(sp))
                        {
                            string kind = Str(s, "kind", "rate");
                            if (!TrySpawner(kind, out EffectSpawnerKind k))
                            {
                                diagnostics.Add(EffectDiagnostic.Error($"Part '{part.Name}': spawn の kind '{kind}' は使えません(rate / burst / per_distance / from_channel)。", part: part.Id));
                                continue;
                            }
                            part.Spawn.Add(new EffectSpawner
                            {
                                Id = GuidOr(s, "id"),
                                Kind = k,
                                Enabled = Bool(s, "enabled", true),
                                Rate = (float)Double(s, "rate", 10.0),
                                Count = (int)Long(s, "count", 10),
                                Time = (float)Double(s, "time", 0.0),
                                Interval = (float)Double(s, "interval", 0.0),
                                Spacing = (float)Double(s, "spacing", 0.1),
                                Channel = Str(s, "channel", string.Empty),
                            });
                        }
                    }
                    if (t.TryGetValue("behavior", out object? bh))
                    {
                        foreach (TomlTable m in Tables(bh))
                        {
                            var instance = new EffectModuleInstance
                            {
                                Id = GuidOr(m, "id"),
                                Module = Str(m, "module", string.Empty),
                                Enabled = Bool(m, "enabled", true),
                            };
                            if (m.TryGetValue("params", out object? pv) && pv is TomlTable values)
                            {
                                foreach ((string name, object? value) in values)
                                {
                                    EffectParamValue? parsed = ReadParam(name, value, part, instance, diagnostics);
                                    if (parsed != null)
                                    {
                                        instance.Params.Add(parsed);
                                    }
                                }
                            }
                            part.Behavior.Add(instance);
                        }
                    }
                    asset.Parts.Add(part);
                }
            }
            if (root.TryGetValue("references", out object? rs))
            {
                foreach (TomlTable t in Tables(rs))
                {
                    var reference = new EffectReference
                    {
                        Id = GuidOr(t, "id"),
                        Name = Str(t, "name", "Reference"),
                        Enabled = Bool(t, "enabled", true),
                        Scale = (float)Double(t, "scale", 1.0),
                    };
                    string effect = Str(t, "effect", string.Empty);
                    if (AssetId.TryParse(effect, out AssetId effectId))
                    {
                        reference.Effect = effectId;
                    }
                    else
                    {
                        diagnostics.Add(EffectDiagnostic.Error($"参照 '{reference.Name}': effect '{effect}' は AssetId ではありません。"));
                    }
                    if (TryVec3(t, "position", out Vector3 position, diagnostics)) { reference.Position = position; }
                    if (TryVec3(t, "rotation", out Vector3 rotation, diagnostics)) { reference.Rotation = rotation; }
                    if (t.TryGetValue("inputs", out object? iv) && iv is TomlTable inputs)
                    {
                        foreach ((string name, object? value) in inputs)
                        {
                            var binding = new EffectReferenceInput { Name = name };
                            switch (value)
                            {
                                case TomlTable link when link.TryGetValue("input", out object? parent):
                                    binding.Source = EffectReferenceInputSource.Input;
                                    binding.Input = parent?.ToString() ?? string.Empty;
                                    break;
                                case bool b:
                                    binding.Value = new Vector4(b ? 1f : 0f, 0f, 0f, 0f);
                                    break;
                                case TomlArray or long or double:
                                    binding.Value = ToVector(value);
                                    break;
                                default:
                                    diagnostics.Add(EffectDiagnostic.Error(
                                        $"参照 '{reference.Name}': Input '{name}' の値は数値・配列・bool か {{ input = \"親の Input\" }} です。"));
                                    continue;
                            }
                            reference.Inputs.Add(binding);
                        }
                    }
                    asset.References.Add(reference);
                }
            }
            return diagnostics.Count(d => d.Severity == EffectDiagnosticSeverity.Error) > before ? null : asset;
        }

        /// <summary>読んだ内容を既存の資産へ移す(資産の同一性 = AssetId は保ったまま中身を置き換える)。</summary>
        public static void CopyInto(EffectAsset from, EffectAsset to)
        {
            to.Inputs = from.Inputs;
            to.Parts = from.Parts;
            to.Channels = from.Channels;
            to.References = from.References;
            to.ChannelCapacity = from.ChannelCapacity;
            to.MaxGeneration = from.MaxGeneration;
            to.BoundsMin = from.BoundsMin;
            to.BoundsMax = from.BoundsMax;
        }

        // -----------------------------------------------------------------------------------------

        private static object WriteParam(EffectParamValue v, EffectValueType? type)
        {
            int n = type is { } known ? EffectTypes.ComponentCount(known) : 4;
            if (type is EffectValueType.Channel || !string.IsNullOrEmpty(v.Channel))
            {
                return new TomlTable(inline: true) { ["channel"] = v.Channel };
            }
            if (v.Stops.Count > 0 || type is EffectValueType.FloatRamp or EffectValueType.ColorRamp)
            {
                int width = type == EffectValueType.FloatRamp ? 1 : 4;
                var stops = new TomlArray();
                foreach (EffectRampStop stop in v.Stops.OrderBy(s => s.Time))
                {
                    var row = new TomlArray { D(stop.Time) };
                    for (int i = 0; i < width; i++)
                    {
                        row.Add(D(stop.Value[i]));
                    }
                    stops.Add(row);
                }
                return new TomlTable(inline: true) { ["ramp"] = stops };
            }
            switch (v.Source)
            {
                case EffectParamSource.Input:
                {
                    var t = new TomlTable(inline: true) { ["input"] = v.Input };
                    if (v.Capture != EffectInputCapture.Default)
                    {
                        t["capture"] = v.Capture == EffectInputCapture.Birth ? "birth" : "current";
                    }
                    return t;
                }
                case EffectParamSource.RandomRange:
                    return n == 1
                        ? new TomlTable(inline: true) { ["range"] = new TomlArray { D(v.Value.X), D(v.Max.X) } }
                        : new TomlTable(inline: true) { ["min"] = Components(v.Value, n), ["max"] = Components(v.Max, n) };
                default:
                    if (type == EffectValueType.Bool)
                    {
                        return v.Value.X != 0f;
                    }
                    if (type is EffectValueType.Int or EffectValueType.Uint)
                    {
                        return (long)v.Value.X;
                    }
                    return n == 1 ? D(v.Value.X) : Components(v.Value, n);
            }
        }

        private static EffectParamValue? ReadParam(string name, object? value, EffectPart part, EffectModuleInstance instance, List<EffectDiagnostic> diagnostics)
        {
            var result = new EffectParamValue { Name = name };
            switch (value)
            {
                case bool b:
                    result.Value = new Vector4(b ? 1f : 0f, 0f, 0f, 0f);
                    return result;
                case long or double:
                    result.Value = new Vector4(Convert.ToSingle(value, CultureInfo.InvariantCulture), 0f, 0f, 0f);
                    return result;
                case TomlArray array:
                    result.Value = ToVector(array);
                    return result;
                case TomlTable t when t.ContainsKey("range"):
                {
                    Vector4 range = ToVector(t["range"]);
                    result.Source = EffectParamSource.RandomRange;
                    result.Value = new Vector4(range.X, 0f, 0f, 0f);
                    result.Max = new Vector4(range.Y, 0f, 0f, 0f);
                    return result;
                }
                case TomlTable t when t.ContainsKey("min") && t.ContainsKey("max"):
                    result.Source = EffectParamSource.RandomRange;
                    result.Value = ToVector(t["min"]);
                    result.Max = ToVector(t["max"]);
                    return result;
                case TomlTable t when t.ContainsKey("input"):
                {
                    result.Source = EffectParamSource.Input;
                    result.Input = t["input"]?.ToString() ?? string.Empty;
                    string capture = t.TryGetValue("capture", out object? c) ? c?.ToString() ?? string.Empty : string.Empty;
                    result.Capture = capture switch
                    {
                        "birth" => EffectInputCapture.Birth,
                        "current" => EffectInputCapture.Current,
                        _ => EffectInputCapture.Default,
                    };
                    return result;
                }
                case TomlTable t when t.ContainsKey("channel"):
                    result.Channel = t["channel"]?.ToString() ?? string.Empty;
                    return result;
                case TomlTable t when t.ContainsKey("ramp") && t["ramp"] is TomlArray rows:
                    foreach (object? row in rows)
                    {
                        if (row is not TomlArray r || r.Count < 2)
                        {
                            diagnostics.Add(EffectDiagnostic.Error($"{instance.Module}.{name}: ramp の行は [時刻, 値…] です。", part: part.Id, module: instance.Id));
                            return null;
                        }
                        var values = new TomlArray();
                        for (int i = 1; i < r.Count; i++)
                        {
                            values.Add(r[i]);
                        }
                        Vector4 v = ToVector(values);
                        if (r.Count == 2)
                        {
                            v = new Vector4(v.X); // FloatRamp は X だけを使うが、全成分に入れておく
                        }
                        result.Stops.Add(new EffectRampStop { Time = Convert.ToSingle(r[0], CultureInfo.InvariantCulture), Value = v });
                    }
                    return result;
                default:
                    diagnostics.Add(EffectDiagnostic.Error(
                        $"{instance.Module}.{name}: 値の形が読めません(数値 / 配列 / bool / {{range}} / {{min,max}} / {{input}} / {{channel}} / {{ramp}})。",
                        part: part.Id, module: instance.Id));
                    return null;
            }
        }

        /// <summary>表の配列(<c>[[x]]</c> と、Tomlyn が短い表に選ぶインライン形 <c>x = [{…}]</c> の両方)。</summary>
        private static IEnumerable<TomlTable> Tables(object? value) => value switch
        {
            TomlTableArray tables => tables,
            TomlArray array => array.OfType<TomlTable>(),
            _ => Enumerable.Empty<TomlTable>(),
        };

        /// <summary>float を最短の 10 進表記で double にする(0.2f が 0.2000000029802322 と出ないように)。読み戻すと同じ float になる。</summary>
        private static double D(float value) => double.Parse(value.ToString("R", CultureInfo.InvariantCulture), CultureInfo.InvariantCulture);

        private static TomlArray Vec(params float[] v)
        {
            var a = new TomlArray();
            foreach (float f in v)
            {
                a.Add(D(f));
            }
            return a;
        }

        private static TomlArray Components(Vector4 v, int n)
        {
            var a = new TomlArray();
            for (int i = 0; i < Math.Clamp(n, 1, 4); i++)
            {
                a.Add(D(v[i]));
            }
            return a;
        }

        private static Vector4 ToVector(object? value)
        {
            var v = new Vector4();
            if (value is TomlArray array)
            {
                for (int i = 0; i < Math.Min(4, array.Count); i++)
                {
                    v[i] = Convert.ToSingle(array[i], CultureInfo.InvariantCulture);
                }
            }
            else if (value is long or double)
            {
                v.X = Convert.ToSingle(value, CultureInfo.InvariantCulture);
            }
            return v;
        }

        private static bool TryVec3(TomlTable t, string key, out Vector3 value, List<EffectDiagnostic> diagnostics)
        {
            value = default;
            if (!t.TryGetValue(key, out object? o))
            {
                return false;
            }
            if (o is not TomlArray a || a.Count != 3)
            {
                diagnostics.Add(EffectDiagnostic.Error($"{key} は [x, y, z] です。"));
                return false;
            }
            Vector4 v = ToVector(a);
            value = new Vector3(v.X, v.Y, v.Z);
            return true;
        }

        private static string Str(TomlTable t, string key, string fallback) =>
            t.TryGetValue(key, out object? o) && o != null ? o.ToString() ?? fallback : fallback;

        private static bool Bool(TomlTable t, string key, bool fallback) =>
            t.TryGetValue(key, out object? o) && o is bool b ? b : fallback;

        private static long Long(TomlTable t, string key, long fallback) =>
            t.TryGetValue(key, out object? o) && o is long or double ? Convert.ToInt64(o, CultureInfo.InvariantCulture) : fallback;

        private static double Double(TomlTable t, string key, double fallback) =>
            t.TryGetValue(key, out object? o) && o is long or double ? Convert.ToDouble(o, CultureInfo.InvariantCulture) : fallback;

        private static EffectRenderer ReadRenderer(TomlTable r, EffectPart part, List<EffectDiagnostic> diagnostics)
        {
            var renderer = new EffectRenderer { Id = GuidOr(r, "id"), Enabled = Bool(r, "enabled", true) };
            string kind = Str(r, "kind", "sprite");
            switch (kind)
            {
                case "sprite": break;
                case "mesh": renderer.Kind = EffectRendererKind.Mesh; break;
                case "ribbon": renderer.Kind = EffectRendererKind.Ribbon; break;
                case "water": renderer.Kind = EffectRendererKind.WaterDisplacement; break;
                default:
                    diagnostics.Add(EffectDiagnostic.Error($"Part '{part.Name}': renderers の kind '{kind}' は使えません(sprite / mesh / ribbon / water)。", part: part.Id));
                    break;
            }
            renderer.Lighting = Str(r, "lighting", Bool(r, "lit", false) ? "per_pixel" : "unlit") switch
            {
                "per_particle" => EffectLightingMode.PerParticle,
                "per_pixel" => EffectLightingMode.PerPixel,
                _ => EffectLightingMode.Unlit,
            };
            renderer.RibbonUvTiles = (float)Double(r, "uv_tiles", renderer.RibbonUvTiles);
            renderer.WaterProfile = Str(r, "profile", "bump") == "ring" ? EffectWaterProfile.Ring : EffectWaterProfile.Bump;
            renderer.WaterAmplitude = (float)Double(r, "amplitude", renderer.WaterAmplitude);
            renderer.WaterFoam = (float)Double(r, "foam", renderer.WaterFoam);
            renderer.SortByDepth = Bool(r, "sort", true);
            string facing = Str(r, "facing", "camera");
            renderer.Facing = facing == "velocity" ? EffectSpriteFacing.Velocity : EffectSpriteFacing.Camera;
            string orientation = Str(r, "orientation", "velocity");
            renderer.Orientation = orientation switch
            {
                "world" => EffectMeshOrientation.World,
                "camera" => EffectMeshOrientation.Camera,
                _ => EffectMeshOrientation.Velocity,
            };
            string mesh = Str(r, "mesh", string.Empty);
            if (mesh.Length > 0)
            {
                if (AssetId.TryParse(mesh, out AssetId meshId))
                {
                    renderer.Mesh = new ZenEditor.Core.Assets.HardAssetId<ZenEditor.Core.Assets.StaticMeshAsset>(meshId);
                }
                else
                {
                    diagnostics.Add(EffectDiagnostic.Error($"Part '{part.Name}': renderers.mesh '{mesh}' は AssetId ではありません。", part: part.Id));
                }
            }
            renderer.SoftFade = (float)Double(r, "soft_fade", renderer.SoftFade);
            renderer.SizeScale = (float)Double(r, "size_scale", renderer.SizeScale);
            if (r.TryGetValue("subuv", out object? subUv) && subUv is TomlArray grid && grid.Count == 2)
            {
                renderer.SubUVColumns = Math.Max(1, (int)Convert.ToInt64(grid[0], CultureInfo.InvariantCulture));
                renderer.SubUVRows = Math.Max(1, (int)Convert.ToInt64(grid[1], CultureInfo.InvariantCulture));
            }
            string material = Str(r, "material", string.Empty);
            if (material.Length > 0)
            {
                if (AssetId.TryParse(material, out AssetId id))
                {
                    renderer.Material = new ZenEditor.Core.Assets.HardAssetId<ZenEditor.Material.MaterialAsset>(id);
                }
                else
                {
                    diagnostics.Add(EffectDiagnostic.Error($"Part '{part.Name}': renderers.material '{material}' は AssetId ではありません。", part: part.Id));
                }
            }
            return renderer;
        }

        private static string OrientationName(EffectMeshOrientation orientation) => orientation switch
        {
            EffectMeshOrientation.World => "world",
            EffectMeshOrientation.Camera => "camera",
            _ => "velocity",
        };

        private static Guid GuidOr(TomlTable t, string key) =>
            t.TryGetValue(key, out object? o) && Guid.TryParse(o?.ToString(), out Guid g) ? g : Guid.NewGuid();

        private static string TypeName(EffectValueType type) => EffectTypes.SlangName(type);

        private static bool TryTypeName(string name, out EffectValueType type) =>
            EffectModuleParser.TryParseValueType(name, out type) && !EffectTypes.IsRamp(type) && type != EffectValueType.Channel;

        private static string SpawnerName(EffectSpawnerKind kind) => kind switch
        {
            EffectSpawnerKind.Rate => "rate",
            EffectSpawnerKind.Burst => "burst",
            EffectSpawnerKind.PerDistance => "per_distance",
            _ => "from_channel",
        };

        private static bool TrySpawner(string name, out EffectSpawnerKind kind)
        {
            switch (name)
            {
                case "rate": kind = EffectSpawnerKind.Rate; return true;
                case "burst": kind = EffectSpawnerKind.Burst; return true;
                case "per_distance": kind = EffectSpawnerKind.PerDistance; return true;
                case "from_channel": kind = EffectSpawnerKind.FromChannel; return true;
                default: kind = default; return false;
            }
        }
    }
}
