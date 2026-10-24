using System.Collections.Generic;
using Xunit;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Mock;

namespace ZenEditor.Tests
{
    /// <summary>
    /// スキーマ駆動の動的オブジェクト carrier。生成=スキーマ既定、書き込み=write-through + INPC、
    /// 値ストレージ(StructValue)は純データのまま、という設計の検証。
    /// </summary>
    public class ZnObjectTests
    {
        private static (TypeRegistry Reg, ZnClass Cls) Schema()
        {
            TypeRegistry reg = MockSchemaProvider.Build();
            return (reg, reg.FindClass("StaticMeshComponent")!);
        }

        [Fact]
        public void NewObject_InitializesFromSchemaDefaults()
        {
            (TypeRegistry reg, ZnClass cls) = Schema();

            ZnObject obj = ZnObject.NewObject(reg, cls);

            // 同一性が振られ、スキーマ既定で埋まっている(CDO 不要・スキーマが既定の源)。
            Assert.True(obj.Id.IsValid);
            var mobility = Assert.IsType<EnumValue>(obj.Get("Mobility"));
            Assert.Equal(0, mobility.Underlying);
            Assert.IsType<StructValue>(obj.Get("RelativeLocation"));
        }

        [Fact]
        public void NewObject_GivesIndependentInstances()
        {
            (TypeRegistry reg, ZnClass cls) = Schema();

            ZnObject a = ZnObject.NewObject(reg, cls);
            ZnObject b = ZnObject.NewObject(reg, cls);

            a.Set("BoundsScale", new ScalarValue(5.0));

            // 別個体・別 Id。一方の編集が他方に漏れない。
            Assert.NotEqual(a.Id, b.Id);
            Assert.Equal(5.0, ((ScalarValue)a.Get("BoundsScale")!).AsDouble());
            Assert.Equal(0.0, ((ScalarValue)b.Get("BoundsScale")!).AsDouble());
        }

        [Fact]
        public void Set_RaisesPropertyChanged_WithFieldName()
        {
            (TypeRegistry reg, ZnClass cls) = Schema();
            ZnObject obj = ZnObject.NewObject(reg, cls);

            var raised = new List<string?>();
            obj.PropertyChanged += (_, e) => raised.Add(e.PropertyName);

            obj.Set("BoundsScale", new ScalarValue(2.0));

            Assert.Equal(new[] { "BoundsScale" }, raised);
            Assert.Equal(2.0, ((ScalarValue)obj.Get("BoundsScale")!).AsDouble());
        }

        [Fact]
        public void Set_SameValue_DoesNotNotify()
        {
            (TypeRegistry reg, ZnClass cls) = Schema();
            ZnObject obj = ZnObject.NewObject(reg, cls);
            obj.Set("BoundsScale", new ScalarValue(2.0));

            int count = 0;
            obj.PropertyChanged += (_, _) => count++;
            obj.Set("BoundsScale", new ScalarValue(2.0)); // 同値 → 通知しない

            Assert.Equal(0, count);
        }

        [Fact]
        public void Indexer_IsWriteThrough()
        {
            (TypeRegistry reg, ZnClass cls) = Schema();
            ZnObject obj = ZnObject.NewObject(reg, cls);

            string? changed = null;
            obj.PropertyChanged += (_, e) => changed = e.PropertyName;

            obj["BoundsScale"] = new ScalarValue(3.0); // {Binding [BoundsScale]} 相当

            Assert.Equal("BoundsScale", changed);
            Assert.Equal(3.0, ((ScalarValue)obj["BoundsScale"]!).AsDouble());
        }

        [Fact]
        public void Values_StaysPlainData_NoNotificationOnDirectWrite()
        {
            // 値ツリー直書きは通知しない=観測はオブジェクト側、という層分けの確認。
            (TypeRegistry reg, ZnClass cls) = Schema();
            ZnObject obj = ZnObject.NewObject(reg, cls);

            int count = 0;
            obj.PropertyChanged += (_, _) => count++;
            obj.Values.Fields["BoundsScale"] = new ScalarValue(9.0); // ゲートウェイを迂回

            Assert.Equal(0, count); // 通知は出ない(だから書き込みは Set を通す規律が要る)
        }
    }
}
