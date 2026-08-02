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
    /// - <see cref="AssetId"/>(直接・配列・ネスト内)→ Hard。Soft/Streaming の専用参照型は N2 で導入。
    /// - byte[] ブロブの中は見ない(型情報が無い)。旧 ZTBS 内包ブロブは AssetReferenceScanner が
    ///   バイト走査でカバーし続け、N5 のブロブ廃止で不要になる。
    /// - Guid 風文字列は数えない(バイト走査のヒューリスティクスは持ち込まない。
    ///   文字列参照を持つ型は N2 で参照型フィールドへ移行する)。
    /// </summary>
    public static class AssetDependencyVisitor
    {
        /// <summary>graph 中の参照を列挙する(AssetId.Empty は除外・同一 Id は最初の RefKind で 1 回)。</summary>
        public static IReadOnlyList<AssetDependency> Visit(object asset)
        {
            var result = new List<AssetDependency>();
            var seen = new HashSet<AssetId>();
            var visiting = new HashSet<object>(ReferenceEqualityComparer.Instance); // 循環ガード
            VisitValue(asset, asset.GetType(), result, seen, visiting);
            return result;
        }

        private static void VisitValue(
            object? value, Type declaredType,
            List<AssetDependency> result, HashSet<AssetId> seen, HashSet<object> visiting)
        {
            if (value == null)
            {
                return;
            }

            Type type = Nullable.GetUnderlyingType(declaredType) ?? declaredType;
            if (type == typeof(AssetId))
            {
                var id = (AssetId)value;
                if (id != AssetId.Empty && seen.Add(id))
                {
                    result.Add(new AssetDependency(id, AssetRefKind.Hard));
                }
                return;
            }
            if (type.IsGenericType && type.GetGenericTypeDefinition() == typeof(AssetId<>))
            {
                // 型付き参照(AssetId<T>)。Value へメンバ走査で降りない(wire でも AssetRef の葉)。
                var id = (AssetId)(type.GetProperty(nameof(AssetId<Asset>.Value))!.GetValue(value) ?? AssetId.Empty);
                if (id != AssetId.Empty && seen.Add(id))
                {
                    result.Add(new AssetDependency(id, AssetRefKind.Hard));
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
                    VisitValue(item, elementType, result, seen, visiting);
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
                VisitValue(member.Get(value), member.Type, result, seen, visiting);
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
