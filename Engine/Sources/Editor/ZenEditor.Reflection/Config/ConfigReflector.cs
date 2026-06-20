using System;
using System.Collections;
using System.Collections.Generic;
using System.Linq;
using System.Reflection;

namespace ZenEditor.Reflection.Config
{
    /// <summary>設定クラスのスキーマ(PropertyGrid 用)。</summary>
    public sealed record ConfigSchema(TypeRegistry Registry, ZnClass Root, string Section);

    /// <summary>
    /// C# の設定クラス([Config] 付き)を、PropertyGrid が解釈する <see cref="ZnClass"/>/<see cref="StructValue"/>
    /// へ橋渡しする。System.Reflection で C# 型を歩いてスキーマと値を構築し、編集結果を C# へ書き戻す。
    /// </summary>
    public static class ConfigReflector
    {
        private const BindingFlags Members = BindingFlags.Public | BindingFlags.Instance;

        /// <summary>[Config] が付いた読み書き可能プロパティ。</summary>
        public static IReadOnlyList<PropertyInfo> ConfigProperties(Type type) =>
            type.GetProperties(Members)
                .Where(p => p.CanRead && p.CanWrite && p.GetCustomAttribute<ConfigAttribute>() != null)
                .ToArray();

        // ===== スキーマ構築 =====

        public static ConfigSchema BuildSchema(Type type)
        {
            var types = new List<ZnType>();
            var registered = new HashSet<string>();
            ZnClass root = BuildClass(type, types, registered);
            string section = type.GetCustomAttribute<ConfigSectionAttribute>()?.Path ?? type.Name;
            return new ConfigSchema(new TypeRegistry("config", types), root, section);
        }

        private static ZnClass BuildClass(Type type, List<ZnType> types, HashSet<string> registered)
        {
            var fields = new List<Property>();
            foreach (PropertyInfo p in ConfigProperties(type))
            {
                ConfigAttribute cfg = p.GetCustomAttribute<ConfigAttribute>()!;
                fields.Add(new Property
                {
                    Name = p.Name,
                    DisplayName = cfg.DisplayName,
                    Category = cfg.Category ?? string.Empty,
                    Type = BuildTypeRef(p.PropertyType, types, registered),
                    Flags = cfg.ReadOnly ? PropertyFlags.ReadOnly : PropertyFlags.None,
                    Meta = BuildMeta(cfg),
                });
            }
            return new ZnClass { Id = TypeIdOf(type), Name = type.Name, Fields = fields };
        }

        private static IReadOnlyDictionary<string, string> BuildMeta(ConfigAttribute cfg)
        {
            var meta = new Dictionary<string, string>();
            if (!double.IsNaN(cfg.Min)) { meta["ClampMin"] = cfg.Min.ToString(System.Globalization.CultureInfo.InvariantCulture); }
            if (!double.IsNaN(cfg.Max)) { meta["ClampMax"] = cfg.Max.ToString(System.Globalization.CultureInfo.InvariantCulture); }
            if (cfg.Tooltip != null) { meta["ToolTip"] = cfg.Tooltip; }
            return meta;
        }

        private static ZnTypeRef BuildTypeRef(Type t, List<ZnType> types, HashSet<string> registered)
        {
            if (t == typeof(bool)) return ZnTypeRef.Bool;
            if (t == typeof(float)) return ZnTypeRef.Float;
            if (t == typeof(double)) return ZnTypeRef.Double;
            if (t == typeof(string)) return ZnTypeRef.String;
            if (IsIntegral(t)) return ZnTypeRef.Int;

            if (t.IsEnum)
            {
                RegisterEnum(t, types, registered);
                return ZnTypeRef.Enum(TypeIdOf(t).Value);
            }

            if (TryGetElementType(t, out Type? elem))
            {
                return ZnTypeRef.Array(BuildTypeRef(elem!, types, registered));
            }

            if (t.IsClass || (t.IsValueType && !t.IsPrimitive))
            {
                RegisterStruct(t, types, registered);
                return ZnTypeRef.Struct(TypeIdOf(t).Value);
            }

            return ZnTypeRef.String; // フォールバック(未対応は文字列扱い)
        }

        private static void RegisterEnum(Type t, List<ZnType> types, HashSet<string> registered)
        {
            if (!registered.Add(TypeIdOf(t).Value)) return;
            var entries = new List<ZnEnumEntry>();
            foreach (object v in Enum.GetValues(t))
            {
                entries.Add(new ZnEnumEntry { Name = Enum.GetName(t, v) ?? v.ToString()!, Value = Convert.ToInt64(v) });
            }
            types.Add(new ZnEnum { Id = TypeIdOf(t), Name = t.Name, IsFlags = t.GetCustomAttribute<FlagsAttribute>() != null, Entries = entries });
        }

        private static void RegisterStruct(Type t, List<ZnType> types, HashSet<string> registered)
        {
            if (!registered.Add(TypeIdOf(t).Value)) return;
            var fields = new List<Property>();
            foreach (PropertyInfo p in ConfigProperties(t))
            {
                ConfigAttribute cfg = p.GetCustomAttribute<ConfigAttribute>()!;
                fields.Add(new Property
                {
                    Name = p.Name,
                    DisplayName = cfg.DisplayName,
                    Category = cfg.Category ?? string.Empty,
                    Type = BuildTypeRef(p.PropertyType, types, registered),
                    Meta = BuildMeta(cfg),
                });
            }
            types.Add(new ZnStruct { Id = TypeIdOf(t), Name = t.Name, Fields = fields });
        }

        // ===== 値: C# インスタンス → StructValue =====

        public static StructValue ReadValues(object instance)
        {
            var sv = new StructValue();
            foreach (PropertyInfo p in ConfigProperties(instance.GetType()))
            {
                sv.Fields[p.Name] = ToValue(p.PropertyType, p.GetValue(instance));
            }
            return sv;
        }

        private static PropertyValue ToValue(Type t, object? value)
        {
            if (t == typeof(bool)) return new ScalarValue(value is true);
            if (t == typeof(string)) return new ScalarValue(value as string ?? string.Empty);
            if (t == typeof(float) || t == typeof(double)) return new ScalarValue(value == null ? 0.0 : Convert.ToDouble(value));
            if (IsIntegral(t)) return new ScalarValue(value == null ? 0L : Convert.ToInt64(value));
            if (t.IsEnum) return new EnumValue(value == null ? 0 : Convert.ToInt64(value));

            if (TryGetElementType(t, out Type? elem) && value is IEnumerable list)
            {
                var arr = new ArrayValue();
                foreach (object? item in list)
                {
                    arr.Items.Add(ToValue(elem!, item));
                }
                return arr;
            }

            if (value != null && (t.IsClass || t.IsValueType))
            {
                var sv = new StructValue();
                foreach (PropertyInfo p in ConfigProperties(t))
                {
                    sv.Fields[p.Name] = ToValue(p.PropertyType, p.GetValue(value));
                }
                return sv;
            }
            return new ScalarValue(string.Empty);
        }

        // ===== 値: StructValue → C# インスタンスへ書き戻し =====

        public static void WriteValues(object instance, StructValue values)
        {
            foreach (PropertyInfo p in ConfigProperties(instance.GetType()))
            {
                if (values.Field(p.Name) is { } fieldValue)
                {
                    p.SetValue(instance, FromValue(p.PropertyType, fieldValue, p.GetValue(instance)));
                }
            }
        }

        private static object? FromValue(Type t, PropertyValue value, object? current)
        {
            if (value is ScalarValue s)
            {
                if (t == typeof(bool)) return s.AsBool();
                if (t == typeof(string)) return s.AsString();
                if (t == typeof(float)) return (float)s.AsDouble();
                if (t == typeof(double)) return s.AsDouble();
                if (IsIntegral(t)) return Convert.ChangeType(s.AsInt(), t);
            }
            if (value is EnumValue e && t.IsEnum) return Enum.ToObject(t, e.Underlying);

            if (value is ArrayValue a && TryGetElementType(t, out Type? elem))
            {
                var listType = typeof(List<>).MakeGenericType(elem!);
                var list = (IList)Activator.CreateInstance(listType)!;
                foreach (PropertyValue item in a.Items)
                {
                    list.Add(FromValue(elem!, item, null));
                }
                return t.IsArray ? ToArray(list, elem!) : list;
            }

            if (value is StructValue sv && (t.IsClass || t.IsValueType))
            {
                object target = current ?? Activator.CreateInstance(t)!;
                WriteValues(target, sv);
                return target;
            }
            return current;
        }

        // ===== 共通ヘルパ =====

        public static TypeId TypeIdOf(Type t) => new(t.FullName ?? t.Name);

        private static bool IsIntegral(Type t) =>
            t == typeof(byte) || t == typeof(sbyte) || t == typeof(short) || t == typeof(ushort) ||
            t == typeof(int) || t == typeof(uint) || t == typeof(long) || t == typeof(ulong);

        private static bool TryGetElementType(Type t, out Type? element)
        {
            element = null;
            if (t == typeof(string)) return false; // string は IEnumerable だが配列扱いしない
            if (t.IsArray) { element = t.GetElementType(); return element != null; }
            if (t.IsGenericType && (t.GetGenericTypeDefinition() == typeof(List<>) ||
                                    t.GetGenericTypeDefinition() == typeof(IList<>) ||
                                    t.GetGenericTypeDefinition() == typeof(IReadOnlyList<>)))
            {
                element = t.GetGenericArguments()[0];
                return true;
            }
            return false;
        }

        private static Array ToArray(IList list, Type elem)
        {
            Array arr = Array.CreateInstance(elem, list.Count);
            list.CopyTo(arr, 0);
            return arr;
        }
    }
}
