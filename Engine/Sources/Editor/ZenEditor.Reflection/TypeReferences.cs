using System;
using System.Collections.Generic;

namespace ZenEditor.Reflection
{
    /// <summary>型参照の値の状態(<see cref="TypeReferences.Check"/>)。</summary>
    public enum TypeReferenceStatus
    {
        /// <summary>未指定(空文字列)。</summary>
        None,
        /// <summary>型制約の派生で、作れる型。</summary>
        Valid,
        /// <summary>その名前の型が無い(改名・削除・ランタイムが型をまだ出していない)。</summary>
        UnknownType,
        /// <summary>型はあるが、型制約の派生ではない。</summary>
        NotDerived,
        /// <summary>派生だが作れない(抽象)。</summary>
        NotConstructible,
        /// <summary>旧名で入っている(型は改名済み。解決はできる。選び直すか保存し直すと新名になる)。</summary>
        RenamedType,
    }

    /// <summary>
    /// 型参照(C# <c>SubclassOf&lt;T&gt;</c> / C++ <c>TSubclassOf&lt;T&gt;</c>)の候補列挙と検査(<c>Docs/Design/ScriptData.md</c> §2)。
    /// 型の関係は schema の super をたどって判定する(スクリプト型は実際の基底を super に出す)。
    /// 詳細パネルの選択欄と cook の検査が同じ規則を使う。
    /// </summary>
    public static class TypeReferences
    {
        /// <summary>baseName の派生(自身を含む)で作れる class を名前順に返す。</summary>
        public static IReadOnlyList<ZnClass> Candidates(TypeRegistry registry, string baseName)
        {
            var result = new List<ZnClass>();
            foreach (ZnType type in registry.Types.Values)
            {
                if (type is ZnClass { Constructible: true } cls && DerivesFrom(registry, cls, baseName))
                {
                    result.Add(cls);
                }
            }
            result.Sort(static (a, b) => string.CompareOrdinal(a.Name, b.Name));
            return result;
        }

        /// <summary>値(型名)を型制約に照らして検査する。</summary>
        public static TypeReferenceStatus Check(TypeRegistry registry, string baseName, string? value)
        {
            if (string.IsNullOrEmpty(value))
            {
                return TypeReferenceStatus.None;
            }
            if (registry.FindClass(value) is not { } cls)
            {
                return TypeReferenceStatus.UnknownType;
            }
            if (!DerivesFrom(registry, cls, baseName))
            {
                return TypeReferenceStatus.NotDerived;
            }
            if (!cls.Constructible)
            {
                return TypeReferenceStatus.NotConstructible;
            }
            return registry.TryGetRenamed(value, out _) ? TypeReferenceStatus.RenamedType : TypeReferenceStatus.Valid;
        }

        /// <summary>
        /// 値の中の型参照を全部検査する(ネストした struct・配列の要素を含む)。問題のあるものだけを
        /// (フィールドのパス, 値, 状態) で返す。cook の検査用。
        /// </summary>
        public static IReadOnlyList<(string Path, string Value, TypeReferenceStatus Status)> Validate(
            TypeRegistry registry, IReadOnlyList<Property> fields, StructValue values)
        {
            var problems = new List<(string, string, TypeReferenceStatus)>();
            ValidateFields(registry, fields, values, prefix: string.Empty, problems);
            return problems;
        }

        private static void ValidateFields(
            TypeRegistry registry, IReadOnlyList<Property> fields, StructValue values, string prefix,
            List<(string, string, TypeReferenceStatus)> problems)
        {
            foreach (Property field in fields)
            {
                if (values.Fields.TryGetValue(field.Name, out PropertyValue? value))
                {
                    ValidateValue(registry, field.Type, value, prefix + field.Name, problems);
                }
            }
        }

        private static void ValidateValue(
            TypeRegistry registry, ZnTypeRef type, PropertyValue value, string path,
            List<(string, string, TypeReferenceStatus)> problems)
        {
            if (type.IsTypeReference && value is ScalarValue scalar)
            {
                string name = scalar.AsString();
                TypeReferenceStatus status = Check(registry, type.SubclassBaseName!, name);
                // 旧名は解決できる(ランタイムも旧名で引く)ので問題にしない。表示は選択欄が出す。
                if (status is not (TypeReferenceStatus.None or TypeReferenceStatus.Valid or TypeReferenceStatus.RenamedType))
                {
                    problems.Add((path, name, status));
                }
                return;
            }
            if (type.Kind is TypeKind.Array or TypeKind.Set && type.Element is { } element && value is ArrayValue array)
            {
                for (int i = 0; i < array.Items.Count; i++)
                {
                    ValidateValue(registry, element, array.Items[i], $"{path}[{i}]", problems);
                }
                return;
            }
            if (type.Kind == TypeKind.Struct && type.StructId is { } structId && value is StructValue nested
                && registry.FindStruct(structId) is { } zs)
            {
                ValidateFields(registry, zs.Fields, nested, path + ".", problems);
            }
        }

        /// <summary>cls が baseName(またはその派生)か(schema の super をたどる)。</summary>
        public static bool DerivesFrom(TypeRegistry registry, ZnClass cls, string baseName)
        {
            var visited = new HashSet<TypeId>();
            for (ZnClass? current = cls; current != null && visited.Add(current.Id);
                 current = current.BaseId is { } baseId ? registry.FindClass(baseId) : null)
            {
                if (string.Equals(current.Name, baseName, StringComparison.Ordinal))
                {
                    return true;
                }
            }
            return false;
        }

        /// <summary>状態の説明(UI・cook のメッセージ)。</summary>
        public static string Describe(TypeReferenceStatus status, string baseName) => status switch
        {
            TypeReferenceStatus.UnknownType => "型が見つかりません",
            TypeReferenceStatus.NotDerived => $"{baseName} の派生ではありません",
            TypeReferenceStatus.NotConstructible => "作れない型です(抽象)",
            TypeReferenceStatus.RenamedType => "旧名です(型は改名されています。選び直すと新名になります)",
            _ => string.Empty,
        };
    }
}
