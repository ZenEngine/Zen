using System;
using System.Linq;
using Xunit;
using ZenEditor.Controls.Curves;
using ZenEditor.CurveEditor.Embedded;
using ZenEditor.DetailPanel;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Mock;
using ZenEditor.UndoRedo;

namespace ZenEditor.Tests
{
    /// <summary>
    /// 埋め込みカーブ(C++ RuntimeFloatCurve 等)の詳細パネル値 ⇔ 編集モデルの変換と、編集窓のセッション
    /// (開いてから閉じるまで = Undo 1 件、キャンセル = 元の値)。
    /// </summary>
    public class RuntimeCurveValueTests
    {
        private static StructValue Key(long tick, double value, long interp = 2, long weightMode = 0, double outWeight = 0, long tangentMode = 3)
        {
            var k = new StructValue();
            k.Fields["tick"] = new ScalarValue(tick);
            k.Fields["value"] = new ScalarValue(value);
            k.Fields["tanIn"] = new ScalarValue(0.5);
            k.Fields["tanOut"] = new ScalarValue(0.5);
            k.Fields["interp"] = new ScalarValue(interp);
            k.Fields["weightMode"] = new ScalarValue(weightMode);
            k.Fields["tanInWeight"] = new ScalarValue(0.0);
            k.Fields["tanOutWeight"] = new ScalarValue(outWeight);
            k.Fields["tangentMode"] = new ScalarValue(tangentMode);
            return k;
        }

        private static StructValue Channel(long pre, long post, params StructValue[] keys)
        {
            var c = new StructValue();
            c.Fields["preExtrapolation"] = new ScalarValue(pre);
            c.Fields["postExtrapolation"] = new ScalarValue(post);
            var array = new ArrayValue();
            array.Items.AddRange(keys);
            c.Fields["keys"] = array;
            return c;
        }

        private static StructValue FloatCurveValue(string asset = "")
        {
            var v = new StructValue();
            v.Fields["asset"] = new ScalarValue(asset);
            v.Fields["rateNumerator"] = new ScalarValue(60L);
            v.Fields["rateDenominator"] = new ScalarValue(1L);
            // 並びが壊れた(tick 降順の)キー: 読み込みで昇順に直り、書き戻しは昇順になる。
            v.Fields["channel"] = Channel(2, 4, Key(30, 1.0, weightMode: 2, outWeight: 0.25), Key(0, 0.0));
            return v;
        }

        [Fact]
        public void Kinds_FromStructId()
        {
            Assert.True(RuntimeCurveValue.TryGetKind("RuntimeFloatCurve", out RuntimeCurveKind f));
            Assert.Equal(RuntimeCurveKind.Float, f);
            Assert.True(RuntimeCurveValue.TryGetKind("RuntimeVectorCurve", out RuntimeCurveKind v));
            Assert.Equal(new[] { "x", "y", "z" }, RuntimeCurveValue.ChannelFields(v));
            Assert.True(RuntimeCurveValue.TryGetKind("RuntimeLinearColorCurve", out RuntimeCurveKind c));
            Assert.Equal(new[] { "R", "G", "B", "A" }, RuntimeCurveValue.ChannelNames(c));
            Assert.False(RuntimeCurveValue.TryGetKind("Vector3f", out _));
        }

        [Fact]
        public void Read_SortsKeys_AndKeepsWeightsModesAndExtrapolation()
        {
            FloatCurve[] channels = RuntimeCurveValue.ReadChannels(FloatCurveValue(), RuntimeCurveKind.Float);
            FloatCurve curve = Assert.Single(channels);
            Assert.True(curve.SupportsWeightedTangents);
            Assert.Equal(60u, curve.Rate.Numerator);
            Assert.Equal(new long[] { 0, 30 }, curve.Keys.Select(k => k.Tick));
            CurveKey weighted = curve.Keys[1];
            Assert.Equal(TangentWeight.Out, weighted.Weights);
            Assert.Equal(0.25f, weighted.OutWeight);
            Assert.Equal(TangentMode.User, weighted.TangentMode);
            Assert.Equal(CurveExtrapolation.Cycle, curve.PreExtrapolation);
            Assert.Equal(CurveExtrapolation.Oscillate, curve.PostExtrapolation);
        }

        [Fact]
        public void Write_ReplacesOnlyChannels_AndRoundTrips()
        {
            StructValue original = FloatCurveValue("00000000-0000-0000-0000-000000000000");
            FloatCurve[] channels = RuntimeCurveValue.ReadChannels(original, RuntimeCurveKind.Float);
            channels[0].AddKey(60, 5);
            StructValue written = RuntimeCurveValue.Write(original, RuntimeCurveKind.Float, channels);

            Assert.Equal(60L, ((ScalarValue)written.Fields["rateNumerator"]).AsInt()); // 他のフィールドは保つ
            Assert.Equal(((ScalarValue)original.Fields["asset"]).AsString(), ((ScalarValue)written.Fields["asset"]).AsString());
            var keys = (ArrayValue)((StructValue)written.Fields["channel"]).Fields["keys"];
            Assert.Equal(new long[] { 0, 30, 60 }, keys.Items.Cast<StructValue>().Select(k => ((ScalarValue)k.Fields["tick"]).AsInt()));

            FloatCurve again = RuntimeCurveValue.ReadChannels(written, RuntimeCurveKind.Float)[0];
            Assert.Equal(channels[0].Keys.Select(k => (k.Tick, k.Value, k.Weights, k.OutWeight)),
                again.Keys.Select(k => (k.Tick, k.Value, k.Weights, k.OutWeight)));
            // 元の値は触らない(Clone して差し替える)。
            Assert.Equal(2, ((ArrayValue)((StructValue)original.Fields["channel"]).Fields["keys"]).Items.Count);
        }

        [Fact]
        public void HasAsset_OnlyForValidIds()
        {
            Assert.False(RuntimeCurveValue.HasAsset(FloatCurveValue()));
            Assert.True(RuntimeCurveValue.HasAsset(FloatCurveValue(new AssetId(1, 2).ToString())));
        }

        private static (PropertyHandle Handle, StructValue Owner, UndoRedoHistory History) MakeHandle()
        {
            var owner = new StructValue();
            owner.Fields["Curve"] = FloatCurveValue();
            var history = new UndoRedoHistory();
            var registry = new TypeRegistry("test", Array.Empty<ZnType>());
            var desc = new Property { Name = "Curve", Type = ZnTypeRef.Struct("RuntimeFloatCurve") };
            var slot = new PropertyValueSlot(() => owner.Field("Curve"), v => owner.Fields["Curve"] = v);
            return (new PropertyHandle(registry, desc, new IValueSlot[] { slot }, history), owner, history);
        }

        private static long[] Ticks(StructValue owner) =>
            ((ArrayValue)((StructValue)((StructValue)owner.Fields["Curve"]).Fields["channel"]).Fields["keys"]).Items
                .Cast<StructValue>().Select(k => ((ScalarValue)k.Fields["tick"]).AsInt()).ToArray();

        [Fact]
        public void EditSession_LiveWritesBack_AndCommitsOneUndo()
        {
            (PropertyHandle handle, StructValue owner, UndoRedoHistory history) = MakeHandle();
            RuntimeCurveEditorWindow session = RuntimeCurveEditorWindow.CreateSession(handle, RuntimeCurveKind.Float);
            session.Channels[0].AddKey(90, 2);
            Assert.Equal(new long[] { 0, 30, 90 }, Ticks(owner)); // 変更のたびに書き戻す(ライブ同期)
            session.Channels[0].PostExtrapolation = CurveExtrapolation.Linear;
            session.End(cancelled: false);

            Assert.Single(history.History);
            history.Undo();
            Assert.Equal(new long[] { 30, 0 }, Ticks(owner)); // 開く前の値(並びも元のまま)
        }

        [Fact]
        public void EditSession_Cancel_RestoresOriginal()
        {
            (PropertyHandle handle, StructValue owner, UndoRedoHistory history) = MakeHandle();
            RuntimeCurveEditorWindow session = RuntimeCurveEditorWindow.CreateSession(handle, RuntimeCurveKind.Float);
            session.Channels[0].AddKey(90, 2);
            session.End(cancelled: true);
            Assert.Equal(new long[] { 30, 0 }, Ticks(owner));
            Assert.Empty(history.History);
        }
    }
}
