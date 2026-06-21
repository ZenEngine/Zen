using System;
using Xunit;
using ZenEditor.Ipc;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Mock;
using Proto = ZenEditor.Ipc.Protocol;

namespace ZenEditor.Tests
{
    /// <summary>
    /// gRPC ブリッジ周り。値コーデックの往復と、受信ハンドラ(EditorNotifications.PropertyChanged)→
    /// GrpcRuntimeBridge.Received の経路を、ソケットを立てずに検証する。
    /// </summary>
    public class RuntimeBridgeTests
    {
        [Theory]
        [InlineData(true)]
        [InlineData(false)]
        public void Codec_Bool_RoundTrips(bool b)
        {
            Proto.PropertyValue proto = PropertyValueCodec.Encode(new ScalarValue(b));
            Assert.Equal(b, ((ScalarValue)PropertyValueCodec.Decode(proto)!).AsBool());
        }

        [Fact]
        public void Codec_Scalars_RoundTrip()
        {
            Assert.Equal(42L, ((ScalarValue)PropertyValueCodec.Decode(PropertyValueCodec.Encode(new ScalarValue(42L)))!).AsInt());
            Assert.Equal(3.5, ((ScalarValue)PropertyValueCodec.Decode(PropertyValueCodec.Encode(new ScalarValue(3.5)))!).AsDouble());
            Assert.Equal("hi", ((ScalarValue)PropertyValueCodec.Decode(PropertyValueCodec.Encode(new ScalarValue("hi")))!).AsString());
            Assert.Equal(2L, ((EnumValue)PropertyValueCodec.Decode(PropertyValueCodec.Encode(new EnumValue(2)))!).Underlying);
        }

        [Fact]
        public void Codec_Struct_RoundTripsViaJson()
        {
            TypeRegistry reg = MockSchemaProvider.Build();
            var sv = new StructValue();
            sv.Fields["X"] = new ScalarValue(1.0);
            sv.Fields["Y"] = new ScalarValue(2.0);
            sv.Fields["Z"] = new ScalarValue(3.0);

            Proto.PropertyValue proto = PropertyValueCodec.Encode(sv);
            Assert.Equal(Proto.PropertyValue.KindOneofCase.Json, proto.KindCase);

            var back = (StructValue)PropertyValueCodec.Decode(proto, ZnTypeRef.Struct("Vector3"), reg)!;
            Assert.Equal(2.0, ((ScalarValue)back.Field("Y")!).AsDouble());
        }

        [Fact]
        public void Codec_Array_RoundTripsViaJson()
        {
            TypeRegistry reg = MockSchemaProvider.Build();
            var av = new ArrayValue();
            av.Items.Add(new ScalarValue(10L));
            av.Items.Add(new ScalarValue(20L));

            Proto.PropertyValue proto = PropertyValueCodec.Encode(av);
            var back = (ArrayValue)PropertyValueCodec.Decode(proto, ZnTypeRef.Array(ZnTypeRef.Int), reg)!;

            Assert.Equal(2, back.Items.Count);
            Assert.Equal(20L, ((ScalarValue)back.Items[1]).AsInt());
        }

        [Fact]
        public void Bridge_ReceivePath_DecodesAndRaises()
        {
            var ipc = new RuntimeIpc();
            using var bridge = new GrpcRuntimeBridge(ipc);

            (long Handle, string Prop, double Value)? got = null;
            bridge.Received += (h, p, v) => got = (h, p, ((ScalarValue)v).AsDouble());

            // ランタイム→エディタの受信ハンドラを直接叩く(ソケット不要)。
            ipc.Notifications.PropertyChanged(
                new Proto.PropertyChangedRequest
                {
                    InstanceId = -5, // ランタイム生成=負
                    Property = "BoundsScale",
                    Value = new Proto.PropertyValue { DoubleValue = 7.25 },
                },
                context: null!);

            Assert.Equal((-5L, "BoundsScale", 7.25), got);
        }

        [Fact]
        public void Bridge_Send_IsBestEffort_WhenNoRuntime()
        {
            var ipc = new RuntimeIpc { RuntimeAddress = "http://127.0.0.1:1" };
            using var bridge = new GrpcRuntimeBridge(ipc);

            // ランタイム未接続でも例外を投げない(投げっぱなし・握りつぶし)。
            Exception? ex = Record.Exception(() => bridge.Send(1, "BoundsScale", new ScalarValue(1.0)));
            Assert.Null(ex);
        }

        [Fact]
        public void Bridge_InstanceCreated_DecodesValues_AndRaises()
        {
            TypeRegistry reg = MockSchemaProvider.Build();
            var ipc = new RuntimeIpc();
            using var bridge = new GrpcRuntimeBridge(ipc, reg);

            (long Handle, string Type, double Bounds)? got = null;
            bridge.InstanceCreated += (h, t, v) => got = (h, t, ((ScalarValue)v.Field("BoundsScale")!).AsDouble());

            var req = new Proto.InstanceCreatedRequest { InstanceId = -3, TypeName = "StaticMeshComponent" };
            req.Values["BoundsScale"] = new Proto.PropertyValue { DoubleValue = 2.5 };

            ipc.Notifications.InstanceCreated(req, context: null!);

            Assert.Equal((-3L, "StaticMeshComponent", 2.5), got);
        }
    }
}
