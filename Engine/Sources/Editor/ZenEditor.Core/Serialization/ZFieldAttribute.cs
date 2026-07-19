using System;

namespace ZenEditor.Core.Serialization
{
    /// <summary>
    /// 永続 FieldId(AssetSystemV2 §3/§4)。source payload の wire キーはプロパティ名ではなく
    /// この ID になる — **rename が破壊的変更でなくなる**。
    ///
    /// 規約:
    /// - 直列化対象(public get/set プロパティ)には**必須**(欠落は直列化時に例外 = ビルド近傍で検出)。
    /// - 型内で一意。**削除した ID は再利用しない**(tombstone。コメントで `// Field 3: 廃止(旧 Foo)`
    ///   と残すこと — 再利用すると古いデータが別の意味で読まれる)。
    /// - 付番は 1 始まりの手書き(diff で見える。自動採番はしない)。
    /// </summary>
    [AttributeUsage(AttributeTargets.Property, AllowMultiple = false, Inherited = true)]
    public sealed class ZFieldAttribute : Attribute
    {
        public ZFieldAttribute(int id) => Id = id;

        public int Id { get; }
    }
}
