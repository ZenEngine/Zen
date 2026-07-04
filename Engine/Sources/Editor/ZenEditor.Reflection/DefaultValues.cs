namespace ZenEditor.Reflection
{
    /// <summary>
    /// スキーマから既定の <see cref="PropertyValue"/> を生成する。新規オブジェクトの初期値や、
    /// 値未取得時のプレースホルダに使う。struct/enum はレジストリを辿って再帰的に組む。
    /// </summary>
    public static class DefaultValues
    {
        /// <summary>クラスの全フィールド(継承含む)の既定値を持つ <see cref="StructValue"/> を作る。</summary>
        public static StructValue ForClass(TypeRegistry registry, ZnClass cls)
        {
            var sv = new StructValue();
            foreach (Property p in registry.GetAllFields(cls))
            {
                // スキーマ既定(C++ 初期化子)があればそれを使う。無ければ型の 0/空/null。
                sv.Fields[p.Name] = p.Default?.Clone() ?? ForType(registry, p.Type);
            }
            return sv;
        }

        /// <summary>型に応じた既定 <see cref="PropertyValue"/> を作る。</summary>
        public static PropertyValue ForType(TypeRegistry registry, ZnTypeRef type) => type.Kind switch
        {
            TypeKind.Bool => new ScalarValue(false),
            TypeKind.Int => new ScalarValue(0L),
            TypeKind.Float => new ScalarValue(0f),
            TypeKind.Double => new ScalarValue(0d),
            TypeKind.String or TypeKind.Name => new ScalarValue(string.Empty),
            TypeKind.Enum => new EnumValue(FirstEnumValue(registry, type.EnumId)),
            TypeKind.Struct => ForStruct(registry, type.StructId),
            TypeKind.Object => new ObjectRefValue(),
            TypeKind.Array or TypeKind.Set => new ArrayValue(),
            TypeKind.Map => new ArrayValue(), // v1: Map は未対応(空で返す)
            _ => new ScalarValue(null),
        };

        private static StructValue ForStruct(TypeRegistry registry, TypeId? structId)
        {
            var sv = new StructValue();
            if (structId is { } id && registry.FindStruct(id) is { } st)
            {
                foreach (Property f in st.Fields)
                {
                    sv.Fields[f.Name] = f.Default?.Clone() ?? ForType(registry, f.Type);
                }
            }
            return sv;
        }

        private static long FirstEnumValue(TypeRegistry registry, TypeId? enumId)
        {
            if (enumId is { } id && registry.FindEnum(id) is { Entries.Count: > 0 } en)
            {
                return en.Entries[0].Value;
            }
            return 0;
        }
    }
}
