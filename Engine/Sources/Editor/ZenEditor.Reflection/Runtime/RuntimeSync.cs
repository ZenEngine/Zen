using System;
using System.Collections.Generic;
using System.ComponentModel;

namespace ZenEditor.Reflection.Runtime
{
    /// <summary>
    /// エディタ⇔ランタイムのプロパティ同期トランスポート。実体は gRPC クライアント、テストは Fake。
    /// ハンドル(<see cref="RuntimeObject.Handle"/>)単位でプロパティ値を送受する。
    /// </summary>
    public interface IRuntimeBridge
    {
        /// <summary>エディタ→ランタイム: プロパティ変更を送る。</summary>
        void Send(long handle, string property, PropertyValue value);

        /// <summary>ランタイム→エディタ: 変更を受け取る(物理・他クライアント・スクリプト等が起点)。</summary>
        event Action<long, string, PropertyValue>? Received;

        // ---- ライフサイクル(リモートオブジェクトの生成/破棄)----

        /// <summary>エディタ→ランタイム: インスタンス生成要求(初期値つき)。</summary>
        void SendCreate(long handle, string typeName, StructValue initial);

        /// <summary>エディタ→ランタイム: インスタンス破棄要求。</summary>
        void SendDestroy(long handle);

        /// <summary>ランタイム→エディタ: インスタンス生成通知(handle, typeName, 初期値)。</summary>
        event Action<long, string, StructValue>? InstanceCreated;

        /// <summary>ランタイム→エディタ: インスタンス破棄通知。</summary>
        event Action<long>? InstanceDestroyed;
    }

    /// <summary>
    /// ランタイム proxy(<see cref="RuntimeObject"/>)とブリッジを双方向同期する。エディタ側のマップテーブル
    /// (handle→proxy)を保持し、ランタイム側も同様のテーブルを持つ前提(Capcom/RE 流の二重テーブル)。
    /// 受信適用中は送り返さない(エコー/ループ防止)。
    /// </summary>
    public sealed class RuntimeSync : IDisposable
    {
        private readonly IRuntimeBridge _bridge;
        private readonly Dictionary<long, (RuntimeObject Obj, SyncMode Mode)> _byHandle = new();
        private bool _applyingInbound;

        public RuntimeSync(IRuntimeBridge bridge)
        {
            _bridge = bridge;
            _bridge.Received += OnReceived;
        }

        /// <summary>proxy を同期対象に登録。<paramref name="mode"/> で方向を指定(既定は双方向)。</summary>
        public void Track(RuntimeObject obj, SyncMode mode = SyncMode.TwoWay)
        {
            _byHandle[obj.Handle] = (obj, mode);
            obj.PropertyChanged += OnProxyChanged;
        }

        public void Untrack(RuntimeObject obj)
        {
            _byHandle.Remove(obj.Handle);
            obj.PropertyChanged -= OnProxyChanged;
        }

        // 編集(write-through)→ ランタイムへ送信。OneWay(受信専用)では送らない。受信適用起点も送り返さない。
        private void OnProxyChanged(object? sender, PropertyChangedEventArgs e)
        {
            if (_applyingInbound || sender is not RuntimeObject obj || e.PropertyName is not { } prop)
            {
                return;
            }
            if (_byHandle.TryGetValue(obj.Handle, out var entry)
                && entry.Mode is SyncMode.TwoWay or SyncMode.OneWayToSource
                && obj.Get(prop) is { } value)
            {
                _bridge.Send(obj.Handle, prop, value);
            }
        }

        // ランタイム発の変更 → proxy へ適用。OneWayToSource(送信専用)では適用しない。ガード中は送り返さない。
        private void OnReceived(long handle, string property, PropertyValue value)
        {
            if (!_byHandle.TryGetValue(handle, out var entry)
                || entry.Mode is not (SyncMode.TwoWay or SyncMode.OneWay))
            {
                return;
            }
            _applyingInbound = true;
            try
            {
                entry.Obj.Set(property, value);
            }
            finally
            {
                _applyingInbound = false;
            }
        }

        public void Dispose() => _bridge.Received -= OnReceived;
    }
}
