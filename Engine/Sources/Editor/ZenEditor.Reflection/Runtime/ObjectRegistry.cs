using System.Collections.Generic;

namespace ZenEditor.Reflection.Runtime
{
    /// <summary>
    /// <see cref="ObjectId"/> → オブジェクトの解決テーブル(エディタ側)。参照値(<see cref="ObjectRefValue"/>)の
    /// 解決や、ランタイム同期での proxy 引き当てに使う。ランタイム側も同種のハンドルテーブルを持つ前提。
    /// </summary>
    public sealed class ObjectRegistry
    {
        private readonly Dictionary<ObjectId, ZnObject> _byId = new();

        public void Register(ZnObject obj) => _byId[obj.Id] = obj;

        public void Unregister(ObjectId id) => _byId.Remove(id);

        public ZnObject? Resolve(ObjectId id) => _byId.TryGetValue(id, out ZnObject? o) ? o : null;

        public bool TryResolve(ObjectId id, out ZnObject obj) => _byId.TryGetValue(id, out obj!);

        public IReadOnlyCollection<ZnObject> Objects => _byId.Values;

        public int Count => _byId.Count;
    }
}
