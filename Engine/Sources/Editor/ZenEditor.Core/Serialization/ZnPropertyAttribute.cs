using System;

namespace ZenEditor.Core.Serialization
{
    /// <summary>
    /// 直列化対象マーカー(オプトイン)。付けた public get/set プロパティだけが ZTFS v2 の wire に載る。
    /// wire キーはプロパティ名そのもの(番号採番なし)— リネームは wire 破壊(再 import/再保存前提)。
    /// C++ の ZNPROPERTY() と対称の「宣言だけで完結する」注釈。
    /// </summary>
    [AttributeUsage(AttributeTargets.Property)]
    public sealed class ZnPropertyAttribute : Attribute
    {
    }

    /// <summary>
    /// 多相直列化の実行時型マーカー。抽象宣言型のメンバ/要素に実体として現れる型に付ける。
    /// schema name(wire の "$type" 判別子)は省略時クラス短名、必要なら明示。
    /// 登録コードは不要 — シリアライザが基底型ごとにロード済みアセンブリを走査してキャッシュする。
    /// </summary>
    [AttributeUsage(AttributeTargets.Class, Inherited = false)]
    public sealed class ZnClassAttribute : Attribute
    {
        public ZnClassAttribute(string? schemaName = null) => SchemaName = schemaName;

        /// <summary>wire に書く型名(null = クラス短名)。</summary>
        public string? SchemaName { get; }
    }
}
