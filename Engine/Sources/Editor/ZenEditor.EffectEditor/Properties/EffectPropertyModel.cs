using System;
using System.Collections.Generic;
using System.Linq;
using ZenEditor.Effect;
using ZenEditor.Effect.Compile;
using ZenEditor.Mathematics;
using ZenEditor.Reflection;

namespace ZenEditor.EffectEditor.Properties
{
    /// <summary>
    /// Effect の値(モジュールのパラメータ・Input。型は <see cref="EffectValueType"/>、中身は常に <see cref="Vector4"/>)を、
    /// 共通の詳細パネル(<c>IPropertyEditorRegistry</c>)が扱う「プロパティ」の形へ写す。部品は型と meta で決まる:
    /// float / int / uint(ClampMin 0)/ bool = 組み込みの数値・チェック、float2〜4 = <c>Vector2f</c>〜<c>Vector4f</c>(VectorBox)、
    /// <c>[LinearColor]</c> = <c>LinearColor</c>(色見本 + meta HDR の強さ。float3 は NoAlpha)。
    /// </summary>
    public static class EffectPropertyModel
    {
        private static readonly string[] VectorFields = { "_x", "_y", "_z", "_w" };
        private static readonly string[] ColorFields = { "_r", "_g", "_b", "_a" };

        /// <summary>写し先の型定義(共通パネルは struct 名で部品を選ぶ。列挙は右の詳細パネルの選択肢)。</summary>
        public static TypeRegistry Types { get; } = new("effect", new ZnType[]
        {
            Struct("Vector2f", VectorFields.Take(2)),
            Struct("Vector3f", VectorFields.Take(3)),
            Struct("Vector4f", VectorFields),
            Struct("LinearColor", ColorFields),
            Enum<EffectSpriteFacing>(),
            Enum<EffectMeshOrientation>(),
            Enum<EffectLightingMode>(),
            Enum<EffectSpawnerKind>(),
        });

        /// <summary>C# の列挙 → 共通パネルの列挙(型 Id = 列挙の名前)。</summary>
        public static ZnTypeRef EnumRef<T>() where T : struct, System.Enum => new() { Kind = TypeKind.Enum, EnumId = typeof(T).Name };

        private static ZnEnum Enum<T>() where T : struct, System.Enum => new()
        {
            Id = typeof(T).Name,
            Name = typeof(T).Name,
            Entries = System.Enum.GetValues<T>().Select(v => new ZnEnumEntry { Name = v.ToString(), Value = System.Convert.ToInt64(v) }).ToList(),
        };

        private static ZnStruct Struct(string name, IEnumerable<string> fields) => new()
        {
            Id = name,
            Name = name,
            Fields = fields.Select(f => new Property { Name = f, Type = new ZnTypeRef { Kind = TypeKind.Float } }).ToList(),
        };

        /// <summary>値の記述(表示名・型・meta・既定値)。</summary>
        public static Property Describe(string name, EffectValueType type, EffectValueDisplay display, Vector4 defaultValue)
        {
            var meta = new Dictionary<string, string>();
            ZnTypeRef typeRef;
            if (IsColor(type, display))
            {
                typeRef = new ZnTypeRef { Kind = TypeKind.Struct, StructId = "LinearColor" };
                meta["HDR"] = "true";
                if (type == EffectValueType.Float3)
                {
                    meta["NoAlpha"] = "true";
                }
            }
            else
            {
                typeRef = type switch
                {
                    EffectValueType.Float => new ZnTypeRef { Kind = TypeKind.Float },
                    EffectValueType.Int or EffectValueType.Uint => new ZnTypeRef { Kind = TypeKind.Int },
                    EffectValueType.Bool => new ZnTypeRef { Kind = TypeKind.Bool },
                    EffectValueType.Float2 => new ZnTypeRef { Kind = TypeKind.Struct, StructId = "Vector2f" },
                    EffectValueType.Float3 => new ZnTypeRef { Kind = TypeKind.Struct, StructId = "Vector3f" },
                    EffectValueType.Float4 => new ZnTypeRef { Kind = TypeKind.Struct, StructId = "Vector4f" },
                    _ => throw new ArgumentOutOfRangeException(nameof(type), type, "ランプ / Channel は値の欄を持たない"),
                };
                if (type == EffectValueType.Uint)
                {
                    meta["ClampMin"] = "0";
                }
            }
            return new Property
            {
                Name = name,
                DisplayName = name,
                Type = typeRef,
                Meta = meta,
                Default = ToValue(defaultValue, type, display),
            };
        }

        /// <summary>値の欄を持つ型か(ランプ / Channel は持たない)。</summary>
        public static bool HasValueField(EffectValueType type) =>
            !EffectTypes.IsRamp(type) && type != EffectValueType.Channel;

        public static bool IsColor(EffectValueType type, EffectValueDisplay display) =>
            display == EffectValueDisplay.LinearColor && type is EffectValueType.Float3 or EffectValueType.Float4;

        public static PropertyValue ToValue(Vector4 v, EffectValueType type, EffectValueDisplay display)
        {
            switch (type)
            {
                case EffectValueType.Float:
                    return new ScalarValue((double)v.X);
                case EffectValueType.Int:
                case EffectValueType.Uint:
                    return new ScalarValue((long)v.X);
                case EffectValueType.Bool:
                    return new ScalarValue(v.X != 0f);
            }
            string[] names = IsColor(type, display) ? ColorFields : VectorFields;
            int count = IsColor(type, display) ? 4 : EffectTypes.ComponentCount(type);
            var value = new StructValue();
            for (int i = 0; i < count; i++)
            {
                value.Fields[names[i]] = new ScalarValue((double)v[i]);
            }
            return value;
        }

        /// <summary>
        /// 共通パネルが書いた値 → <see cref="Vector4"/>。struct は書かれた成分だけを <paramref name="current"/> に重ねる
        /// (RGB だけの色の欄は A を書かない)。
        /// </summary>
        public static Vector4 FromValue(PropertyValue value, EffectValueType type, EffectValueDisplay display, Vector4 current)
        {
            Vector4 result = current;
            switch (value)
            {
                case ScalarValue scalar:
                    result.X = type == EffectValueType.Bool ? (scalar.AsBool() ? 1f : 0f) : (float)scalar.AsDouble();
                    if (type == EffectValueType.Uint && result.X < 0f)
                    {
                        result.X = 0f;
                    }
                    return result;
                case StructValue structure:
                    string[] names = IsColor(type, display) ? ColorFields : VectorFields;
                    for (int i = 0; i < names.Length; i++)
                    {
                        if (structure.Field(names[i]) is ScalarValue component)
                        {
                            result[i] = (float)component.AsDouble();
                        }
                    }
                    return result;
                default:
                    return result;
            }
        }

        /// <summary>struct の成分名 → 成分番号(<c>_x</c> / <c>_r</c> = 0 …)。</summary>
        public static int ComponentIndex(string field)
        {
            int index = Array.IndexOf(VectorFields, field);
            return index >= 0 ? index : Array.IndexOf(ColorFields, field);
        }
    }

    /// <summary>
    /// 値 1 つの入れ物(<see cref="IValueSlot"/>)。読み = 現在の値(上書きが無ければ既定値)、書き = Document の操作。
    /// struct の成分へ降りた子の書き込みは、その成分だけを差し替えた値を親へ書く。
    /// </summary>
    internal sealed class EffectValueSlot : IValueSlot
    {
        private readonly Func<Vector4> _read;
        private readonly Action<Vector4> _write;
        private readonly EffectValueType _type;
        private readonly EffectValueDisplay _display;

        public EffectValueSlot(Func<Vector4> read, Action<Vector4> write, EffectValueType type, EffectValueDisplay display)
        {
            _read = read;
            _write = write;
            _type = type;
            _display = display;
        }

        public PropertyValue? Get() => EffectPropertyModel.ToValue(_read(), _type, _display);

        public void Set(PropertyValue value)
        {
            Vector4 current = _read();
            Vector4 next = EffectPropertyModel.FromValue(value, _type, _display, current);
            if (next != current)
            {
                _write(next);
            }
        }

        public IValueSlot Child(Property field)
        {
            int index = EffectPropertyModel.ComponentIndex(field.Name);
            return new PropertyValueSlot(
                () => new ScalarValue((double)_read()[index]),
                value =>
                {
                    Vector4 v = _read();
                    float next = (float)((value as ScalarValue)?.AsDouble() ?? v[index]);
                    if (v[index] != next)
                    {
                        v[index] = next;
                        _write(v);
                    }
                });
        }

        public IValueSlot Element(int index) => throw new NotSupportedException("Effect の値は配列を持たない");
    }
}
