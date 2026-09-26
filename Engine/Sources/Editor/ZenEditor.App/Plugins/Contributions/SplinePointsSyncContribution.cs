using Avalonia.Threading;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Core.Services;
using ZenEditor.Ipc;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;

namespace ZenEditor.App.Plugins.Contributions
{
    /// <summary>
    /// ビューポートのハンドルで動かしたスプラインの点列を**エディタへ書き戻す**(ランタイム → エディタ)。
    /// <see cref="GizmoTransformSyncContribution"/> と同じ 3 相の契約(Docs/Design/Spline.md §5):
    /// <list type="bullet">
    /// <item><b>Begin</b>: 操作**前**の値をスナップショットとして控える(適用しない)</item>
    /// <item><b>Live</b>: 操作中(間引き済み)。<see cref="EntityDocument.ApplyRemoteChange"/> = Undo に積まない・dirty にしない・送り返さない</item>
    /// <item><b>Commit</b>: 一度スナップショットへ戻してから <see cref="EntityDocument.ApplyLocalChange"/> = Undo 1 件</item>
    /// </list>
    /// 個体はコンポーネント id で引く(同じ Entity に Spline が複数あっても取り違えない)。
    /// 書き換えるのは <c>_points</c> だけで、<c>_closedLoop</c> などほかのフィールドは今の値のまま。
    /// </summary>
    internal sealed class SplinePointsSyncContribution : IModuleContribution
    {
        private const string PointsField = "_points";

        private readonly ISceneService _scene;
        private readonly RuntimeChannel _runtime;

        // 操作前の値(Undo の基準)。Begin から Commit までだけ入っている。
        private StructValue? _origin;
        private ComponentId _originComponent;

        public SplinePointsSyncContribution(ISceneService scene, RuntimeChannel runtime)
        {
            _scene = scene;
            _runtime = runtime;
        }

        public void Contribute() =>
            _runtime.On<ZenEditor.Generated.Cpp.SplinePointsChangedMsgReader>(OnPointsChanged);

        // ソケット読みスレッドから届くので UI スレッドへマーシャリングしてから document を触る。
        // Reader は受信バッファを指すので、スレッドを越える前に値へ写す。
        private void OnPointsChanged(ZenEditor.Generated.Cpp.SplinePointsChangedMsgReader message)
        {
            var entityId = new EntityId(message.EntityId);
            var componentId = new ComponentId(message.ComponentId);
            var phase = (RuntimeChannel.TransformPhase)message.Phase;
            ArrayValue points = BuildPoints(message);
            Dispatcher.UIThread.Post(() => Apply(entityId, componentId, phase, points));
        }

        private void Apply(EntityId entityId, ComponentId componentId, RuntimeChannel.TransformPhase phase, ArrayValue points)
        {
            if (_scene.ActiveDocument is not { } document
                || !document.Index.TryGetComponent(componentId, out LevelIndex.ComponentRef found)
                || found.Owner != entityId)
            {
                return; // レベル未オープン / 未知 id(スクリプト生成等)は無視
            }
            ComponentInstance spline = found.Component;

            if (phase == RuntimeChannel.TransformPhase.Begin)
            {
                _origin = (StructValue)spline.Values.Clone();
                _originComponent = componentId;
                return;
            }

            var next = (StructValue)spline.Values.Clone();
            next.Fields[PointsField] = points;

            if (phase == RuntimeChannel.TransformPhase.Live)
            {
                // 詳細パネルへの反映は DetailPanelRefreshContribution(ISceneService.Edited watch)が行う。
                document.ApplyRemoteChange(new SetComponentValuesChange(entityId, spline, next));
                return;
            }

            // Commit: Undo の基準が操作前になるよう、Live で動いた値を一度スナップショットへ戻してから適用する。
            if (_origin != null && _originComponent == componentId)
            {
                Restore(spline.Values, _origin);
            }
            _origin = null;
            document.ApplyLocalChange(new SetComponentValuesChange(entityId, spline, next));
        }

        /// <summary>受信した点列を <c>TArray&lt;SplinePoint&gt;</c> の値へ写す(キーは C++ の ZNPROPERTY 名)。</summary>
        private static ArrayValue BuildPoints(ZenEditor.Generated.Cpp.SplinePointsChangedMsgReader message)
        {
            var array = new ArrayValue();
            foreach (ZenEditor.Generated.Cpp.SplinePointWireItem point in message.Points)
            {
                var value = new StructValue();
                value.Fields["position"] = Vector3(point.PositionX, point.PositionY, point.PositionZ);
                value.Fields["arriveTangent"] = Vector3(point.ArriveX, point.ArriveY, point.ArriveZ);
                value.Fields["leaveTangent"] = Vector3(point.LeaveX, point.LeaveY, point.LeaveZ);
                value.Fields["type"] = new EnumValue(point.Type);
                array.Items.Add(value);
            }
            return array;
        }

        private static StructValue Vector3(float x, float y, float z)
        {
            var value = new StructValue();
            value.Fields["_x"] = new ScalarValue(x);
            value.Fields["_y"] = new ScalarValue(y);
            value.Fields["_z"] = new ScalarValue(z);
            return value;
        }

        // Values は get-only(差し替え不可)なので中身を置換する。
        private static void Restore(StructValue target, StructValue source)
        {
            target.Fields.Clear();
            foreach (System.Collections.Generic.KeyValuePair<string, PropertyValue> field in source.Fields)
            {
                target.Fields[field.Key] = field.Value.Clone();
            }
        }
    }
}
