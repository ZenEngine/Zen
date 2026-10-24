using System;

namespace ZenEditor.Reflection.Config
{
    /// <summary>
    /// 文字列プロパティを「型参照」として編集する(値 = 型の正典名。候補 = <see cref="BaseTypeName"/> の派生で作れる型)。
    /// スクリプトの <c>SubclassOf&lt;T&gt;</c> と同じ編集子を設定クラスでも使うためのもの(Docs/Design/ScriptData.md §2)。
    /// ConfigReflector が型を <see cref="ZnTypeRef.TypeReference"/> に写す。候補は編集画面が持つ型の索引から引く
    /// (設定画面はスクリプトのスキーマを重ねた索引を渡す)。
    /// </summary>
    [AttributeUsage(AttributeTargets.Property | AttributeTargets.Field, AllowMultiple = false)]
    public sealed class TypeReferenceAttribute : Attribute
    {
        /// <param name="baseTypeName">型制約(基底の正典名。例 "ZenManaged.GameRules")。</param>
        public TypeReferenceAttribute(string baseTypeName) => BaseTypeName = baseTypeName;

        public string BaseTypeName { get; }
    }
}
