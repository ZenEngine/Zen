using System.Collections.Generic;
using Avalonia.Threading;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Core.Serialization;
using ZenEditor.Core.Services;
using ZenEditor.Ipc;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;

namespace ZenEditor.App.Plugins.Contributions
{
    /// <summary>
    /// ビューポートでのコンポーネント編集(ランタイムのコンポーネント編集 visualizer。UE の ComponentVisualizer 相当)の結果を
    /// **型を問わず**エディタへ書き戻す(ランタイム → エディタ。Docs/Design/ComponentEditVisualizer.md)。
    /// 値は ZTFS v2 の完全 document で届くので、エディタ → ランタイムと同じ <see cref="StructValueTaggedCodec"/> で復号する
    /// = 型ごとの受け手は要らない(スプラインもプラグインの独自コンポーネントも同じ経路)。
    /// <para>
    /// 3 相は <see cref="GizmoTransformSyncContribution"/> と同じ:
    /// <b>Begin</b> = 自分の値を控える(適用しない)/ <b>Live</b> = <see cref="EntityDocument.ApplyRemoteChange"/>
    /// (Undo に積まない・dirty にしない・送り返さない)/ <b>Commit</b> = 控えへ戻してから
    /// <see cref="EntityDocument.ApplyLocalChange"/>(Undo 1 件・ランタイムへ echo = upsert なので無害)。
    /// </para>
    /// document に無いフィールド(オブジェクト参照・Transient)は今の値のまま残る。
    /// </summary>
    internal sealed class ComponentFieldsSyncContribution : IModuleContribution
    {
        private readonly ISceneService _scene;
        private readonly RuntimeChannel _runtime;
        private readonly TypeRegistry _registry;

        // 操作前の値(Undo の基準)。Begin から Commit までだけ入っている。
        private readonly Dictionary<ComponentId, StructValue> _origins = new();

        public ComponentFieldsSyncContribution(ISceneService scene, RuntimeChannel runtime, TypeRegistry registry)
        {
            _scene = scene;
            _runtime = runtime;
            _registry = registry;
        }

        public void Contribute() =>
            _runtime.On<ZenEditor.Generated.Cpp.ComponentFieldsChangedMsgReader>(OnFieldsChanged);

        // ソケット読みスレッドから届くので UI スレッドへマーシャリングしてから document を触る(値はここで写してから渡す)。
        private void OnFieldsChanged(ZenEditor.Generated.Cpp.ComponentFieldsChangedMsgReader message)
        {
            var entityId = new EntityId(message.EntityId);
            var componentId = new ComponentId(message.ComponentId);
            var phase = (RuntimeChannel.TransformPhase)message.Phase;
            byte[] fields = message.Fields;
            Dispatcher.UIThread.Post(() => Apply(entityId, componentId, phase, fields));
        }

        private void Apply(EntityId entityId, ComponentId componentId, RuntimeChannel.TransformPhase phase, byte[] fields)
        {
            if (_scene.ActiveDocument is not { } document
                || !document.Index.TryGetComponent(componentId, out LevelIndex.ComponentRef found)
                || found.Owner != entityId)
            {
                return; // レベル未オープン / 未知 id(スクリプト生成等)は無視
            }
            ComponentInstance component = found.Component;

            if (phase == RuntimeChannel.TransformPhase.Begin)
            {
                _origins[componentId] = (StructValue)component.Values.Clone();
                return;
            }

            // 今の値へ重ねる(document に無いフィールド = 参照など は今の値のまま)。
            var next = (StructValue)component.Values.Clone();
            StructValueTaggedCodec.Decode(fields, component.Type, next, _registry);

            if (phase == RuntimeChannel.TransformPhase.Live)
            {
                // 詳細パネルへの反映は DetailPanelRefreshContribution(ISceneService.Edited watch)が行う。
                document.ApplyRemoteChange(new SetComponentValuesChange(entityId, component, next));
                return;
            }

            // Commit: Undo の基準が操作前になるよう、Live で動いた値を一度控えへ戻してから適用する。
            if (_origins.Remove(componentId, out StructValue? origin))
            {
                Restore(component.Values, origin);
            }
            document.ApplyLocalChange(new SetComponentValuesChange(entityId, component, next));
        }

        // Values は get-only(差し替え不可)なので中身を置換する。
        private static void Restore(StructValue target, StructValue source)
        {
            target.Fields.Clear();
            foreach (KeyValuePair<string, PropertyValue> field in source.Fields)
            {
                target.Fields[field.Key] = field.Value.Clone();
            }
        }
    }
}
