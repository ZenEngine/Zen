using System;
using System.Collections.Generic;
using System.Linq;
using ZenEditor.Effect;
using ZenEditor.EffectEditor.ViewModels;
using ZenEditor.Mathematics;
using ZenEditor.Reflection;

namespace ZenEditor.EffectEditor.Properties
{
    /// <summary>
    /// 右の詳細パネル(共通の <c>DetailPanel</c>)に渡す対象。値の入れ物は名前で引く。<see cref="Details"/> は customization が
    /// 独自の行(Input の表・ピッカー・Detach)を組むときに使う Effect 側の VM(書き込みはこの VM → Document の操作)。
    /// </summary>
    public sealed class EffectDetailTarget : IPropertyTarget
    {
        public required EffectDetails Details { get; init; }

        public required EffectEditorViewModel Editor { get; init; }

        internal Dictionary<string, IValueSlot> Slots { get; } = new(StringComparer.Ordinal);

        public IValueSlot Slot(Property field) => Slots[field.Name];
    }

    /// <summary>右の詳細パネルの 1 回分: クラス(フィールドの記述)・対象・構造の鍵(変われば組み直す。値だけの変化は読み直し)。</summary>
    public sealed record EffectDetailSpec(ZnClass Class, EffectDetailTarget Target, string ShapeKey);

    /// <summary>
    /// Effect の詳細 VM(<see cref="EffectDetails"/>)→ 共通の詳細パネルのフィールドと値の入れ物。行の見た目・部品・検索・列幅は
    /// レベルの Details と同じになる。値の読み書きは VM のプロパティ経由(= 今までと同じ Document の操作・Undo)。
    /// クラスの Id は customization の引き当てに使う(<see cref="ClassIds"/>)。
    /// </summary>
    public static class EffectDetailSpecs
    {
        public static class ClassIds
        {
            public const string Root = "Effect.Root";
            public const string Part = "Effect.Part";
            public const string Renderer = "Effect.Renderer";
            public const string Spawner = "Effect.Spawner";
            public const string Reference = "Effect.Reference";
            public const string Module = "Effect.Module";
        }

        public static EffectDetailSpec? Build(EffectDetails? details, EffectEditorViewModel editor)
        {
            if (details == null)
            {
                return null;
            }
            var target = new EffectDetailTarget { Details = details, Editor = editor };
            var fields = new List<Property>();
            string classId;
            string title;
            string shape;
            switch (details)
            {
                case EffectRootDetails root:
                    classId = ClassIds.Root;
                    title = "Effect";
                    AddVector3(fields, target, "boundsMin", "Bounds min (m)", "Bounds",
                        () => root.Document.Asset.BoundsMin, v => root.Document.SetBounds(v, root.Document.Asset.BoundsMax));
                    AddVector3(fields, target, "boundsMax", "Bounds max (m)", "Bounds",
                        () => root.Document.Asset.BoundsMax, v => root.Document.SetBounds(root.Document.Asset.BoundsMin, v));
                    if (root.HasChannels)
                    {
                        AddInt(fields, target, "channelCapacity", "Events / frame", "Channels", () => (long)root.ChannelCapacity,
                            v => root.ChannelCapacity = v, min: 1, tip: "Capacity of each channel per frame (overflow is counted)");
                        AddInt(fields, target, "maxGeneration", "Max generation", "Channels", () => (long)root.MaxGeneration,
                            v => root.MaxGeneration = v, min: 1, max: 16, tip: "Chains of events (particle → event → particle …) stop after this many steps");
                    }
                    shape = string.Join(",", root.Inputs.Select(i => $"{i.Name}:{i.Type}:{i.Display}"))
                        + "|" + string.Join(",", root.Channels.Select(c => c.Name));
                    break;

                case EffectPartDetails part:
                    classId = ClassIds.Part;
                    title = "Part";
                    AddString(fields, target, "name", "Name", "Part", () => part.Name, v => part.Name = v);
                    AddInt(fields, target, "capacity", "Max particles", "Part", () => (long)part.Capacity, v => part.Capacity = v, min: 1);
                    AddBool(fields, target, "enabled", "Enabled", "Part", () => part.Enabled, v => part.Enabled = v);
                    shape = string.Empty;
                    break;

                case EffectRendererDetails renderer:
                {
                    classId = ClassIds.Renderer;
                    bool mesh = renderer.Kind == EffectRendererKind.Mesh;
                    bool ribbon = renderer.Kind == EffectRendererKind.Ribbon;
                    title = renderer.Header;
                    string category = title;
                    AddBool(fields, target, "enabled", "Enabled", category, () => renderer.Enabled, v => renderer.Enabled = v);
                    if (renderer.Kind == EffectRendererKind.WaterDisplacement)
                    {
                        // 水面変位(River.md §11): 画面には描かない = マテリアル・ライティング・ソートは無い。
                        AddEnum<EffectWaterProfile>(fields, target, "waterProfile", "Profile", category, () => renderer.WaterProfile,
                            v => renderer.WaterProfile = v); // Bump = 滑らかな丘(航跡)/ Ring = 波頭+内側の谷(Size を時間で広げる = 波紋)
                        AddFloat(fields, target, "waterAmplitude", "Amplitude (m)", category, () => renderer.WaterAmplitude, v => renderer.WaterAmplitude = v,
                            uiMax: 0.3, tip: "Height of one particle = Color.a × this (negative = dent). Displaces the water surface near the camera");
                        AddFloat(fields, target, "waterFoam", "Foam", category, () => renderer.WaterFoam, v => renderer.WaterFoam = v,
                            uiMax: 1, tip: "Foam added by one particle = Color.a × this (whitecaps on the crest / wake). Negative pushes foam away. 0 = none");
                        AddFloat(fields, target, "sizeScale", "Radius scale", category, () => renderer.SizeScale, v => renderer.SizeScale = v,
                            min: 0, uiMax: 4, tip: "Radius = particle Size.x × this / 2");
                        shape = title;
                        break;
                    }
                    AddEnum<EffectLightingMode>(fields, target, "lighting", "Lighting", category, () => renderer.Lighting, v => renderer.Lighting = v);
                    if (!ribbon)
                    {
                        AddBool(fields, target, "sortByDepth", "Sort by depth", category, () => renderer.SortByDepth, v => renderer.SortByDepth = v,
                            tip: "Draw the particles back to front (correct alpha blending). Additive-only renderers can turn this off to save GPU time");
                    }
                    if (ribbon)
                    {
                        AddFloat(fields, target, "sizeScale", "Width scale", category, () => renderer.SizeScale, v => renderer.SizeScale = v,
                            min: 0, uiMax: 4, tip: "Ribbon width = particle Size.x × this");
                        AddFloat(fields, target, "uvTiles", "UV tiles", category, () => renderer.UvTiles, v => renderer.UvTiles = v,
                            min: 0, uiMax: 16, tip: "Texture repeats along one ribbon (u). Particles with the same RibbonId form one ribbon, in birth order");
                    }
                    else if (mesh)
                    {
                        AddEnum<EffectMeshOrientation>(fields, target, "orientation", "Orientation", category, () => renderer.Orientation,
                            v => renderer.Orientation = v);
                        AddFloat(fields, target, "sizeScale", "Size scale", category, () => renderer.SizeScale, v => renderer.SizeScale = v,
                            min: 0, uiMax: 4, tip: "Uniform scale of the mesh = particle Size.x × this");
                    }
                    else
                    {
                        AddEnum<EffectSpriteFacing>(fields, target, "facing", "Facing", category, () => renderer.Facing, v => renderer.Facing = v);
                        AddFloat(fields, target, "sizeScale", "Size scale", category, () => renderer.SizeScale, v => renderer.SizeScale = v,
                            min: 0, uiMax: 4, tip: "Multiplies the particle size for this renderer (e.g. a large soft glow around a small core)");
                    }
                    AddFloat(fields, target, "softFade", "Soft fade (m)", category, () => renderer.SoftFade, v => renderer.SoftFade = v,
                        min: 0, uiMax: 2, tip: "Fade near surfaces behind the particle (0 = off)");
                    if (!mesh)
                    {
                        AddInt(fields, target, "subUVColumns", "SubUV columns", "Flipbook", () => (long)renderer.SubUVColumns,
                            v => renderer.SubUVColumns = v, min: 1, max: 64, tip: "Flipbook grid of the material's texture (1 × 1 = off)");
                        AddInt(fields, target, "subUVRows", "SubUV rows", "Flipbook", () => (long)renderer.SubUVRows,
                            v => renderer.SubUVRows = v, min: 1, max: 64);
                    }
                    shape = title;
                    break;
                }

                case EffectSpawnerDetails spawner:
                    classId = ClassIds.Spawner;
                    title = "Spawner";
                    AddEnum<EffectSpawnerKind>(fields, target, "kind", "Kind", "Spawner", () => spawner.Kind, v => spawner.Kind = v);
                    if (spawner.IsRate)
                    {
                        AddFloat(fields, target, "rate", "Per second", "Spawner", () => spawner.Rate, v => spawner.Rate = v, min: 0);
                    }
                    if (spawner.UsesCount)
                    {
                        AddInt(fields, target, "count", "Count", "Spawner", () => (long)spawner.Count, v => spawner.Count = v, min: 0);
                    }
                    if (spawner.IsBurst)
                    {
                        AddFloat(fields, target, "time", "At (s)", "Spawner", () => spawner.Time, v => spawner.Time = v, min: 0);
                        AddFloat(fields, target, "interval", "Repeat every (s)", "Spawner", () => spawner.Interval, v => spawner.Interval = v,
                            min: 0, tip: "0 = once");
                    }
                    if (spawner.IsPerDistance)
                    {
                        AddFloat(fields, target, "spacing", "Spacing (m)", "Spawner", () => spawner.Spacing, v => spawner.Spacing = v, min: 0.001);
                    }
                    shape = spawner.Kind.ToString();
                    break;

                case EffectReferenceDetails reference:
                    classId = ClassIds.Reference;
                    title = "Reference";
                    AddString(fields, target, "name", "Name", "Reference", () => reference.Name, v => reference.Name = v);
                    AddBool(fields, target, "enabled", "Enabled", "Reference", () => reference.Enabled, v => reference.Enabled = v);
                    Guid id = reference.ReferenceId;
                    EffectReference? Find() => reference.Document.FindReference(id);
                    AddVector3(fields, target, "position", "Position (m)", "Placement", () => Find()?.Position ?? default,
                        v => reference.Document.EditReference(id, r => r.Position = v));
                    AddVector3(fields, target, "rotation", "Rotation (°)", "Placement", () => Find()?.Rotation ?? default,
                        v => reference.Document.EditReference(id, r => r.Rotation = v));
                    AddFloat(fields, target, "scale", "Scale", "Placement", () => Find()?.Scale ?? 1f,
                        v => reference.Document.EditReference(id, r => r.Scale = (float)Math.Max(0.001, v)), min: 0.001);
                    shape = reference.EffectId + "|" + string.Join(",", reference.Inputs.Select(i => i.Name));
                    break;

                case EffectModuleDetails module:
                    classId = ClassIds.Module;
                    title = module.ModuleId;
                    // パラメータはスタックの行の中で編集する。ここは他に見る場所が無い「どの属性を読み書きするか」だけ
                    // (id・ファイルはスタックの名前のツールチップ)。
                    AddReadOnly(fields, target, "reads", "Reads", "Attributes", module.Reads,
                        tip: "Attributes this module reads (written by an earlier module or at birth)");
                    AddReadOnly(fields, target, "writes", "Writes", "Attributes", module.Writes,
                        tip: "Attributes this module writes (later modules and the look read them)");
                    shape = string.Empty;
                    break;

                default:
                    return null;
            }
            var cls = new ZnClass { Id = classId, Name = title, Fields = fields };
            return new EffectDetailSpec(cls, target, classId + "|" + shape);
        }

        // ---- フィールドと値の入れ物 ----

        private static Property Describe(string name, string display, string category, ZnTypeRef type,
            IReadOnlyDictionary<string, string>? meta = null, bool readOnly = false) => new()
        {
            Name = name,
            DisplayName = display,
            Category = category,
            Type = type,
            Flags = readOnly ? PropertyFlags.ReadOnly : PropertyFlags.None,
            Meta = meta ?? new Dictionary<string, string>(),
        };

        private static Dictionary<string, string> Meta(double? min = null, double? max = null, double? uiMax = null, string? tip = null)
        {
            var meta = new Dictionary<string, string>();
            if (min is { } lo)
            {
                meta["ClampMin"] = lo.ToString(System.Globalization.CultureInfo.InvariantCulture);
            }
            if (max is { } hi)
            {
                meta["ClampMax"] = hi.ToString(System.Globalization.CultureInfo.InvariantCulture);
            }
            if (uiMax is { } soft)
            {
                meta["UIMax"] = soft.ToString(System.Globalization.CultureInfo.InvariantCulture);
            }
            if (tip != null)
            {
                meta["ToolTip"] = tip;
            }
            return meta;
        }

        private static void AddString(List<Property> fields, EffectDetailTarget target, string name, string display, string category,
            Func<string> get, Action<string> set)
        {
            fields.Add(Describe(name, display, category, new ZnTypeRef { Kind = TypeKind.String }));
            target.Slots[name] = new PropertyValueSlot(() => new ScalarValue(get()), v => set((v as ScalarValue)?.AsString() ?? string.Empty));
        }

        private static void AddReadOnly(List<Property> fields, EffectDetailTarget target, string name, string display, string category, string value,
            string? tip = null)
        {
            fields.Add(Describe(name, display, category, new ZnTypeRef { Kind = TypeKind.String }, Meta(tip: tip), readOnly: true));
            target.Slots[name] = new PropertyValueSlot(() => new ScalarValue(value), _ => { });
        }

        private static void AddBool(List<Property> fields, EffectDetailTarget target, string name, string display, string category,
            Func<bool> get, Action<bool> set, string? tip = null)
        {
            fields.Add(Describe(name, display, category, new ZnTypeRef { Kind = TypeKind.Bool }, Meta(tip: tip)));
            target.Slots[name] = new PropertyValueSlot(() => new ScalarValue(get()), v => set((v as ScalarValue)?.AsBool() ?? false));
        }

        private static void AddInt(List<Property> fields, EffectDetailTarget target, string name, string display, string category,
            Func<long> get, Action<double> set, double? min = null, double? max = null, string? tip = null)
        {
            fields.Add(Describe(name, display, category, new ZnTypeRef { Kind = TypeKind.Int }, Meta(min, max, tip: tip)));
            target.Slots[name] = new PropertyValueSlot(() => new ScalarValue(get()), v => set((v as ScalarValue)?.AsInt() ?? 0));
        }

        private static void AddFloat(List<Property> fields, EffectDetailTarget target, string name, string display, string category,
            Func<double> get, Action<double> set, double? min = null, double? uiMax = null, string? tip = null)
        {
            fields.Add(Describe(name, display, category, new ZnTypeRef { Kind = TypeKind.Float }, Meta(min, uiMax: uiMax, tip: tip)));
            target.Slots[name] = new PropertyValueSlot(() => new ScalarValue(get()), v => set((v as ScalarValue)?.AsDouble() ?? 0));
        }

        private static void AddEnum<T>(List<Property> fields, EffectDetailTarget target, string name, string display, string category,
            Func<T> get, Action<T> set) where T : struct, Enum
        {
            fields.Add(Describe(name, display, category, EffectPropertyModel.EnumRef<T>()));
            target.Slots[name] = new PropertyValueSlot(
                () => new EnumValue(Convert.ToInt64(get())),
                v => set((T)Enum.ToObject(typeof(T), (v as EnumValue)?.Underlying ?? 0)));
        }

        private static void AddVector3(List<Property> fields, EffectDetailTarget target, string name, string display, string category,
            Func<Vector3> get, Action<Vector3> set)
        {
            fields.Add(Describe(name, display, category, new ZnTypeRef { Kind = TypeKind.Struct, StructId = "Vector3f" }));
            target.Slots[name] = new EffectValueSlot(
                () => { Vector3 v = get(); return new Vector4(v.X, v.Y, v.Z, 0f); },
                v => set(new Vector3(v.X, v.Y, v.Z)),
                EffectValueType.Float3, EffectValueDisplay.Value);
        }
    }
}
