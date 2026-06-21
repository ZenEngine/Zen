using System;
using System.Collections.Generic;

namespace ZenEditor.Reflection.Runtime
{
    /// <summary>
    /// リモートオブジェクトの生成/破棄とプロパティ同期を束ねる。エディタ側のインスタンステーブル
    /// (handle → proxy)を持ち、ランタイム側も同型のテーブルを持つ前提(Capcom 流の二重テーブル)。
    /// ID 規約: **ツール生成=正 / ランタイム生成=負**。型名→スキーマ(<see cref="ZnClass"/>)の解決には
    /// 注入した <see cref="TypeRegistry"/>(= RuntimeType カタログ相当)を使う。
    /// </summary>
    public sealed class RemoteObjectManager : IDisposable
    {
        private readonly IRuntimeBridge _bridge;
        private readonly TypeRegistry _types;
        private readonly RuntimeSync _sync;
        private readonly InstanceIdAllocator _ids = new();
        private readonly Dictionary<long, RuntimeObject> _table = new();

        public RemoteObjectManager(IRuntimeBridge bridge, TypeRegistry types)
        {
            _bridge = bridge;
            _types = types;
            _sync = new RuntimeSync(bridge);
            _bridge.InstanceCreated += OnInstanceCreated;
            _bridge.InstanceDestroyed += OnInstanceDestroyed;
        }

        /// <summary>エディタ側インスタンステーブル(handle → proxy)。</summary>
        public IReadOnlyDictionary<long, RuntimeObject> Table => _table;

        public RuntimeObject? Resolve(long handle) => _table.TryGetValue(handle, out RuntimeObject? o) ? o : null;

        /// <summary>
        /// ツールがインスタンスを生成する。正の ID を割り当て、スキーマ既定で proxy を作り、テーブル登録 +
        /// 同期登録し、ランタイムへ生成要求(初期値つき)を送る。
        /// </summary>
        public RuntimeObject Create(ZnClass cls, SyncMode mode = SyncMode.TwoWay)
        {
            long id = _ids.NextToolId(); // 正
            var obj = RuntimeObject.Create(_types, cls, id);
            _table[id] = obj;
            _sync.Track(obj, mode);
            _bridge.SendCreate(id, cls.Name, obj.Values);
            return obj;
        }

        /// <summary>ツールがインスタンスを破棄する。テーブル/同期から外し、ランタイムへ破棄要求を送る。</summary>
        public void Destroy(RuntimeObject obj)
        {
            if (_table.Remove(obj.Handle))
            {
                _sync.Untrack(obj);
                _bridge.SendDestroy(obj.Handle);
            }
        }

        // ランタイム発の生成(負の ID)。型名からスキーマを引いて proxy を構築・登録・同期。
        private void OnInstanceCreated(long handle, string typeName, StructValue initial)
        {
            if (_table.ContainsKey(handle) || _types.FindClass(typeName) is not { } cls)
            {
                return;
            }
            var obj = RuntimeObject.FromValues(cls, initial, handle);
            _table[handle] = obj;
            _sync.Track(obj, SyncMode.TwoWay);
        }

        private void OnInstanceDestroyed(long handle)
        {
            if (_table.TryGetValue(handle, out RuntimeObject? obj))
            {
                _table.Remove(handle);
                _sync.Untrack(obj);
            }
        }

        public void Dispose()
        {
            _bridge.InstanceCreated -= OnInstanceCreated;
            _bridge.InstanceDestroyed -= OnInstanceDestroyed;
            _sync.Dispose();
        }
    }
}
