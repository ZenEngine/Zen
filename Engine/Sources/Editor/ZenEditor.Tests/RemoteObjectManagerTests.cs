using Xunit;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Mock;
using ZenEditor.Reflection.Runtime;

namespace ZenEditor.Tests
{
    /// <summary>
    /// リモートオブジェクトの生成/破棄同期 + 二重テーブル(ツール=正ID / ランタイム=負ID)。
    /// </summary>
    public class RemoteObjectManagerTests
    {
        private static (TypeRegistry Reg, ZnClass Cls) Schema()
        {
            TypeRegistry reg = MockSchemaProvider.Build();
            return (reg, reg.FindClass("StaticMeshComponent")!);
        }

        [Fact]
        public void ToolCreate_InstantiatesOnRuntime_WithPositiveId()
        {
            (TypeRegistry reg, ZnClass cls) = Schema();
            var rt = new FakeRuntime();
            using var mgr = new RemoteObjectManager(rt, reg);

            RuntimeObject obj = mgr.Create(cls);

            Assert.True(obj.Handle > 0);                       // ツール生成=正
            Assert.True(rt.HasInstance(obj.Handle));           // ランタイム側テーブルにも実体化
            Assert.Equal("StaticMeshComponent", rt.InstanceType(obj.Handle));
            Assert.Same(obj, mgr.Resolve(obj.Handle));         // エディタ側テーブル
        }

        [Fact]
        public void ToolCreate_ThenEdit_SyncsProperty()
        {
            (TypeRegistry reg, ZnClass cls) = Schema();
            var rt = new FakeRuntime();
            using var mgr = new RemoteObjectManager(rt, reg);

            RuntimeObject obj = mgr.Create(cls);
            obj.Set("BoundsScale", new ScalarValue(4.0));

            Assert.Equal(4.0, ((ScalarValue)rt.Read(obj.Handle, "BoundsScale")!).AsDouble());
        }

        [Fact]
        public void RuntimeCreate_BuildsProxy_WithNegativeId()
        {
            (TypeRegistry reg, ZnClass cls) = Schema();
            var rt = new FakeRuntime();
            using var mgr = new RemoteObjectManager(rt, reg);

            var initial = new StructValue();
            initial.Fields["BoundsScale"] = new ScalarValue(3.0);
            long id = rt.RuntimeCreate("StaticMeshComponent", initial);

            Assert.True(id < 0);                               // ランタイム生成=負
            RuntimeObject? proxy = mgr.Resolve(id);
            Assert.NotNull(proxy);
            Assert.Equal(3.0, ((ScalarValue)proxy!.Get("BoundsScale")!).AsDouble());

            // 生成後の双方向同期も効く: ランタイム発の変更 → proxy。
            rt.RuntimeMutate(id, "BoundsScale", new ScalarValue(9.0));
            Assert.Equal(9.0, ((ScalarValue)proxy.Get("BoundsScale")!).AsDouble());
        }

        [Fact]
        public void ToolDestroy_RemovesFromBothTables()
        {
            (TypeRegistry reg, ZnClass cls) = Schema();
            var rt = new FakeRuntime();
            using var mgr = new RemoteObjectManager(rt, reg);

            RuntimeObject obj = mgr.Create(cls);
            long handle = obj.Handle;
            mgr.Destroy(obj);

            Assert.Null(mgr.Resolve(handle));      // エディタ側テーブルから消える
            Assert.False(rt.HasInstance(handle));  // ランタイム側テーブルからも消える
        }

        [Fact]
        public void RuntimeDestroy_RemovesProxy()
        {
            (TypeRegistry reg, ZnClass cls) = Schema();
            var rt = new FakeRuntime();
            using var mgr = new RemoteObjectManager(rt, reg);

            long id = rt.RuntimeCreate("StaticMeshComponent", new StructValue());
            Assert.NotNull(mgr.Resolve(id));

            rt.RuntimeDestroy(id);
            Assert.Null(mgr.Resolve(id));
        }
    }
}
