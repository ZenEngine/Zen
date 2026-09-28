using System;

namespace ZenEditor.Reflection.Config
{
    /// <summary>
    /// 配列/リスト(要素が struct)の**要素の見出し**に使うフィールドを指定する。詳細パネルは要素行を
    /// <c>[i]</c> の代わりに <c>[i] 値</c>(例: <c>[0] Density</c>)で出す = 畳んだままでも中身が分かる。
    ///
    /// <para>
    /// ConfigReflector がメタ <c>TitleProperty</c>(フィールド名)へ写し、<c>PropertyHandle</c> の配列展開が読む。
    /// フィールドが無い / 値が空なら従来どおり <c>[i]</c>。
    /// </para>
    /// </summary>
    [AttributeUsage(AttributeTargets.Property | AttributeTargets.Field, AllowMultiple = false)]
    public sealed class TitlePropertyAttribute : Attribute
    {
        public TitlePropertyAttribute(string fieldName) => FieldName = fieldName;

        /// <summary>要素 struct のフィールド名(C# のメンバ名。スキーマ上の名前と同じ)。</summary>
        public string FieldName { get; }
    }
}
