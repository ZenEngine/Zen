using System;
using System.Collections;
using System.Collections.Generic;
using System.ComponentModel;
using System.Linq;
using System.Reflection;

namespace ZenEditor.Reflection.Config
{
    /// <summary>設定クラスのスキーマ(PropertyGrid 用)。</summary>
    public sealed record ConfigSchema(TypeRegistry Registry, ZnClass Root, string Section);

    /// <summary>
    /// 特定 CLR 型のスキーマ/値変換を差し替える拡張点。基盤(Reflection)は上位レイヤの具体型を知らないので、
    /// 上位(Core 等)が自分の型のアダプタを <see cref="ConfigReflector.RegisterAdapter"/> で登録する(依存は下向きのみ)。
    /// 例: <c>AssetId&lt;T&gt;</c> を Guid 文字列スカラとして扱い、ピッカー起動用の meta を付ける。
    /// </summary>
    public interface ITypeAdapter
    {
        bool Handles(Type type);

        /// <summary>スキーマ上の型(例: 文字列)。</summary>
        ZnTypeRef TypeRef(Type type);

        /// <summary>フィールドに足す表示メタ(エディタ選択用など)。不要なら null。</summary>
        IReadOnlyDictionary<string, string>? Meta(Type type);

        PropertyValue ToValue(Type type, object? instance);

        object? FromValue(Type type, PropertyValue value, object? current);
    }

    /// <summary>
    /// C# クラスを、PropertyGrid が解釈する <see cref="ZnClass"/>/<see cref="StructValue"/> へ橋渡しする。
    /// 編集対象は **public な読み書きプロパティ**(opt-out: <see cref="BrowsableAttribute"/> で除外)。表示メタは
    /// C# 標準属性([DisplayName]/[Category]/[Description]/[ReadOnly])+ 独自の数値範囲([Min]/[Max]/[UIMin]/[UIMax])。
    /// </summary>
    public static class ConfigReflector
    {
        private const BindingFlags Members = BindingFlags.Public | BindingFlags.Instance;

        // 上位レイヤが登録する型アダプタ(AssetId 等)。基盤はここを通して具体型を知らずに委譲する。
        private static readonly List<ITypeAdapter> _adapters = new();

        /// <summary>型アダプタを登録する(同型の重複登録は無視)。アプリ/モジュール初期化で 1 度呼ぶ。</summary>
        public static void RegisterAdapter(ITypeAdapter adapter)
        {
            foreach (ITypeAdapter existing in _adapters)
            {
                if (existing.GetType() == adapter.GetType())
                {
                    return;
                }
            }
            _adapters.Add(adapter);
        }

        /// <summary>登録済みアダプタのうち <paramref name="t"/> を扱うもの(無ければ null)。
        /// 設定の TOML 化など、Reflection 以外の値変換経路も同じアダプタを通す。</summary>
        public static ITypeAdapter? AdapterFor(Type t)
        {
            foreach (ITypeAdapter a in _adapters)
            {
                if (a.Handles(t))
                {
                    return a;
                }
            }
            return null;
        }

        private static bool IsBrowsable(MemberInfo m) =>
            m.GetCustomAttribute<BrowsableAttribute>()?.Browsable ?? true;

        /// <summary>
        /// 編集対象プロパティ(public 読み書き・[Browsable(false)] でない)。インデクサ(<c>this[int]</c>。Vector3 等の
        /// 数学型が持つ)は除く — 引数なしで GetValue すると TargetParameterCountException で落ちる。
        /// </summary>
        public static IReadOnlyList<PropertyInfo> ConfigProperties(Type type) =>
            type.GetProperties(Members)
                .Where(p => p.CanRead && p.CanWrite && IsBrowsable(p) && p.GetIndexParameters().Length == 0)
                .ToArray();

        /// <summary>struct の編集メンバ。get/set を抽象化し、プロパティとフィールドを同一に扱う。</summary>
        public readonly struct Member
        {
            public Member(string name, Type type, MemberInfo info, Func<object, object?> get, Action<object, object?> set)
            {
                Name = name; Type = type; Info = info; Get = get; Set = set;
            }
            public string Name { get; }
            public Type Type { get; }

            /// <summary>属性参照用の基になるメンバ(PropertyInfo / FieldInfo)。</summary>
            public MemberInfo Info { get; }
            public Func<object, object?> Get { get; }
            public Action<object, object?> Set { get; }
        }

        /// <summary>
        /// struct の編集メンバ列。public 読み書きプロパティ([Browsable(false)] 除く)があればそれ、
        /// 無ければ public インスタンスフィールド(LinearColor/Vector 等、属性を付けない数学値型のため)。
        /// </summary>
        public static IReadOnlyList<Member> StructMembers(Type type)
        {
            IReadOnlyList<PropertyInfo> props = ConfigProperties(type);
            if (props.Count > 0 || !type.IsValueType)
            {
                // クラスは「プロパティのみ」。値型 struct だけ、プロパティが無ければフィールドへフォールバック
                // (LinearColor/Vector 等、属性を付けない数学値型のため)。
                return props.Select(p => new Member(
                    p.Name, p.PropertyType, p,
                    o => p.GetValue(o), (o, v) => p.SetValue(o, v))).ToArray();
            }
            return type.GetFields(Members)
                .Where(IsBrowsable)
                .Select(f => new Member(f.Name, f.FieldType, f, o => f.GetValue(o), (o, v) => f.SetValue(o, v)))
                .ToArray();
        }

        // ===== 表示メタ(C# 標準属性 + 独自の数値範囲)=====

        private static string? DisplayNameOf(MemberInfo m) =>
            m.GetCustomAttribute<DisplayNameAttribute>() is { } a && !string.IsNullOrEmpty(a.DisplayName) ? a.DisplayName : null;

        private static string CategoryOf(MemberInfo m) =>
            m.GetCustomAttribute<CategoryAttribute>()?.Category ?? string.Empty;

        private static bool ReadOnlyOf(MemberInfo m) =>
            m.GetCustomAttribute<ReadOnlyAttribute>()?.IsReadOnly ?? false;

        private static IReadOnlyDictionary<string, string> MetaOf(MemberInfo m)
        {
            var meta = new Dictionary<string, string>();
            void Num<T>(string key) where T : Attribute
            {
                if (m.GetCustomAttribute<T>() is { } a)
                {
                    double v = key switch
                    {
                        "ClampMin" => ((MinAttribute)(Attribute)a).Value,
                        "ClampMax" => ((MaxAttribute)(Attribute)a).Value,
                        "UIMin" => ((UIMinAttribute)(Attribute)a).Value,
                        _ => ((UIMaxAttribute)(Attribute)a).Value,
                    };
                    meta[key] = v.ToString(System.Globalization.CultureInfo.InvariantCulture);
                }
            }
            Num<MinAttribute>("ClampMin");
            Num<MaxAttribute>("ClampMax");
            Num<UIMinAttribute>("UIMin");
            Num<UIMaxAttribute>("UIMax");
            if (m.GetCustomAttribute<DescriptionAttribute>()?.Description is { Length: > 0 } tip)
            {
                meta["ToolTip"] = tip;
            }
            // [RequiresRestart]: 起動時にしか読まれない値。行に「再起動が必要」を出す。
            if (m.GetCustomAttribute<RequiresRestartAttribute>() is { } restart)
            {
                meta["RequiresRestart"] = restart.Scope == RestartScope.RuntimeAndEditor ? "RuntimeAndEditor" : "Runtime";
            }
            // [TitleProperty]: struct 配列の要素見出しに使うフィールド(詳細パネルが [i] の代わりに [i] 値 を出す)。
            if (m.GetCustomAttribute<TitlePropertyAttribute>() is { } title && !string.IsNullOrEmpty(title.FieldName))
            {
                meta["TitleProperty"] = title.FieldName;
            }
            // [FilePath]: string をパス編集子(テキスト + 選択ボタン)で出す。
            if (m.GetCustomAttribute<FilePathAttribute>() is { } filePath)
            {
                meta["FilePath"] = filePath.Kind == FilePathKind.Folder ? "Folder" : "File";
                if (!string.IsNullOrEmpty(filePath.Extensions))
                {
                    meta["FilePathFilter"] = filePath.Extensions;
                }
                if (!string.IsNullOrEmpty(filePath.Title))
                {
                    meta["FilePathTitle"] = filePath.Title;
                }
            }
            return meta;
        }

        // メンバの表示メタ(標準属性)+ 型アダプタが足すメタ(AssetType 等)+ 型の書式(Guid は文字列だが GUID だけを受ける)をマージする。
        private static IReadOnlyDictionary<string, string> FieldMeta(Member m)
        {
            IReadOnlyDictionary<string, string> baseMeta = MetaOf(m.Info);
            IReadOnlyDictionary<string, string>? extra = AdapterFor(m.Type)?.Meta(m.Type);
            bool guid = (ElementClrType(m.Type) ?? m.Type) == typeof(Guid);
            if ((extra == null || extra.Count == 0) && !guid)
            {
                return baseMeta;
            }
            var merged = new Dictionary<string, string>(baseMeta);
            foreach (KeyValuePair<string, string> kv in extra ?? new Dictionary<string, string>())
            {
                merged[kv.Key] = kv.Value;
            }
            if (guid)
            {
                merged["Format"] = "guid";
            }
            return merged;
        }

        /// <summary>名前で編集メンバを引く(IValueSlot の子ナビゲーション用)。無ければ null。</summary>
        public static Member? StructMember(Type type, string name)
        {
            foreach (Member m in StructMembers(type))
            {
                if (m.Name == name)
                {
                    return m;
                }
            }
            return null;
        }

        /// <summary>配列/リストの要素 CLR 型(配列でなければ null)。</summary>
        public static Type? ElementClrType(Type t) => TryGetElementType(t, out Type? elem) ? elem : null;

        // ===== スキーマ構築 =====

        public static ConfigSchema BuildSchema(Type type)
        {
            var types = new List<ZnType>();
            var registered = new HashSet<string>();
            ZnClass root = BuildClass(type, types, registered);
            string section = type.Name; // セクション名 = クラス名
            return new ConfigSchema(new TypeRegistry("config", types), root, section);
        }

        /// <summary>
        /// 既定値の供給元 = 既定コンストラクタで作ったインスタンスの値(C# 設定クラスはコンストラクタで初期値を
        /// 入れる規約)。DetailPanel の「元の値へ戻す」判定は Property.Default を使うので、これが無いと
        /// 型のゼロ値(double なら 0)と比較されて、初期値のままでも Reset が出てしまう。
        /// 既定コンストラクタが無い/例外を投げる型は null(従来どおりゼロ値)。
        /// </summary>
        private static StructValue? DefaultValuesOf(Type type)
        {
            try
            {
                if (type.IsAbstract || (!type.IsValueType && type.GetConstructor(Type.EmptyTypes) == null))
                {
                    return null;
                }
                object? instance = Activator.CreateInstance(type);
                return instance != null ? ReadValues(instance) : null;
            }
            catch
            {
                return null;
            }
        }

        private static ZnClass BuildClass(Type type, List<ZnType> types, HashSet<string> registered)
        {
            var fields = new List<Property>();
            StructValue? defaults = DefaultValuesOf(type);
            foreach (Member m in StructMembers(type))
            {
                fields.Add(new Property
                {
                    Name = m.Name,
                    DisplayName = DisplayNameOf(m.Info),
                    Category = CategoryOf(m.Info),
                    Type = MemberTypeRef(m, types, registered),
                    Flags = ReadOnlyOf(m.Info) ? PropertyFlags.ReadOnly : PropertyFlags.None,
                    Meta = FieldMeta(m),
                    Default = defaults?.Field(m.Name)?.Clone(),
                });
            }
            return new ZnClass { Id = TypeIdOf(type), Name = type.Name, Fields = fields };
        }

        // メンバ属性で型の見せ方が変わるもの(型参照)を先に見て、残りは CLR 型から組む。
        private static ZnTypeRef MemberTypeRef(Member m, List<ZnType> types, HashSet<string> registered)
        {
            if (m.Type == typeof(string) && m.Info.GetCustomAttribute<TypeReferenceAttribute>() is { } typeRef)
            {
                return ZnTypeRef.TypeReference(typeRef.BaseTypeName);
            }
            return BuildTypeRef(m.Type, types, registered);
        }

        private static ZnTypeRef BuildTypeRef(Type t, List<ZnType> types, HashSet<string> registered)
        {
            if (AdapterFor(t) is { } adapter) return adapter.TypeRef(t);

            if (t == typeof(bool)) return ZnTypeRef.Bool;
            if (t == typeof(float)) return ZnTypeRef.Float;
            if (t == typeof(double)) return ZnTypeRef.Double;
            if (t == typeof(string) || t == typeof(Guid)) return ZnTypeRef.String; // Guid は文字列スカラ(メンバの無い構造体にしない。Meta["Format"] = guid)
            if (IsIntegral(t)) return ZnTypeRef.Integer(IntegerTypeOf(t)); // 幅と符号を持たせる(範囲外の値を書き戻しの例外でなく検証で弾く)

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
            StructValue? defaults = DefaultValuesOf(t);
            foreach (Member m in StructMembers(t))
            {
                fields.Add(new Property
                {
                    Name = m.Name,
                    DisplayName = DisplayNameOf(m.Info),
                    Category = CategoryOf(m.Info),
                    Type = MemberTypeRef(m, types, registered),
                    Meta = FieldMeta(m),
                    Default = defaults?.Field(m.Name)?.Clone(),
                });
            }
            types.Add(new ZnStruct { Id = TypeIdOf(t), Name = t.Name, Fields = fields });
        }

        // ===== 値: C# インスタンス → StructValue =====

        public static StructValue ReadValues(object instance)
        {
            var sv = new StructValue();
            foreach (Member m in StructMembers(instance.GetType()))
            {
                sv.Fields[m.Name] = ToValue(m.Type, m.Get(instance));
            }
            return sv;
        }

        public static PropertyValue ToValue(Type t, object? value)
        {
            if (AdapterFor(t) is { } adapter) return adapter.ToValue(t, value);

            if (t == typeof(bool)) return new ScalarValue(value is true);
            if (t == typeof(string)) return new ScalarValue(value as string ?? string.Empty);
            if (t == typeof(Guid)) return new ScalarValue(value is Guid guid ? guid.ToString() : string.Empty);
            if (t == typeof(float) || t == typeof(double)) return new ScalarValue(value == null ? 0.0 : Convert.ToDouble(value));
            // ulong は Int64 に収まらない値(上位ビット)を持ちうる。ビットパターンのまま運ぶ。
            if (t == typeof(ulong)) return new ScalarValue(value == null ? 0L : unchecked((long)(ulong)value));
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
                foreach (Member m in StructMembers(t))
                {
                    sv.Fields[m.Name] = ToValue(m.Type, m.Get(value));
                }
                return sv;
            }
            return new ScalarValue(string.Empty);
        }

        // ===== 値: StructValue → C# インスタンスへ書き戻し =====

        public static void WriteValues(object instance, StructValue values)
        {
            foreach (Member m in StructMembers(instance.GetType()))
            {
                if (values.Field(m.Name) is { } fieldValue)
                {
                    m.Set(instance, FromValue(m.Type, fieldValue, m.Get(instance)));
                }
            }
        }

        /// <summary>
        /// <paramref name="t"/> の値を <see cref="StructValue"/> ごと書き戻すと情報が失われるなら、その理由(無ければ null)。
        /// 本体と入れ子の構造体は今のインスタンスへ上書きするが、**配列の要素は値から作り直す**(<see cref="FromValue"/>)ので、要素の型が
        /// abstract / interface(実行時型が wire の <c>$type</c> で決まる多相の列。宣言型は作れない)、既定コンストラクタが無い、
        /// 値に出ない状態(<see cref="BrowsableAttribute"/> で隠したプロパティ)を持つ、のどれかなら元へ戻せない。
        /// 値ごと書き戻す経路(操作の `assets.set` とその Undo)は、書く前にこれで拒む。
        /// </summary>
        public static string? WriteBackProblem(Type t)
        {
            var visited = new HashSet<Type>();
            return Problem(t, rebuilt: false);

            string? Problem(Type type, bool rebuilt)
            {
                if (AdapterFor(type) != null || type == typeof(string) || type == typeof(Guid) || type.IsPrimitive || type.IsEnum)
                {
                    return null;
                }
                if (TryGetElementType(type, out Type? elem))
                {
                    return Problem(elem!, rebuilt: true);
                }
                if (rebuilt)
                {
                    if (type.IsAbstract || type.IsInterface)
                    {
                        return $"{type.Name} is abstract (its values are polymorphic and cannot be rebuilt from values)";
                    }
                    if (!type.IsValueType && type.GetConstructor(Type.EmptyTypes) == null)
                    {
                        return $"{type.Name} has no parameterless constructor";
                    }
                    string[] hidden = type.GetProperties(Members)
                        .Where(p => p.CanRead && p.CanWrite && !IsBrowsable(p) && p.GetIndexParameters().Length == 0)
                        .Select(p => p.Name)
                        .ToArray();
                    if (hidden.Length > 0)
                    {
                        return $"{type.Name} has state hidden from values ({string.Join(", ", hidden)}) that a rebuilt element would lose";
                    }
                }
                if (!visited.Add(type))
                {
                    return null;
                }
                foreach (Member m in StructMembers(type))
                {
                    if (Problem(m.Type, rebuilt) is { } problem)
                    {
                        return problem;
                    }
                }
                return null;
            }
        }

        public static object? FromValue(Type t, PropertyValue value, object? current)
        {
            if (AdapterFor(t) is { } adapter) return adapter.FromValue(t, value, current);

            if (value is ScalarValue s)
            {
                if (t == typeof(bool)) return s.AsBool();
                if (t == typeof(string)) return s.AsString();
                if (t == typeof(Guid)) return Guid.TryParse(s.AsString(), out Guid guid) ? guid : Guid.Empty;
                if (t == typeof(float)) return (float)s.AsDouble();
                if (t == typeof(double)) return s.AsDouble();
                if (t == typeof(ulong)) return unchecked((ulong)s.AsInt()); // ToValue の逆(ビットパターン)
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

        private static IntegerType IntegerTypeOf(Type t) =>
            t == typeof(sbyte) ? IntegerType.Int8
            : t == typeof(byte) ? IntegerType.UInt8
            : t == typeof(short) ? IntegerType.Int16
            : t == typeof(ushort) ? IntegerType.UInt16
            : t == typeof(int) ? IntegerType.Int32
            : t == typeof(uint) ? IntegerType.UInt32
            : t == typeof(long) ? IntegerType.Int64
            : IntegerType.UInt64;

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
