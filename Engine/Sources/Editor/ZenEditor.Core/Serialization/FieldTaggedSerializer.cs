using System;
using System.Buffers.Binary;
using System.Collections;
using System.Collections.Concurrent;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Text;
using ZenEditor.Core.Assets;
using ZenEditor.Mathematics;
using Wire = ZenEditor.Core.Serialization.ZtfsWire;

namespace ZenEditor.Core.Serialization
{
    public sealed class FieldTaggedSerializerOptions
    {
        /// <summary>既定(baseline)と等しいフィールドを書かない(UE の CDO 差分相当)。</summary>
        public bool OmitDefaultValues { get; init; } = true;
    }

    /// <summary>
    /// ZTFS v2: 名前キー・タグ付きバイナリ直列化(AssetSystemV2 Source Payload codec)。
    ///
    /// 宣言だけで完結する(UAsset の UCLASS/UPROPERTY と同じ簡潔さ):
    /// - 直列化対象 = <see cref="ZnPropertyAttribute"/> を付けた public get/set プロパティのみ(オプトイン)
    /// - 多相 = 宣言型が abstract のメンバ/要素。実行時型は <see cref="ZnClassAttribute"/> が必須で、
    ///   判別子は予約フィールド "$type"(schema name 文字列)として record 先頭に載る。登録コードは無い
    ///   (基底型ごとにロード済みアセンブリを走査してキャッシュ)
    /// - 参照(<see cref="AssetId"/> / <see cref="AssetId{T}"/>)は専用 wire 種別 AssetRef —
    ///   不透明ブロブ(Bytes)と型で区別されるため、スキャナはヒューリスティクス無しで依存を収集できる
    ///
    /// wire 形式(ビット契約の単一実装 = <see cref="ZtfsWireFormat"/>。record の並び順だけ本クラスの責務):
    ///   record := field*(フィールド名の ordinal 昇順 = 決定性。"$type" は '$' が英字より小さく自然に先頭)
    /// 全フィールドが長さ前置なので、未知フィールドは wireType を解釈せずに skip できる。
    /// 未知フィールドは**破棄**(警告付き・再保存で消える)— 保持はしない。移行は宣言で行う:
    /// リネームは <see cref="ZnPropertyAliasAttribute"/>(プロパティ)/ <see cref="ZnClassAliasAttribute"/>
    /// ("$type")で読み互換の移行窓を張り、再保存(zen resave-assets)後に属性を外す。
    /// 読みは厳格: 長さ不整合・不正 UTF-8 名・同名重複・未知 "$type" はすべて <see cref="InvalidDataException"/>。
    /// </summary>
    public sealed class FieldTaggedSerializer
    {
        private const string TypeFieldName = "$type"; // 多相判別子(C# 識別子は '$' で始められない=衝突しない)

        public byte[] Serialize<T>(T value, T? baseline = default, FieldTaggedSerializerOptions? options = null)
            where T : notnull =>
            SerializeCore(value, typeof(T), baseline, options);

        /// <summary>実行時型(<c>value.GetType()</c>)で直列化する(Asset 等を実型のまま書きたい時)。</summary>
        public byte[] SerializeRuntime(object value, FieldTaggedSerializerOptions? options = null) =>
            SerializeCore(value, value.GetType(), baseline: null, options);

        public T Deserialize<T>(ReadOnlySpan<byte> bytes, T? target = default, DeserializeContext context = default)
            where T : notnull =>
            (T)DeserializeCore(bytes, typeof(T), target, context);

        /// <summary>型を実行時に指定して復元する(ヘッダの型 ID から逆引きした Type で読みたい時)。</summary>
        public object DeserializeRuntime(
            ReadOnlySpan<byte> bytes, Type type, object? target = null, DeserializeContext context = default) =>
            DeserializeCore(bytes, type, target, context);

        // ===== 外部型 adapter(不透明ブロブ専用) =====

        /// <summary>
        /// [ZnProperty] を付けられない外部型(数学型・SDK 型等)の wire 符号化(Wire.Bytes)。
        /// **参照(AssetId 系)には使わない** — 参照は Wire.AssetRef が一級で担う。
        /// Encode は決定的であること(同値 → 同一バイト列)。登録は起動時(スレッド安全)。
        /// </summary>
        public interface IFieldWireAdapter
        {
            Type Type { get; }
            byte[] Encode(object value);
            object Decode(byte[] bytes);
        }

        private static readonly ConcurrentDictionary<Type, IFieldWireAdapter> Adapters = new();

        public static void RegisterAdapter(IFieldWireAdapter adapter) => Adapters[adapter.Type] = adapter;

        // ===== 参照型(Wire.AssetRef)ヘルパ =====

        private static bool IsAssetRef(Type type) =>
            type == typeof(AssetId) || IsTypedAssetRef(type);

        /// <summary>
        /// 型付きの参照(<see cref="HardAssetId{T}"/> / <see cref="SoftAssetId{T}"/>)。
        /// **wire はどれも同じ AssetRef 16B** —— 違うのは RefKind(Dependency Visitor が型から決める)だけなので、
        /// 直列化はここで区別しない(AssetSystemV2.md §2)。
        /// </summary>
        private static bool IsTypedAssetRef(Type type) =>
            type.IsGenericType
            && (type.GetGenericTypeDefinition() == typeof(HardAssetId<>)
                || type.GetGenericTypeDefinition() == typeof(SoftAssetId<>));

        // 型付きの 2 種はいずれも位置引数 Value(AssetId)を持つ record struct なので、取り出しと復元は共通。
        private static AssetId ExtractAssetId(object value, Type type) =>
            type == typeof(AssetId)
                ? (AssetId)value
                : (AssetId)(type.GetProperty(nameof(HardAssetId<Asset>.Value))!.GetValue(value) ?? AssetId.Empty);

        private static object MakeAssetRef(Type type, AssetId id) =>
            type == typeof(AssetId) ? id : Activator.CreateInstance(type, id)!;

        // ===== 多相(宣言型 abstract + [ZnClass]。登録コードなし・走査キャッシュ) =====

        private sealed class PolymorphicSet
        {
            public readonly Dictionary<string, Type> ByName = new(StringComparer.Ordinal);
            public readonly Dictionary<Type, string> ByType = new();
        }

        private static readonly ConcurrentDictionary<Type, PolymorphicSet> PolymorphicCache = new();

        static FieldTaggedSerializer()
        {
            // プラグイン等の遅延ロードで実装型が増えたらキャッシュを引き直す。
            AppDomain.CurrentDomain.AssemblyLoad += (_, _) => PolymorphicCache.Clear();
        }

        /// <summary>宣言型として現れたとき多相扱いになるか。AssetDependencyVisitor が走査面の判定に共有する。</summary>
        internal static bool IsPolymorphicBase(Type type) => type.IsClass && type.IsAbstract;

        private static PolymorphicSet GetPolymorphicSet(Type baseType) =>
            PolymorphicCache.GetOrAdd(baseType, static baseT =>
            {
                var set = new PolymorphicSet();
                foreach (Assembly assembly in AppDomain.CurrentDomain.GetAssemblies())
                {
                    Type[] types;
                    try { types = assembly.GetTypes(); }
                    catch (ReflectionTypeLoadException e) { types = e.Types.Where(t => t != null).ToArray()!; }
                    foreach (Type type in types)
                    {
                        if (type.IsAbstract || !baseT.IsAssignableFrom(type))
                        {
                            continue;
                        }
                        var attribute = type.GetCustomAttribute<ZnClassAttribute>();
                        if (attribute == null)
                        {
                            continue;
                        }
                        string name = attribute.SchemaName ?? type.Name;
                        if (set.ByName.TryGetValue(name, out Type? existing) && existing != type)
                        {
                            throw new InvalidOperationException(
                                $"{baseT.FullName} の schema name '{name}' が重複しています: " +
                                $"{existing.FullName} / {type.FullName}");
                        }
                        set.ByName[name] = type;
                        set.ByType[type] = name; // 書き込みは常に現行 schema name

                        // schema name リネームの移行窓([ZnClassAlias])。読み専用の別名として登録。
                        foreach (var alias in type.GetCustomAttributes<ZnClassAliasAttribute>())
                        {
                            if (set.ByName.TryGetValue(alias.FormerSchemaName, out Type? aliasOwner)
                                && aliasOwner != type)
                            {
                                throw new InvalidOperationException(
                                    $"{baseT.FullName} の schema alias '{alias.FormerSchemaName}' が他の型と衝突しています: " +
                                    $"{aliasOwner.FullName} / {type.FullName}");
                            }
                            set.ByName[alias.FormerSchemaName] = type;
                        }
                    }
                }
                return set;
            });

        private static string SchemaNameOf(Type baseType, Type runtimeType)
        {
            PolymorphicSet set = GetPolymorphicSet(baseType);
            if (!set.ByType.TryGetValue(runtimeType, out string? name))
            {
                throw new InvalidOperationException(
                    $"{runtimeType.FullName} に [ZnClass] がありません(多相基底 {baseType.FullName} の実体として直列化するには必須)。");
            }
            return name;
        }

        private static Type ResolveSchemaType(Type baseType, string schemaName)
        {
            PolymorphicSet set = GetPolymorphicSet(baseType);
            return set.ByName.TryGetValue(schemaName, out Type? type)
                ? type
                : throw new InvalidDataException(
                    $"{baseType.FullName}: 未知の schema type name '{schemaName}'(該当する [ZnClass] 型がロードされていません)。");
        }

        // ===== スキーマ(型 → 名前順のメンバ表。[ZnProperty] オプトイン) =====
        // internal: AssetDependencyVisitor が同じメンバ規約(=wire に載る面)で参照を列挙するために共有する。

        internal sealed record Member(string Name, Type Type,
            Func<object, object?> Get, Action<object, object?> Set, string[] Aliases, bool LegacyReadOnly,
            bool EditorOnly);

        private static readonly ConcurrentDictionary<Type, Member[]> MemberCache = new();

        internal static Member[] GetMembers(Type type) => MemberCache.GetOrAdd(type, static t =>
        {
            var members = new List<Member>();
            foreach (PropertyInfo property in t.GetProperties(BindingFlags.Public | BindingFlags.Instance))
            {
                var znProperty = property.GetCustomAttribute<ZnPropertyAttribute>();
                if (!property.CanRead || !property.CanWrite || IsBulk(property) || znProperty == null)
                {
                    continue; // オプトイン: [ZnProperty] の無いプロパティは wire に載らない
                }
                ThrowIfUnsupportedCollection(t, property.Name, property.PropertyType);
                string[] aliases = property.GetCustomAttributes<ZnPropertyAliasAttribute>()
                    .Select(a => a.FormerName).Distinct(StringComparer.Ordinal).ToArray();
                members.Add(new Member(property.Name, property.PropertyType,
                    property.GetValue, (obj, v) => property.SetValue(obj, v), aliases,
                    znProperty.LegacyReadOnly, znProperty.EditorOnly));
            }

            var duplicate = members.GroupBy(m => m.Name, StringComparer.Ordinal).FirstOrDefault(g => g.Count() > 1);
            if (duplicate != null)
            {
                throw new InvalidOperationException(
                    $"{t.FullName} でプロパティ名 '{duplicate.Key}' が重複しています(new 隠蔽等)。wire キーは名前なので一意が必須です。");
            }

            // alias の衝突検証(宣言ミスは初回使用時に fail-loud): 現行名との衝突・複数メンバでの共有を拒否。
            var names = members.Select(m => m.Name).ToHashSet(StringComparer.Ordinal);
            var seenAliases = new Dictionary<string, string>(StringComparer.Ordinal);
            foreach (Member member in members)
            {
                foreach (string alias in member.Aliases)
                {
                    if (names.Contains(alias))
                    {
                        throw new InvalidOperationException(
                            $"{t.FullName}.{member.Name} の alias '{alias}' が現行プロパティ名と衝突しています。");
                    }
                    if (seenAliases.TryGetValue(alias, out string? owner) && owner != member.Name)
                    {
                        throw new InvalidOperationException(
                            $"{t.FullName} で alias '{alias}' が複数プロパティ({owner} / {member.Name})に貼られています。");
                    }
                    seenAliases[alias] = member.Name;
                }
            }
            return members.OrderBy(m => m.Name, StringComparer.Ordinal).ToArray(); // 決定性: 常に名前 ordinal 昇順
        });

        /// <summary>旧 wire 名 → メンバ(alias 読み互換)。alias の無い型は null(辞書を作らない)。</summary>
        private static readonly ConcurrentDictionary<Type, Dictionary<string, Member>?> AliasCache = new();

        private static Dictionary<string, Member>? GetAliasMap(Type type) => AliasCache.GetOrAdd(type, static t =>
        {
            Dictionary<string, Member>? map = null;
            foreach (Member member in GetMembers(t))
            {
                foreach (string alias in member.Aliases)
                {
                    (map ??= new Dictionary<string, Member>(StringComparer.Ordinal))[alias] = member;
                }
            }
            return map;
        });

        /// <summary>
        /// 保存できないコレクション型を拒否する。配列として書けるのは <c>T[]</c> / <c>List&lt;T&gt;</c> だけで、それ以外のコレクション
        /// (<c>Dictionary</c> / <c>HashSet</c> / <c>IReadOnlyList</c> など)は「入れ子の struct」として書かれ、[ZnProperty] を持たないので
        /// **中身が黙って空になる**(読み戻すと空)。止まらずにデータが消えるのを防ぐため、型を集める時点で例外にする
        /// (C++ のリフレクションは同じ型をリンクエラーで止める = 両言語で「保存できないなら止まる」)。
        /// map を保存したいときは、キーと値の組の <c>List</c> を [ZnProperty] にする(ZTFS の Array = C++ の読み手もそのまま読める)。
        /// </summary>
        private static void ThrowIfUnsupportedCollection(Type owner, string member, Type type)
        {
            Type? current = type;
            while (current != null && current != typeof(string))
            {
                if (TryGetElementType(current, out Type? element))
                {
                    current = element; // T[] / List<T> は要素の型を続けて見る(List<Dictionary<..>> も拒否する)
                    continue;
                }
                if (typeof(IEnumerable).IsAssignableFrom(current))
                {
                    throw new InvalidOperationException(
                        $"{owner.FullName}.{member}: {FriendlyName(current)} は保存できません(配列は T[] / List<T> だけ。"
                        + "map はキーと値の組の List<T> にしてください)。黙って空で保存されるのを防ぐため止めます。");
                }
                break;
            }
        }

        /// <summary>
        /// 文書の最上位は record(クラス・構造体)だけ。コレクション(配列・<c>List</c> を含む)を最上位に渡すと record として書かれ、
        /// [ZnProperty] を持たないので中身が黙って空になる。保存したいときは record のプロパティにする。
        /// </summary>
        private static void ThrowIfCollectionRoot(Type type)
        {
            if (type != typeof(string) && typeof(IEnumerable).IsAssignableFrom(type))
            {
                throw new InvalidOperationException(
                    $"{FriendlyName(type)} は文書の最上位に置けません(最上位は record だけ。コレクションは record の [ZnProperty] にしてください)。"
                    + "黙って空で保存されるのを防ぐため止めます。");
            }
        }

        private static string FriendlyName(Type type) =>
            type.IsGenericType
                ? $"{type.Name[..type.Name.IndexOf('`')]}<{string.Join(", ", type.GetGenericArguments().Select(FriendlyName))}>"
                : type.Name;

        // bulk(AssetBulkData / List<AssetBulkData>)は常に別経路で保存するので payload からは外す(従来規約)。
        private static bool IsBulk(PropertyInfo member) =>
            typeof(AssetBulkData).IsAssignableFrom(member.PropertyType)
            || (member.PropertyType.IsGenericType
                && member.PropertyType.GetGenericTypeDefinition() == typeof(System.Collections.Generic.List<>)
                && typeof(AssetBulkData).IsAssignableFrom(member.PropertyType.GetGenericArguments()[0]));

        // ===== serialize =====

        private byte[] SerializeCore(
            object value, Type declaredType, object? baseline, FieldTaggedSerializerOptions? options)
        {
            options ??= new FieldTaggedSerializerOptions();
            ThrowIfCollectionRoot(declaredType);
            ThrowIfCollectionRoot(value.GetType());

            using var writer = new ZtfsWriter();
            ZtfsWireFormat.WriteDocumentHeader(writer);

            // トップレベル多相: root record も同じ規約("$type" を先頭に書き、実行時型で record)。
            if (IsPolymorphicBase(declaredType))
            {
                Type runtime = value.GetType();
                ZtfsWireFormat.WriteStringField(writer, TypeFieldName, SchemaNameOf(declaredType, runtime));
                WriteRecord(writer, value, baseline?.GetType() == runtime ? baseline : CreateDefault(runtime),
                    runtime, options);
            }
            else
            {
                baseline ??= CreateDefault(declaredType);
                WriteRecord(writer, value, baseline, declaredType, options);
            }
            return writer.ToArray();
        }

        private static void WriteRecord(
            ZtfsWriter writer, object value, object? baseline, Type declaredType,
            FieldTaggedSerializerOptions options)
        {
            // GetMembers は名前 ordinal 昇順(= wire の並び)なので、そのまま順に書けば決定的。
            foreach (Member member in GetMembers(declaredType))
            {
                if (member.LegacyReadOnly)
                {
                    continue; // レガシー受け(型変更の移行用)は読み専用 — 書きには出さない
                }
                object? current = member.Get(value);
                object? baseValue = baseline != null ? member.Get(baseline) : CreateDefault(member.Type);
                if (options.OmitDefaultValues && DeepEquals(current, baseValue, member.Type))
                {
                    continue;
                }
                ZtfsWireFormat.FieldScope field = ZtfsWireFormat.BeginField(writer, member.Name);
                Wire wire = EncodeValue(writer, current, member.Type, options);
                ZtfsWireFormat.EndField(writer, field, wire);
            }
        }

        /// <summary>値を writer へ直接書き、wire 種別を返す(長さ前置は呼び出し側のスコープが確定する)。</summary>
        private static Wire EncodeValue(
            ZtfsWriter w, object? value, Type declaredType, FieldTaggedSerializerOptions options)
        {
            Type type = Nullable.GetUnderlyingType(declaredType) ?? declaredType;
            if (value == null) { return Wire.Null; }
            if (IsAssetRef(type))
            {
                AssetId id = ExtractAssetId(value, type);
                w.WriteUInt64(id.Low);
                w.WriteUInt64(id.High);
                return Wire.AssetRef;
            }
            if (type == typeof(byte[])) { w.WriteBytes((byte[])value); return Wire.Bytes; } // 不透明ブロブ(拡張データ等)

            // ===== first-class 数学型 / Guid(専用 wire タグ。adapter 不要・C++ が型として読める)=====
            if (type == typeof(Guid))
            {
                ((Guid)value).TryWriteBytes(w.GetSpan(16), bigEndian: true, out _); // RFC 4122
                w.Advance(16);
                return Wire.Guid;
            }
            if (type == typeof(Vector2)) { var v = (Vector2)value; WriteFloats(w, v.X, v.Y); return Wire.Float2; }
            if (type == typeof(Vector3)) { var v = (Vector3)value; WriteFloats(w, v.X, v.Y, v.Z); return Wire.Float3; }
            if (type == typeof(Vector4)) { var v = (Vector4)value; WriteFloats(w, v.X, v.Y, v.Z, v.W); return Wire.Float4; }
            if (type == typeof(Quaternion)) { var v = (Quaternion)value; WriteFloats(w, v.X, v.Y, v.Z, v.W); return Wire.Float4; }
            if (type == typeof(LinearColor)) { var v = (LinearColor)value; WriteFloats(w, v.R, v.G, v.B, v.A); return Wire.Float4; }
            if (type == typeof(Color))
            {
                var v = (Color)value;
                w.WriteByte(v.R); w.WriteByte(v.G); w.WriteByte(v.B); w.WriteByte(v.A);
                return Wire.Color32;
            }

            if (Adapters.TryGetValue(type, out IFieldWireAdapter? adapter))
            {
                w.WriteBytes(adapter.Encode(value));
                return Wire.Bytes;
            }
            if (type == typeof(bool)) { w.WriteBool((bool)value); return Wire.Bool; }
            if (type.IsEnum || IsSignedIntegral(type))
            {
                ZtfsWireFormat.WriteZigZag(w, Convert.ToInt64(value));
                return Wire.VarIntSigned;
            }
            if (IsUnsignedIntegral(type)) { ZtfsWireFormat.WriteVarULong(w, Convert.ToUInt64(value)); return Wire.VarIntUnsigned; }
            if (type == typeof(float)) { w.WriteSingle((float)value); return Wire.Fixed32; }
            if (type == typeof(double)) { w.WriteDouble((double)value); return Wire.Fixed64; }
            if (type == typeof(string)) { w.WriteUtf8((string)value); return Wire.String; }

            // 配列 = T[] / List<T>(どちらも ICollection = 個数を先に書ける)。
            if (TryGetElementType(type, out Type? elementType) && elementType != null && value is ICollection items)
            {
                ZtfsWireFormat.WriteArrayCount(w, items.Count);
                foreach (object? item in items)
                {
                    ZtfsWireFormat.FieldScope element = ZtfsWireFormat.BeginArrayItem(w);
                    Wire itemWire = EncodeValue(w, item, elementType, options);
                    ZtfsWireFormat.EndArrayItem(w, element, itemWire);
                }
                return Wire.Array;
            }

            // ネスト struct。宣言型が多相(abstract)なら "$type" を先頭に書き、実行時型で record を書く。
            if (IsPolymorphicBase(type))
            {
                Type runtime = value.GetType();
                ZtfsWireFormat.WriteStringField(w, TypeFieldName, SchemaNameOf(type, runtime));
                WriteRecord(w, value, CreateDefault(runtime), runtime, options);
            }
            else
            {
                WriteRecord(w, value, CreateDefault(type), type, options);
            }
            return Wire.Struct;
        }

        // ===== deserialize(厳格・全 fail-loud) =====

        private object DeserializeCore(
            ReadOnlySpan<byte> bytes, Type type, object? target, DeserializeContext context)
        {
            ThrowIfCollectionRoot(type);
            var reader = new ZtfsReader(bytes);
            ZtfsWireFormat.ReadDocumentHeader(ref reader);

            // トップレベル多相: 先頭の "$type" で実行時型を解決してから読む。
            Type actual = type;
            HashSet<string>? seen = null;
            if (IsPolymorphicBase(type))
            {
                actual = ReadSchemaType(ref reader, type);
                seen = new HashSet<string>(StringComparer.Ordinal) { TypeFieldName };
            }

            object instance = (target != null && target.GetType() == actual ? target : CreateDefault(actual))
                ?? throw new InvalidOperationException($"Could not create {actual.FullName}.");
            ReadRecordInto(ref reader, instance, actual, context, seen);
            (instance as IPostDeserialize)?.OnAfterDeserialize(context);
            return instance;
        }

        /// <summary>record 先頭の多相判別子 "$type" を読み、実行時型へ解決する。</summary>
        private static Type ReadSchemaType(ref ZtfsReader reader, Type baseType)
        {
            ReadOnlySpan<byte> value = ZtfsWireFormat.ReadField(ref reader, out string name, out Wire wire);
            if (name != TypeFieldName || wire != Wire.String)
            {
                throw new InvalidDataException($"{baseType.FullName}: 多相判別子 \"$type\" がありません。");
            }
            return ResolveSchemaType(baseType, Encoding.UTF8.GetString(value));
        }

        /// <summary>reader の残り(= この record の区間)を末尾まで読み、target へ反映する。</summary>
        private static void ReadRecordInto(
            ref ZtfsReader reader, object target, Type declaredType,
            DeserializeContext context, HashSet<string>? seen = null)
        {
            Member[] members = GetMembers(declaredType);
            seen ??= new HashSet<string>(StringComparer.Ordinal);
            while (!reader.End)
            {
                ReadOnlySpan<byte> valueBytes = ZtfsWireFormat.ReadField(ref reader, out string name, out Wire wire);
                if (!seen.Add(name))
                {
                    throw new InvalidDataException($"{declaredType.FullName}: フィールド '{name}' が重複しています。");
                }

                Member? member = FindMember(members, name);
                if (member == null && GetAliasMap(declaredType) is { } aliases
                    && aliases.TryGetValue(name, out Member? aliased))
                {
                    member = aliased; // リネーム移行窓([ZnPropertyAlias])。書き込みは常に現行名
                }
                if (member == null)
                {
                    // 未知フィールドは**破棄**(再保存で消える)。移行は保持でなく宣言で行う方針:
                    // リネーム=[ZnPropertyAlias] / 型変更=LegacyReadOnly+IPostDeserialize / 掃除=resave-assets。
                    // (旧: ConditionalWeakTable で保持していたが、clone/undo で静かに消える半端な保証だった。)
                    // 破棄は警告する — 定常的に出るなら削除残骸か alias 漏れ = データが消えるシグナル。
                    SerializationDiagnostics.WarnOnce(
                        $"unknown-field:{declaredType.FullName}:{name}",
                        $"[ZTFS] 未知フィールド {declaredType.Name}.{name} を破棄しました" +
                        $"(再保存で失われます。リネームなら [ZnPropertyAlias]、残骸なら resave-assets で掃除)。");
                    continue;
                }
                // 既知プロパティの型不一致・setter 失敗も fail-loud(catch しない。互換不要方針)。
                member.Set(target, DecodeValue(wire, valueBytes, member.Type, member.Get(target), context));
            }
        }

        private static Member? FindMember(Member[] members, string name)
        {
            // 名前 ordinal 昇順配列の二分探索。
            int lo = 0;
            int hi = members.Length - 1;
            while (lo <= hi)
            {
                int mid = (lo + hi) / 2;
                int cmp = string.CompareOrdinal(members[mid].Name, name);
                if (cmp == 0) { return members[mid]; }
                if (cmp < 0) { lo = mid + 1; } else { hi = mid - 1; }
            }
            return null;
        }

        private static object? DecodeValue(
            Wire wire, ReadOnlySpan<byte> bytes, Type declaredType, object? current, DeserializeContext context)
        {
            Type type = Nullable.GetUnderlyingType(declaredType) ?? declaredType;
            var r = new ZtfsReader(bytes);
            switch (wire)
            {
                case Wire.Null: return null;
                case Wire.Bool: return r.ReadBool();
                case Wire.VarIntSigned:
                {
                    long value = ZtfsWireFormat.ReadZigZag(ref r);
                    if (type.IsEnum) { return Enum.ToObject(type, value); }
                    if (!IsSignedIntegral(type) && !IsUnsignedIntegral(type))
                    {
                        throw new InvalidDataException($"{type.FullName} は整数 wire(VarIntSigned)の対象型ではありません。");
                    }
                    return ChangeIntegral(value, type);
                }
                case Wire.VarIntUnsigned:
                {
                    ulong value = ZtfsWireFormat.ReadVarULong(ref r);
                    if (type.IsEnum) { return Enum.ToObject(type, unchecked((long)value)); }
                    if (!IsSignedIntegral(type) && !IsUnsignedIntegral(type))
                    {
                        throw new InvalidDataException($"{type.FullName} は整数 wire(VarIntUnsigned)の対象型ではありません。");
                    }
                    return ChangeIntegral(value, type);
                }
                // writer は float=Fixed32 / double=Fixed64 しか出さない。逆組合せは破損=fail-loud
                // (旧: 暗黙変換で受けていたが、破損を精度落ちで隠すだけの死んだ寛容だった)。
                case Wire.Fixed32:
                    return type == typeof(float)
                        ? r.ReadSingle()
                        : throw new InvalidDataException($"{type.FullName} に Fixed32(float)が来ました。");
                case Wire.Fixed64:
                    return type == typeof(double)
                        ? r.ReadDouble()
                        : throw new InvalidDataException($"{type.FullName} に Fixed64(double)が来ました。");
                case Wire.String: return Encoding.UTF8.GetString(bytes);
                case Wire.AssetRef:
                {
                    if (bytes.Length != 16)
                    {
                        throw new InvalidDataException($"AssetRef は 16 バイト固定です(実際: {bytes.Length})。");
                    }
                    if (!IsAssetRef(type))
                    {
                        throw new InvalidDataException($"{type.FullName} は参照型ではありませんが AssetRef が来ました。");
                    }
                    var id = new AssetId(r.ReadUInt64(), r.ReadUInt64());
                    return MakeAssetRef(type, id);
                }
                case Wire.Guid:
                {
                    if (bytes.Length != 16 || type != typeof(Guid))
                    {
                        throw new InvalidDataException(
                            $"Guid wire が不正です(型 {type.FullName} / {bytes.Length} バイト)。");
                    }
                    return new Guid(bytes, bigEndian: true);
                }
                case Wire.Float2:
                {
                    RequireSize(bytes, 8, type, typeof(Vector2));
                    return new Vector2(F32(bytes, 0), F32(bytes, 4));
                }
                case Wire.Float3:
                {
                    RequireSize(bytes, 12, type, typeof(Vector3));
                    return new Vector3(F32(bytes, 0), F32(bytes, 4), F32(bytes, 8));
                }
                case Wire.Float4:
                {
                    RequireSize(bytes, 16, type, typeof(Vector4), typeof(Quaternion), typeof(LinearColor));
                    if (type == typeof(Quaternion)) { return new Quaternion(F32(bytes, 0), F32(bytes, 4), F32(bytes, 8), F32(bytes, 12)); }
                    if (type == typeof(LinearColor)) { return new LinearColor(F32(bytes, 0), F32(bytes, 4), F32(bytes, 8), F32(bytes, 12)); }
                    return new Vector4(F32(bytes, 0), F32(bytes, 4), F32(bytes, 8), F32(bytes, 12));
                }
                case Wire.Color32:
                {
                    RequireSize(bytes, 4, type, typeof(Color));
                    return new Color(bytes[0], bytes[1], bytes[2], bytes[3]);
                }
                case Wire.Bytes:
                    if (type == typeof(byte[])) { return bytes.ToArray(); }
                    // 旧形式の互換読み: first-class 化(Wire.Guid / Wire.Float4)以前のファイルは
                    // Guid / LinearColor(adapter)を Wire.Bytes で書いている。再保存で新タグに移行する。
                    if (type == typeof(Guid))
                    {
                        if (bytes.Length != 16)
                        {
                            throw new InvalidDataException($"Guid は 16 バイト固定です(実際: {bytes.Length})。");
                        }
                        return new Guid(bytes, bigEndian: true);
                    }
                    if (type == typeof(LinearColor) && bytes.Length == 16)
                    {
                        return new LinearColor(F32(bytes, 0), F32(bytes, 4), F32(bytes, 8), F32(bytes, 12));
                    }
                    return Adapters.TryGetValue(type, out IFieldWireAdapter? adapter)
                        ? adapter.Decode(bytes.ToArray())
                        : throw new InvalidDataException(
                            $"{type.FullName} の wire adapter が未登録です(RegisterAdapter が必要)。");
                case Wire.Array: return DecodeArray(ref r, type, context);
                case Wire.Struct:
                {
                    Type actual = type;
                    HashSet<string>? seen = null;
                    if (IsPolymorphicBase(type))
                    {
                        actual = ReadSchemaType(ref r, type);
                        seen = new HashSet<string>(StringComparer.Ordinal) { TypeFieldName };
                    }
                    object target = (current != null && current.GetType() == actual ? current : CreateDefault(actual))
                        ?? throw new InvalidOperationException($"Could not create {actual.FullName}.");
                    ReadRecordInto(ref r, target, actual, context, seen);
                    (target as IPostDeserialize)?.OnAfterDeserialize(context);
                    return target;
                }
                default: throw new InvalidDataException($"Unknown wire type: {wire}");
            }
        }

        private static object DecodeArray(
            ref ZtfsReader reader, Type declaredType, DeserializeContext context)
        {
            TryGetElementType(declaredType, out Type? elementType);
            elementType ??= typeof(object);
            int count = ZtfsWireFormat.ReadArrayCount(ref reader);
            var listType = typeof(List<>).MakeGenericType(elementType);
            var list = (IList)Activator.CreateInstance(listType)!;
            for (int i = 0; i < count; i++)
            {
                ReadOnlySpan<byte> itemBytes = ZtfsWireFormat.ReadArrayItem(ref reader, out Wire itemWire);
                list.Add(DecodeValue(itemWire, itemBytes, elementType, null, context));
            }
            if (declaredType.IsArray)
            {
                Array array = Array.CreateInstance(elementType, list.Count);
                list.CopyTo(array, 0);
                return array;
            }
            return list;
        }

        // ===== 既定値差分(深い等値) =====

        private static bool DeepEquals(object? a, object? b, Type declaredType)
        {
            if (a == null) { return b == null; }
            if (b == null) { return false; }

            Type type = Nullable.GetUnderlyingType(declaredType) ?? declaredType;
            if (IsSimple(type))
            {
                return Equals(a, b);
            }
            if (TryGetElementType(type, out Type? elementType) && elementType != null)
            {
                object?[] ai = ((IEnumerable)a).Cast<object?>().ToArray();
                object?[] bi = ((IEnumerable)b).Cast<object?>().ToArray();
                if (ai.Length != bi.Length) { return false; }
                for (int i = 0; i < ai.Length; i++)
                {
                    if (!DeepEquals(ai[i], bi[i], elementType)) { return false; }
                }
                return true;
            }
            // 多相を含む一般の struct: 実行時型が違えば非等値。メンバ走査も実行時型(=wire に載る面)。
            if (a.GetType() != b.GetType()) { return false; }
            foreach (Member member in GetMembers(a.GetType()))
            {
                if (!DeepEquals(member.Get(a), member.Get(b), member.Type)) { return false; }
            }
            return true;
        }

        // ===== first-class 数学型ヘルパ =====

        private static void WriteFloats(ZtfsWriter w, params ReadOnlySpan<float> values)
        {
            foreach (float value in values)
            {
                w.WriteSingle(value);
            }
        }

        private static float F32(ReadOnlySpan<byte> bytes, int offset) =>
            BinaryPrimitives.ReadSingleLittleEndian(bytes.Slice(offset, 4));

        private static void RequireSize(ReadOnlySpan<byte> bytes, int size, Type declared, params Type[] allowed)
        {
            if (bytes.Length != size)
            {
                throw new InvalidDataException($"数学型 wire は {size} バイト固定です(実際: {bytes.Length})。");
            }
            if (Array.IndexOf(allowed, declared) < 0)
            {
                throw new InvalidDataException(
                    $"{declared.FullName} はこの wire タグの対象型ではありません({string.Join("/", allowed.Select(t => t.Name))})。");
            }
        }

        private static bool IsFirstClassMathType(Type type) =>
            type == typeof(Vector2) || type == typeof(Vector3) || type == typeof(Vector4)
            || type == typeof(Quaternion) || type == typeof(LinearColor) || type == typeof(Color);

        // ===== 反射ヘルパ =====

        /// <summary>整数 wire → 宣言整数型(範囲外は破損として InvalidDataException。OverflowException を漏らさない)。</summary>
        private static object ChangeIntegral(object value, Type type)
        {
            try
            {
                return Convert.ChangeType(value, type);
            }
            catch (OverflowException e)
            {
                throw new InvalidDataException($"整数値 {value} は {type.FullName} の範囲外です。", e);
            }
        }

        private static object? CreateDefault(Type type)
        {
            if (type.IsValueType) { return Activator.CreateInstance(type); }
            try
            {
                return Activator.CreateInstance(type);
            }
            catch (MissingMethodException)
            {
                return null; // 引数なし ctor が無い = baseline を作れない(全フィールド書き込みへフォールバック)
            }
            catch (TargetInvocationException e)
            {
                // ctor 本体の例外は型のバグ — 握りつぶすと「baseline 不成立で全フィールド書き込み」や
                // 原因不明の "Could not create" に化ける。原因を保って fail-loud。
                throw new InvalidOperationException($"{type.FullName} の ctor が例外を投げました。", e.InnerException ?? e);
            }
        }

        private static bool IsSimple(Type type) =>
            type.IsEnum || type == typeof(bool) || type == typeof(string) || type == typeof(float)
            || type == typeof(double) || IsSignedIntegral(type) || IsUnsignedIntegral(type)
            || type == typeof(Guid)        // 値等値(既定値=Guid.Empty との差分判定に使う)
            || IsFirstClassMathType(type)  // record struct の値等値
            || IsAssetRef(type)            // 参照は record struct の値等値
            || Adapters.ContainsKey(type); // adapter 型は Equals で比較(record/struct の値等値前提)

        private static bool IsSignedIntegral(Type type) =>
            type == typeof(sbyte) || type == typeof(short) || type == typeof(int) || type == typeof(long);

        private static bool IsUnsignedIntegral(Type type) =>
            type == typeof(byte) || type == typeof(ushort) || type == typeof(uint) || type == typeof(ulong);

        private static bool TryGetElementType(Type type, out Type? elementType)
        {
            if (type.IsArray)
            {
                elementType = type.GetElementType();
                return elementType != null;
            }
            if (type.IsGenericType && type.GetGenericTypeDefinition() == typeof(List<>))
            {
                elementType = type.GetGenericArguments()[0];
                return true;
            }
            elementType = null;
            return false;
        }
    }
}
