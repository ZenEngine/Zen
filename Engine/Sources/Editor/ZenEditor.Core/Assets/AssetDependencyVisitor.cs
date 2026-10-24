using System;
using System.Collections;
using System.Collections.Generic;
using ZenEditor.Core.Serialization;

namespace ZenEditor.Core.Assets
{
    /// <summary>参照の種別(AssetSystemV2 §2 RefKind。ImportMap の 1 列になる)。</summary>
    public enum AssetRefKind
    {
        /// <summary>ロード時に閉包へ含める(Load は Hard 閉包の合流で完了)。</summary>
        Hard = 0,
        /// <summary>identity のみ保持。ロードは明示要求時。</summary>
        Soft = 1,
        /// <summary>residency manager 経由(型のみ予約)。</summary>
        Streaming = 2,
        /// <summary>cook で strip される参照。</summary>
        EditorOnly = 3,
    }

    public readonly record struct AssetDependency(AssetId Id, AssetRefKind Kind);

    /// <summary>
    /// Dependency Visitor(AssetSystemV2 §4/§8): アセットの object graph を**型駆動**で歩き、
    /// 参照フィールドから ImportMap の元データを機械生成する。**手動の依存申告 API は存在しない**
    /// (実装者は参照フィールドの型を選ぶだけ。型 = RefKind の意味 — アノテーションで別指定しない)。
    ///
    /// 走査面は FieldTaggedSerializer と同じメンバ表([ZnProperty] オプトイン・bulk 除外)= wire に載る面と一致。
    /// v1(N1 時点)の型 → RefKind 規則:
    /// - <see cref="HardAssetId{T}"/> → Hard(閉包に入る) / <see cref="SoftAssetId{T}"/> → Soft(入らない)。
    ///   **RefKind は型が決める**(アノテーションで別指定しない。AssetSystemV2.md §2)。どちらも中身は id だけで、
    ///   実体は保持しない —— エディタは実体を生かす責任を持たない(生かすのは AssetManager のキャッシュ)。
    /// - 型付きの <see cref="AssetId{T}"/> を**フィールドに使うのは禁止**(分類漏れ)。見つけたら fail-loud で弾く
    ///   —— どちらの RefKind か決めるのは宣言者の責任で、既定へ倒すと「考えずに書いた結果」が固定化するため。
    ///   API 引数や一般の型付き identity としての <see cref="AssetId{T}"/> は従来どおり使ってよい。
    /// - 無印(型なし)の <see cref="AssetId"/> → 現状 Hard。参照先の型が静的に決まらない場所
    ///   (MaterialInstanceAsset.Parent 等)で使われており、Hard/Soft の型なし版を用意するまでは暫定。
    /// - byte[] ブロブの中は見ない(型情報が無い)。旧 ZTBS 内包ブロブは AssetReferenceScanner が
    ///   バイト走査でカバーし続け、N5 のブロブ廃止で不要になる。
    /// - Guid 風文字列は数えない(バイト走査のヒューリスティクスは持ち込まない。
    ///   文字列参照を持つ型は N2 で参照型フィールドへ移行する)。
    /// </summary>
    public static class AssetDependencyVisitor
    {
        /// <summary>
        /// graph 中の参照を列挙する(AssetId.Empty は除外・同一 Id は 1 回)。
        /// <c>[ZnProperty(EditorOnly = true)]</c> の下にある参照は EditorOnly として載る
        /// (cook の封筒転写で落ちる)。同じ Id が通常の面からも到達できる場合は
        /// <b>強いほう(Hard)が勝つ</b> — 片方の経路がエディタ専用でも、実行時に要ることは変わらない。
        /// </summary>
        public static IReadOnlyList<AssetDependency> Visit(object asset)
        {
            var result = new List<AssetDependency>();
            var kindById = new Dictionary<AssetId, int>(); // Id → result の添字
            var visiting = new HashSet<object>(ReferenceEqualityComparer.Instance); // 循環ガード
            VisitValue(asset, asset.GetType(), result, kindById, visiting, editorOnly: false);
            return result;
        }

        /// <summary>型付き参照のジェネリック定義 → RefKind(参照型でなければ null)。</summary>
        private static AssetRefKind? TypedRefKind(Type definition) =>
            definition == typeof(HardAssetId<>) ? AssetRefKind.Hard
            : definition == typeof(SoftAssetId<>) ? AssetRefKind.Soft
            : null;

        /// <summary>Id を 1 回だけ積む。既出なら「弱い EditorOnly → 強い Hard」への昇格だけ許す。</summary>
        private static void Record(
            List<AssetDependency> result, Dictionary<AssetId, int> kindById, AssetId id, bool editorOnly,
            AssetRefKind declared = AssetRefKind.Hard)
        {
            AssetRefKind kind = editorOnly ? AssetRefKind.EditorOnly : declared;
            if (!kindById.TryGetValue(id, out int index))
            {
                kindById[id] = result.Count;
                result.Add(new AssetDependency(id, kind));
                return;
            }
            if (result[index].Kind == AssetRefKind.EditorOnly && kind != AssetRefKind.EditorOnly)
            {
                result[index] = new AssetDependency(id, kind);
            }
        }

        private static void VisitValue(
            object? value, Type declaredType,
            List<AssetDependency> result, Dictionary<AssetId, int> kindById, HashSet<object> visiting,
            bool editorOnly)
        {
            if (value == null)
            {
                return;
            }

            Type type = Nullable.GetUnderlyingType(declaredType) ?? declaredType;
            if (type == typeof(AssetId))
            {
                var id = (AssetId)value;
                if (id != AssetId.Empty)
                {
                    Record(result, kindById, id, editorOnly);
                }
                return;
            }
            if (type.IsGenericType && TypedRefKind(type.GetGenericTypeDefinition()) is { } typedKind)
            {
                // 型付き参照。Value へメンバ走査で降りない(wire でも AssetRef の葉)。
                var id = (AssetId)(type.GetProperty(nameof(HardAssetId<Asset>.Value))!.GetValue(value) ?? AssetId.Empty);
                if (id != AssetId.Empty)
                {
                    Record(result, kindById, id, editorOnly, typedKind);
                }
                return;
            }

            // 葉(プリミティブ・文字列・enum・不透明ブロブ)は参照を持たない。
            if (type.IsPrimitive || type.IsEnum || type == typeof(string) || type == typeof(byte[]))
            {
                return;
            }

            if (value is IEnumerable enumerable and not string)
            {
                Type elementType = ElementTypeOf(type);
                foreach (object? item in enumerable)
                {
                    VisitValue(item, elementType, result, kindById, visiting, editorOnly);
                }
                return;
            }

            if (!visiting.Add(value))
            {
                return;
            }
            // 多相(宣言型 abstract)は wire と同じく実行時型の面を歩く(派生固有の参照を見逃さない)。
            Type memberSurface = FieldTaggedSerializer.IsPolymorphicBase(type) ? value.GetType() : type;
            foreach (FieldTaggedSerializer.Member member in FieldTaggedSerializer.GetMembers(memberSurface))
            {
                if (member.LegacyReadOnly)
                {
                    continue; // レガシー受けは書きに出ない=依存面(ImportMap)にも載せない
                }
                // エディタ専用の項目に入ったら、その下は全部エディタ専用(印は伝播する。解除はしない)。
                VisitValue(member.Get(value), member.Type, result, kindById, visiting,
                    editorOnly || member.EditorOnly);
            }
            visiting.Remove(value);
        }

        private static Type ElementTypeOf(Type type)
        {
            if (type.IsArray)
            {
                return type.GetElementType() ?? typeof(object);
            }
            if (type.IsGenericType && type.GetGenericTypeDefinition() == typeof(List<>))
            {
                return type.GetGenericArguments()[0];
            }
            return typeof(object);
        }
    }
}
