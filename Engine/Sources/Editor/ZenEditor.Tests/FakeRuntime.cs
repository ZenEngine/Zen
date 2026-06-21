using System;
using System.Collections.Generic;
using System.Threading;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Runtime;

namespace ZenEditor.Tests
{
    /// <summary>
    /// ランタイム側を模した <see cref="IRuntimeBridge"/>。ランタイム側のマップテーブル(handle→型名/プロパティ)を
    /// 持ち(=向こうのテーブル)、生成/破棄・プロパティ変更を双方向にシミュレートする。
    /// ランタイム生成インスタンスは負の ID を割り当てる(Capcom 規約)。
    /// </summary>
    internal sealed class FakeRuntime : IRuntimeBridge
    {
        private readonly Dictionary<long, string> _types = new();                       // handle → 型名
        private readonly Dictionary<long, Dictionary<string, PropertyValue>> _props = new(); // handle → プロパティ
        private long _nextRuntimeId; // 0 → -1, -2, ...(負)

        public int SendCount { get; private set; }

        public event Action<long, string, PropertyValue>? Received;
        public event Action<long, string, StructValue>? InstanceCreated;
        public event Action<long>? InstanceDestroyed;

        // ---- editor → runtime(受信してテーブルへ反映)----

        public void Send(long handle, string property, PropertyValue value)
        {
            SendCount++;
            Store(handle, property, value);
        }

        public void SendCreate(long handle, string typeName, StructValue initial)
        {
            _types[handle] = typeName;
            foreach (KeyValuePair<string, PropertyValue> kv in initial.Fields)
            {
                Store(handle, kv.Key, kv.Value.Clone());
            }
        }

        public void SendDestroy(long handle)
        {
            _types.Remove(handle);
            _props.Remove(handle);
        }

        // ---- ランタイムテーブルの参照(検証用)----

        public bool HasInstance(long handle) => _types.ContainsKey(handle);
        public string? InstanceType(long handle) => _types.TryGetValue(handle, out string? t) ? t : null;
        public PropertyValue? Read(long handle, string property) =>
            _props.TryGetValue(handle, out var d) && d.TryGetValue(property, out var v) ? v : null;

        // ---- runtime → editor(シミュレート)----

        public void RuntimeMutate(long handle, string property, PropertyValue value)
        {
            Store(handle, property, value);
            Received?.Invoke(handle, property, value);
        }

        /// <summary>ランタイムがインスタンスを生成し、エディタへ通知する。負の ID を返す。</summary>
        public long RuntimeCreate(string typeName, StructValue initial)
        {
            long id = Interlocked.Decrement(ref _nextRuntimeId); // -1, -2, ...
            _types[id] = typeName;
            foreach (KeyValuePair<string, PropertyValue> kv in initial.Fields)
            {
                Store(id, kv.Key, kv.Value.Clone());
            }
            InstanceCreated?.Invoke(id, typeName, initial);
            return id;
        }

        public void RuntimeDestroy(long handle)
        {
            _types.Remove(handle);
            _props.Remove(handle);
            InstanceDestroyed?.Invoke(handle);
        }

        private void Store(long handle, string property, PropertyValue value)
        {
            if (!_props.TryGetValue(handle, out var d))
            {
                _props[handle] = d = new();
            }
            d[property] = value;
        }
    }
}
