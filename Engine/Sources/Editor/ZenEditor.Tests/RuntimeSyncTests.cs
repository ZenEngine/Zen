using System;
using System.Collections.Generic;
using Xunit;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Mock;
using ZenEditor.Reflection.Runtime;

namespace ZenEditor.Tests
{
    /// <summary>
    /// ランタイム同期の試作。エディタ側 proxy(RuntimeObject)とランタイム側テーブルを、ハンドル単位で
    /// 双方向に同期する。両側がマップテーブルを持つ(Capcom/RE 流)。エコーでループしないことも確認。
    /// </summary>
    public class RuntimeSyncTests
    {
        private static (TypeRegistry Reg, ZnClass Cls) Schema()
        {
            TypeRegistry reg = MockSchemaProvider.Build();
            return (reg, reg.FindClass("StaticMeshComponent")!);
        }

        [Fact]
        public void ObjectRegistry_ResolvesById()
        {
            (TypeRegistry reg, ZnClass cls) = Schema();
            var registry = new ObjectRegistry();
            ZnObject obj = ZnObject.NewObject(reg, cls);

            registry.Register(obj);
            Assert.Same(obj, registry.Resolve(obj.Id));

            registry.Unregister(obj.Id);
            Assert.Null(registry.Resolve(obj.Id));
        }

        [Fact]
        public void EditorEdit_PushesToRuntime()
        {
            (TypeRegistry reg, ZnClass cls) = Schema();
            var rt = new FakeRuntime();
            using var sync = new RuntimeSync(rt);
            RuntimeObject proxy = RuntimeObject.Create(reg, cls, handle: 42);
            sync.Track(proxy);

            proxy.Set("BoundsScale", new ScalarValue(3.0)); // 詳細パネル相当の編集

            Assert.Equal(3.0, ((ScalarValue)rt.Read(42, "BoundsScale")!).AsDouble());
        }

        [Fact]
        public void RuntimeChange_AppliesToProxy_WithoutEcho()
        {
            (TypeRegistry reg, ZnClass cls) = Schema();
            var rt = new FakeRuntime();
            using var sync = new RuntimeSync(rt);
            RuntimeObject proxy = RuntimeObject.Create(reg, cls, handle: 7);
            sync.Track(proxy);

            rt.RuntimeMutate(7, "BoundsScale", new ScalarValue(9.0)); // ランタイム発の変更

            Assert.Equal(9.0, ((ScalarValue)proxy.Get("BoundsScale")!).AsDouble()); // proxy へ反映
            Assert.Equal(0, rt.SendCount); // 受信適用は送り返さない(ループしない)
        }

        [Fact]
        public void RoundTrip_BothDirections()
        {
            (TypeRegistry reg, ZnClass cls) = Schema();
            var rt = new FakeRuntime();
            using var sync = new RuntimeSync(rt);
            RuntimeObject proxy = RuntimeObject.Create(reg, cls, handle: 1);
            sync.Track(proxy);

            proxy.Set("BoundsScale", new ScalarValue(2.0));        // editor → runtime
            Assert.Equal(2.0, ((ScalarValue)rt.Read(1, "BoundsScale")!).AsDouble());

            rt.RuntimeMutate(1, "BoundsScale", new ScalarValue(5.0)); // runtime → editor
            Assert.Equal(5.0, ((ScalarValue)proxy.Get("BoundsScale")!).AsDouble());

            Assert.Equal(1, rt.SendCount); // editor 起点の1回だけ。受信適用は送り返していない
        }

        [Fact]
        public void OneWay_AppliesInbound_ButDoesNotPushEdits()
        {
            (TypeRegistry reg, ZnClass cls) = Schema();
            var rt = new FakeRuntime();
            using var sync = new RuntimeSync(rt);
            RuntimeObject proxy = RuntimeObject.Create(reg, cls, handle: 10);
            sync.Track(proxy, SyncMode.OneWay);

            proxy.Set("BoundsScale", new ScalarValue(3.0)); // ツール編集は送らない(読み取り専用ミラー)
            Assert.Equal(0, rt.SendCount);
            Assert.Null(rt.Read(10, "BoundsScale"));

            rt.RuntimeMutate(10, "BoundsScale", new ScalarValue(7.0)); // 受信は適用する
            Assert.Equal(7.0, ((ScalarValue)proxy.Get("BoundsScale")!).AsDouble());
        }

        [Fact]
        public void OneWayToSource_PushesEdits_ButIgnoresInbound()
        {
            (TypeRegistry reg, ZnClass cls) = Schema();
            var rt = new FakeRuntime();
            using var sync = new RuntimeSync(rt);
            RuntimeObject proxy = RuntimeObject.Create(reg, cls, handle: 20);
            sync.Track(proxy, SyncMode.OneWayToSource);

            proxy.Set("BoundsScale", new ScalarValue(4.0)); // ツール編集は送る(マニピュレータ等)
            Assert.Equal(4.0, ((ScalarValue)rt.Read(20, "BoundsScale")!).AsDouble());

            rt.RuntimeMutate(20, "BoundsScale", new ScalarValue(9.0)); // 受信は無視(proxy は据え置き)
            Assert.Equal(4.0, ((ScalarValue)proxy.Get("BoundsScale")!).AsDouble());
        }

        [Fact]
        public void NegativeHandle_RuntimeOriginated_SyncsToo()
        {
            // Capcom 規約: ランタイム生成インスタンスは負の ID。ハンドルが符号付きでも同期できる。
            (TypeRegistry reg, ZnClass cls) = Schema();
            var rt = new FakeRuntime();
            using var sync = new RuntimeSync(rt);
            RuntimeObject proxy = RuntimeObject.Create(reg, cls, handle: -1);
            sync.Track(proxy);

            rt.RuntimeMutate(-1, "BoundsScale", new ScalarValue(2.5));
            Assert.Equal(2.5, ((ScalarValue)proxy.Get("BoundsScale")!).AsDouble());

            proxy.Set("BoundsScale", new ScalarValue(8.0));
            Assert.Equal(8.0, ((ScalarValue)rt.Read(-1, "BoundsScale")!).AsDouble());
        }
    }
}
