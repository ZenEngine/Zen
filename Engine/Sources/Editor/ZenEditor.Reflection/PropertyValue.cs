using System;
using System.Collections.Generic;
using System.Globalization;

namespace ZenEditor.Reflection
{
    /// <summary>
    /// プロパティの値(variant)。エディタが権威として保持する「ドキュメント」側のデータ。
    /// 形は対応する <see cref="ZnTypeRef"/> に従う。複数選択で値が割れている場合は <see cref="IsMultiple"/>。
    /// </summary>
    public abstract class PropertyValue
    {
        /// <summary>複数選択時、対象間で値が一致しない("複数の値"表示)。</summary>
        public bool IsMultiple { get; set; }

        public abstract PropertyValue Clone();
    }

    /// <summary>Bool/Int/Float/Double/String/Name のスカラ値。実体は boxed で保持する。</summary>
    public sealed class ScalarValue : PropertyValue
    {
        public object? Boxed { get; set; }

        public ScalarValue() { }
        public ScalarValue(object? boxed) { Boxed = boxed; }

        public bool AsBool() => Boxed is bool b && b;
        public long AsInt() => Boxed switch
        {
            long l => l,
            int i => i,
            _ => 0,
        };
        public double AsDouble() => Boxed switch
        {
            double d => d,
            float f => f,
            long l => l,
            int i => i,
            _ => 0,
        };
        public string AsString() => Boxed as string ?? string.Empty;

        public override string ToString() =>
            Boxed switch
            {
                null => "<null>",
                IFormattable f => f.ToString(null, CultureInfo.InvariantCulture),
                _ => Boxed.ToString() ?? string.Empty,
            };

        public override PropertyValue Clone() => new ScalarValue(Boxed) { IsMultiple = IsMultiple };
    }

    /// <summary>Enum 値。underlying 整数で保持し、表示は <see cref="ZnEnum"/> から引く。</summary>
    public sealed class EnumValue : PropertyValue
    {
        public long Underlying { get; set; }

        public EnumValue() { }
        public EnumValue(long underlying) { Underlying = underlying; }

        public override PropertyValue Clone() => new EnumValue(Underlying) { IsMultiple = IsMultiple };
    }

    /// <summary>構造体値。フィールド名→値。順序はスキーマ(<see cref="ZnStruct.Fields"/>)に従う。</summary>
    public sealed class StructValue : PropertyValue
    {
        public Dictionary<string, PropertyValue> Fields { get; } =
            new(StringComparer.Ordinal);

        public PropertyValue? Field(string name) =>
            Fields.TryGetValue(name, out PropertyValue? v) ? v : null;

        public override PropertyValue Clone()
        {
            var copy = new StructValue { IsMultiple = IsMultiple };
            foreach (KeyValuePair<string, PropertyValue> kv in Fields)
            {
                copy.Fields[kv.Key] = kv.Value.Clone();
            }
            return copy;
        }
    }

    /// <summary>配列値。要素の並びを保持(挿入/削除/並べ替え対象)。</summary>
    public sealed class ArrayValue : PropertyValue
    {
        public List<PropertyValue> Items { get; } = new();

        public override PropertyValue Clone()
        {
            var copy = new ArrayValue { IsMultiple = IsMultiple };
            foreach (PropertyValue item in Items)
            {
                copy.Items.Add(item.Clone());
            }
            return copy;
        }
    }

    /// <summary>オブジェクト参照値。実体 Id と表示名/クラスを持つ(ピッカー用)。</summary>
    public sealed class ObjectRefValue : PropertyValue
    {
        public ulong Id { get; set; }
        public string? Display { get; set; }
        public string? ClassId { get; set; }

        public bool IsNull => Id == 0;

        public override PropertyValue Clone() =>
            new ObjectRefValue { Id = Id, Display = Display, ClassId = ClassId, IsMultiple = IsMultiple };
    }
}
