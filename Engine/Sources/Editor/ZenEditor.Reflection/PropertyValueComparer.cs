using System;

namespace ZenEditor.Reflection
{
    /// <summary>PropertyValue の値等価比較(既定値と一致するか=変更されたかの判定に使う)。</summary>
    public static class PropertyValueComparer
    {
        public static bool Equal(PropertyValue? a, PropertyValue? b)
        {
            if (a is null || b is null)
            {
                return a is null && b is null;
            }
            return (a, b) switch
            {
                (ScalarValue x, ScalarValue y) => ScalarEqual(x.Boxed, y.Boxed),
                (EnumValue x, EnumValue y) => x.Underlying == y.Underlying,
                (ObjectRefValue x, ObjectRefValue y) => x.Id == y.Id,
                (StructValue x, StructValue y) => StructEqual(x, y),
                (ArrayValue x, ArrayValue y) => ArrayEqual(x, y),
                _ => false,
            };
        }

        private static bool ScalarEqual(object? a, object? b)
        {
            if (a is string || b is string)
            {
                return string.Equals(a as string, b as string, StringComparison.Ordinal);
            }
            if (a is bool || b is bool)
            {
                return (a as bool?) == (b as bool?);
            }
            return ToDouble(a) == ToDouble(b);
        }

        private static double ToDouble(object? o) => o switch
        {
            double d => d,
            float f => f,
            long l => l,
            int i => i,
            _ => 0,
        };

        private static bool StructEqual(StructValue x, StructValue y)
        {
            if (x.Fields.Count != y.Fields.Count)
            {
                return false;
            }
            foreach (System.Collections.Generic.KeyValuePair<string, PropertyValue> kv in x.Fields)
            {
                if (!y.Fields.TryGetValue(kv.Key, out PropertyValue? yv) || !Equal(kv.Value, yv))
                {
                    return false;
                }
            }
            return true;
        }

        private static bool ArrayEqual(ArrayValue x, ArrayValue y)
        {
            if (x.Items.Count != y.Items.Count)
            {
                return false;
            }
            for (int i = 0; i < x.Items.Count; i++)
            {
                if (!Equal(x.Items[i], y.Items[i]))
                {
                    return false;
                }
            }
            return true;
        }
    }
}
