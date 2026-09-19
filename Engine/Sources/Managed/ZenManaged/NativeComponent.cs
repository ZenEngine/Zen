namespace ZenManaged;

/// <summary>
/// native(C++)コンポーネントの生成ラッパー(NativeComponents.g.cs)の登録簿。
/// 公開 API は全コンポーネントを <see cref="Component"/> として一本化するため、
/// backend(native/managed)の分岐はこの registry への有無で行う——公開型には漏らさない。
///
/// ラッパー方針(fake null 禁止の継承): ラッパーは Entity ハンドル+TypeId だけを持つ thin class で、
/// native オブジェクトの寿命は掴まない。コンポーネントが消えてもラッパーは安全なままで、
/// 各プロパティアクセスが false/既定値に落ちるだけ。同一性は参照ではなく <see cref="Component.Handle"/>
/// の値等価(GetComponent を 2 回呼ぶと別インスタンスが返る——キャッシュはしない)。
/// </summary>
internal static class NativeComponentRegistry
{
    internal readonly struct Entry
    {
        public required uint TypeId { get; init; }
        public required string TypeName { get; init; }
        public required Func<Entity, Component> Factory { get; init; }
    }

    private static readonly Dictionary<Type, Entry> _byType = new();
    private static readonly Dictionary<uint, Entry> _byTypeId = new();

    /// <summary>生成コード(NativeComponents.g.cs の RegisterAll)から呼ばれる。</summary>
    internal static void Register(Type type, uint typeId, string typeName, Func<Entity, Component> factory)
    {
        var entry = new Entry { TypeId = typeId, TypeName = typeName, Factory = factory };
        _byType[type] = entry;
        _byTypeId[typeId] = entry;
    }

    internal static bool TryGet(Type type, out Entry entry) => _byType.TryGetValue(type, out entry);

    internal static bool TryGetByTypeId(uint typeId, out Entry entry) => _byTypeId.TryGetValue(typeId, out entry);
}
