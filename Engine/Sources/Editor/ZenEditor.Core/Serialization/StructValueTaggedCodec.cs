using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text;
using ZenEditor.Core.Assets;
using ZenEditor.Reflection;
using Wire = ZenEditor.Core.Serialization.ZtfsWire;

namespace ZenEditor.Core.Serialization
{
    /// <summary>
    /// スキーマ駆動の動的値(<see cref="StructValue"/>)⇄ **ZTFS v2** の codec(ComponentInstance 用)。
    /// wire(magic 'ZTFS' v2・名前キー・長さ前置)は <see cref="ZtfsWireFormat"/>(ビット契約の単一実装)に委譲し、
    /// 本クラスは「C++ reflection スキーマ由来の動的フィールドを歩く」入力モデルだけを担当する。
    /// C++ 側は同一の汎用リーダー <c>ParseFieldTagged</c> + reflection(<c>ApplyTaggedFields</c>)で読む。
    ///
    /// 用途: ①SceneSync <c>AttachComponent</c> の fields payload(エディタ→ランタイム) ②Level 永続化の
    /// ComponentRecord.Fields(保存/読込)。**フィールド名がランタイム reflection との契約**。
    ///
    /// 対応 kind: Bool/Int/Float/Double/String/Enum/Struct(再帰)/Array(要素は同じ型記述で再帰)。
    /// ResourceRef(<see cref="ZnTypeRef.IsResourceRef"/>)は **Wire.AssetRef(16B Low/High LE)** で書く
    /// (単独フィールドの無効 guid はフィールド省略、配列要素の無効 guid は **Null** = スロット位置を保つ)。
    /// </summary>
    public static class StructValueTaggedCodec
    {
        /// <summary>コンポーネントの値バッグを ZTFS v2 の完全な document(1 payload)へ直列化する。</summary>
        public static byte[] Encode(ZnClass type, StructValue values, TypeRegistry registry)
            => Encode(type, values, registry, objectRefs: null);

        /// <summary>
        /// <see cref="Encode(ZnClass, StructValue, TypeRegistry)"/> + オブジェクト参照(Entity / コンポーネント)の変換。
        ///
        /// <para>
        /// <paramref name="objectRefs"/> が null(**保存**): 参照は identity の文字列のまま書く(エディタの正本)。
        /// 非 null(**ランタイムへの同期**): identity を「相手側の id の組(entity, component)」へ変換し、
        /// wire ObjectRef(16B = entity + component)で書く。ランタイムはこの id をハンドルへ変換する。
        /// 解決できない参照は (0, 0) を**書く**(省略しない)= ランタイム側の古い参照を確実に外す。
        /// </para>
        /// </summary>
        public static byte[] Encode(ZnClass type, StructValue values, TypeRegistry registry,
            Func<SceneObjectRef, (ulong Entity, ulong Component)>? objectRefs)
        {
            using var writer = new ZtfsWriter();
            ZtfsWireFormat.WriteDocumentHeader(writer);
            WriteObject(writer, registry.GetAllFields(type), values, registry, objectRefs);
            return writer.ToArray();
        }

        /// <summary>
        /// ZTFS v2 document を読み、スキーマに従って target の値バッグへ上書きする。
        /// 旧フィールド名は alias(C++ ZNPROPERTY(Alias = 旧名) → schema)で現行名へ解決する。
        /// 未知フィールド・型不一致は skip(耐性挙動)だが <see cref="SerializationDiagnostics"/> で観測可能にする。
        /// </summary>
        public static void Decode(ReadOnlySpan<byte> data, ZnClass type, StructValue target, TypeRegistry registry)
            => Decode(data, type, target, registry, tolerateUnknownFields: null);

        /// <summary>
        /// <see cref="Decode(ReadOnlySpan{byte}, ZnClass, StructValue, TypeRegistry)"/> + 「黙って捨ててよい旧フィールド」。
        /// 移行済みの旧フィールド(例: StaticMeshComponent._collisionEnabled)は読み替え側が別途処理するので、
        /// ここでは未知フィールド警告を出さない(ノイズで本当のスキーマずれが埋もれるのを防ぐ)。
        /// </summary>
        public static void Decode(ReadOnlySpan<byte> data, ZnClass type, StructValue target, TypeRegistry registry,
            IReadOnlySet<string>? tolerateUnknownFields)
        {
            var reader = new ZtfsReader(data);
            ZtfsWireFormat.ReadDocumentHeader(ref reader);
            ReadObject(ref reader, registry.GetAllFields(type), target, registry, type.Name, tolerateUnknownFields);
        }

        /// <summary>
        /// document 直下の bool フィールドを 1 つだけ読む(スキーマ不要)。移行(削除された旧フィールドの値を
        /// 読み替える)用。存在しない/型が違う/document が壊れている場合は false。
        /// </summary>
        public static bool TryReadTopLevelBool(ReadOnlySpan<byte> data, string fieldName, out bool value)
        {
            value = false;
            try
            {
                var reader = new ZtfsReader(data);
                ZtfsWireFormat.ReadDocumentHeader(ref reader);
                while (!reader.End)
                {
                    ReadOnlySpan<byte> valueBytes = ZtfsWireFormat.ReadField(ref reader, out string name, out Wire wire);
                    if (name != fieldName)
                    {
                        continue;
                    }
                    if (wire != Wire.Bool || valueBytes.Length < 1)
                    {
                        return false;
                    }
                    value = valueBytes[0] != 0;
                    return true;
                }
            }
            catch (Exception)
            {
                // 壊れた document は「フィールド無し」扱い(Decode 側が別途警告する)
            }
            return false;
        }

        // ===== 書き込み =====

        private static void WriteObject(
            ZtfsWriter writer, IReadOnlyList<Property> fields, StructValue values, TypeRegistry registry,
            Func<SceneObjectRef, (ulong Entity, ulong Component)>? objectRefs)
        {
            // 決定性: FieldTaggedSerializer と同じく名前 ordinal 昇順。
            foreach (Property field in fields.OrderBy(f => f.Name, StringComparer.Ordinal))
            {
                if (values.Field(field.Name) is not { } value)
                {
                    continue;
                }
                ZtfsWireFormat.FieldScope scope = ZtfsWireFormat.BeginField(writer, field.Name);
                if (EncodeTypedValue(writer, field.Type, value, registry, objectRefs) is { } wire)
                {
                    ZtfsWireFormat.EndField(writer, scope, wire);
                }
                else
                {
                    ZtfsWireFormat.CancelField(writer, scope); // 未対応 kind / 無効 guid はフィールドごと省略(欠落=既定のまま)
                }
            }
        }

        /// <summary>
        /// 型記述(ZnTypeRef)に従って値1個を writer へ直接書き、wire 種別を返す。配列要素・struct 入れ子もこの1関数で再帰する。
        /// 書けない値は null(途中まで書いた分は呼び出し側のスコープが取り消す)。
        /// </summary>
        private static Wire? EncodeTypedValue(
            ZtfsWriter w, ZnTypeRef type, PropertyValue? value, TypeRegistry registry,
            Func<SceneObjectRef, (ulong Entity, ulong Component)>? objectRefs)
        {
            switch (type.Kind)
            {
                case TypeKind.Bool:
                    w.WriteBool((value as ScalarValue)?.AsBool() ?? false);
                    return Wire.Bool;
                case TypeKind.Int:
                    ZtfsWireFormat.WriteZigZag(w, (value as ScalarValue)?.AsInt() ?? 0);
                    return Wire.VarIntSigned;
                case TypeKind.Float:
                    w.WriteSingle((float)((value as ScalarValue)?.AsDouble() ?? 0));
                    return Wire.Fixed32;
                case TypeKind.Double:
                    w.WriteDouble((value as ScalarValue)?.AsDouble() ?? 0);
                    return Wire.Fixed64;
                case TypeKind.String or TypeKind.Name:
                    // ResourceRef(アセット参照)は AssetRef で書く(C++ が 16B を直接 Guid に読める)。
                    // 参照であることは型自身(ZnTypeRef.ResourceTypeId)が知っている=配列要素でも同じ分岐を通る。
                    if (type.IsResourceRef)
                    {
                        if (!AssetId.TryParse((value as ScalarValue)?.AsString(), out AssetId id) || !id.IsValid)
                        {
                            return null; // 参照なし。単独フィールドは省略、配列要素は Null(呼び出し側が書く)
                        }
                        w.WriteUInt64(id.Low);
                        w.WriteUInt64(id.High);
                        return Wire.AssetRef;
                    }
                    // オブジェクト参照: 同期のときだけ id の組へ変換する(保存は identity の文字列のまま)。
                    if (type.IsObjectRef && objectRefs != null)
                    {
                        (ulong entity, ulong component) = SceneObjectRef.TryParse(
                            (value as ScalarValue)?.AsString(), out SceneObjectRef reference) && reference.IsValid
                            ? objectRefs(reference)
                            : (0UL, 0UL);
                        w.WriteUInt64(entity);
                        w.WriteUInt64(type.ObjectRef == ObjectRefKind.Component ? component : 0UL);
                        return Wire.ObjectRef;
                    }
                    w.WriteUtf8((value as ScalarValue)?.AsString() ?? string.Empty);
                    return Wire.String;
                case TypeKind.Enum:
                    ZtfsWireFormat.WriteZigZag(w, (value as EnumValue)?.Underlying ?? 0);
                    return Wire.VarIntSigned;
                case TypeKind.Struct:
                    if (value is not StructValue nested || type.StructId is not { } structId
                        || registry.FindStruct(structId) is not { } structType)
                    {
                        return null;
                    }
                    WriteObject(w, structType.Fields, nested, registry, objectRefs);
                    return Wire.Struct;
                case TypeKind.Array when type.Element is { } elementType:
                {
                    // Array = varint count + count×[wireType u8][length varint][bytes]。要素が書けない場合
                    // (無効 guid 等)は Null を書いて**スロット位置を保つ**(index=materialSlot の位置意味論)。
                    var array = value as ArrayValue;
                    int count = array?.Items.Count ?? 0;
                    ZtfsWireFormat.WriteArrayCount(w, count);
                    for (int i = 0; i < count; i++)
                    {
                        ZtfsWireFormat.FieldScope item = ZtfsWireFormat.BeginArrayItem(w);
                        if (EncodeTypedValue(w, elementType, array!.Items[i], registry, objectRefs) is { } element)
                        {
                            ZtfsWireFormat.EndArrayItem(w, item, element);
                        }
                        else
                        {
                            ZtfsWireFormat.CancelArrayItem(w, item);
                            ZtfsWireFormat.WriteArrayItem(w, Wire.Null, ReadOnlySpan<byte>.Empty);
                        }
                    }
                    return Wire.Array;
                }
                default:
                    return null; // Object 参照等はコンポーネント未使用のため未対応
            }
        }

        // ===== 読み込み =====

        private static void ReadObject(
            ref ZtfsReader reader, IReadOnlyList<Property> fields, StructValue target,
            TypeRegistry registry, string owner, IReadOnlySet<string>? tolerateUnknownFields = null)
        {
            while (!reader.End)
            {
                ReadOnlySpan<byte> valueBytes = ZtfsWireFormat.ReadField(ref reader, out string name, out Wire wire);
                Property? field = ResolveField(fields, name);
                if (field == null)
                {
                    if (tolerateUnknownFields != null && tolerateUnknownFields.Contains(name))
                    {
                        continue; // 移行済みの旧フィールド(読み替え側が処理する)= 黙って捨てる
                    }
                    // 未知フィールドは skip(スキーマの真実は C++ reflection 側)。無警告は危険なので観測点に流す。
                    SerializationDiagnostics.WarnOnce(
                        $"ztfs-unknown-field:{owner}.{name}",
                        $"{owner}.{name}: スキーマに無いフィールドの保存データを破棄しました(リネームなら " +
                        $"ZNPROPERTY(Alias = {name}) で読めます。保存すると旧データは失われます)");
                    continue;
                }
                if (ReadTypedValue(wire, valueBytes, field.Type, target.Field(field.Name), registry) is { } value)
                {
                    target.Fields[field.Name] = value;
                }
                else
                {
                    // 型不一致(bool→enum 等の型変更)は既定値のまま。移行するまで保存で旧データが消えることを可視化する。
                    SerializationDiagnostics.WarnOnce(
                        $"ztfs-type-mismatch:{owner}.{field.Name}",
                        $"{owner}.{field.Name}: 保存データ(wire={wire})を現行スキーマ({field.Type.Kind})へ読めず" +
                        "既定値のままにしました(型変更の可能性。保存すると旧データは失われます)");
                }
            }
        }

        /// <summary>フィールド名を現行名 → alias の順で解決する(alias はリネームの読み互換の移行窓)。</summary>
        private static Property? ResolveField(IReadOnlyList<Property> fields, string name)
        {
            // 現行名を優先(alias が別フィールドの現行名と衝突する宣言は HeaderTool が生成時に落とす)。
            foreach (Property field in fields)
            {
                if (field.Name == name)
                {
                    return field;
                }
            }
            foreach (Property field in fields)
            {
                if (field.MatchesName(name))
                {
                    return field;
                }
            }
            return null;
        }

        /// <summary>
        /// 型記述(ZnTypeRef)に従って値1個を読む。配列要素・struct 入れ子もこの1関数で再帰する。
        /// kind 不一致/未対応は null(呼び出し側が既定のまま維持)。
        /// </summary>
        private static PropertyValue? ReadTypedValue(
            Wire wire, ReadOnlySpan<byte> bytes, ZnTypeRef type, PropertyValue? existing, TypeRegistry registry)
        {
            var r = new ZtfsReader(bytes);
            switch (type.Kind)
            {
                case TypeKind.Bool when wire == Wire.Bool:
                    return new ScalarValue(r.ReadBool());
                case TypeKind.Int when wire == Wire.VarIntSigned:
                    return new ScalarValue(ZtfsWireFormat.ReadZigZag(ref r));
                case TypeKind.Float when wire == Wire.Fixed32:
                    return new ScalarValue((double)r.ReadSingle());
                case TypeKind.Double when wire == Wire.Fixed64:
                    return new ScalarValue(r.ReadDouble());
                case TypeKind.String or TypeKind.Name when wire == Wire.AssetRef && bytes.Length == 16:
                    // ResourceRef の 16B → guid 文字列に戻す(エディタ内表現)。
                    return new ScalarValue(new AssetId(r.ReadUInt64(), r.ReadUInt64()).ToString());
                case TypeKind.String or TypeKind.Name when wire == Wire.String:
                    return new ScalarValue(Encoding.UTF8.GetString(bytes));
                case TypeKind.String or TypeKind.Name when wire == Wire.Null:
                    // 配列要素の「参照なし」スロット(書き込み側が Null で位置を保った)。
                    return new ScalarValue(string.Empty);
                case TypeKind.Enum when wire == Wire.VarIntSigned:
                    return new EnumValue(ZtfsWireFormat.ReadZigZag(ref r));
                case TypeKind.Struct when wire == Wire.Struct:
                    if (type.StructId is { } structId && registry.FindStruct(structId) is { } structType)
                    {
                        var nested = existing as StructValue ?? new StructValue();
                        ReadObject(ref r, structType.Fields, nested, registry, structType.Name);
                        return nested;
                    }
                    return null;
                case TypeKind.Array when wire == Wire.Array && type.Element is { } elementType:
                {
                    int count = ZtfsWireFormat.ReadArrayCount(ref r);
                    var array = new ArrayValue();
                    for (int i = 0; i < count; i++)
                    {
                        ReadOnlySpan<byte> itemBytes = ZtfsWireFormat.ReadArrayItem(ref r, out Wire itemWire);
                        // 要素は位置が意味を持つ(index=materialSlot 等)ので、読めない要素も既定値で場所を埋める。
                        array.Items.Add(ReadTypedValue(itemWire, itemBytes, elementType, null, registry)
                            ?? new ScalarValue(string.Empty));
                    }
                    return array;
                }
                default:
                    return null; // kind 不一致は skip(既定のまま)
            }
        }
    }
}
