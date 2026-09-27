using System;
using System.Collections.Generic;
using Avalonia.Threading;
using ZenEditor.App.Viewport;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Core.Services;
using ZenEditor.Core.Sync;
using ZenEditor.Ipc;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;
using ZenEditor.Terrain;

namespace ZenEditor.App.Plugins.Contributions
{
    /// <summary>
    /// 植生インスタンスブラシ(ProceduralLandscape.md §13.9 = UE Foliage Mode の置く/消す)。ブラシの target = 5 のとき、
    /// ランタイムは地表に生成した個体(置く)/スタンプ(消す)を FoliageBrushMsg で返し、ここが対象の
    /// <c>FoliagePaintedComponent._instanceData</c> へ書く(文書の変更 = Undo 1 段・ランタイムへ再送 = 描画に反映)。
    /// 対象 = 選択中の Entity の FoliagePaintedComponent → 無ければレベル内の最初のもの。無ければ書けない(ブラシ円が赤)。
    /// <para>
    /// 3 相(ギズモ / コンポーネント編集 visualizer と同じ): <b>Begin</b> = 最初のスタンプで対象の値を控える /
    /// <b>Live</b> = 毎フレーム作業列へ足す・消し、<see cref="EntityDocument.ApplyRemoteChange"/>(Undo なし・dirty なし)+
    /// <see cref="SceneSyncService.ResyncEntityComponents"/> でランタイムへ再送(ドラッグ中に見える)/ <b>Commit</b> = 離したら
    /// 控えへ戻してから <see cref="EntityDocument.ApplyLocalChange"/>(1 ストローク = 1 Undo・echo は upsert で無害)。
    /// </para>
    /// </summary>
    internal sealed class FoliageBrushContribution : IModuleContribution
    {
        public const byte Target = 5;
        private const string ComponentTypeName = "FoliagePaintedComponent";

        private readonly RuntimeChannel _channel;
        private readonly ViewportService _viewport;
        private readonly ISceneService _scene;
        private readonly ISelectionService _selection;
        private readonly ILogService _log;
        private readonly SceneSyncService? _sync;

        private sealed class Stroke
        {
            public uint StrokeId;
            public bool Erase;
            public float Radius;
            public EntityId Entity;
            public ComponentInstance Component = null!;
            public string Name = string.Empty;
            public StructValue Origin = null!;      // 操作前の値(Undo の基準。Commit で一度戻す)
            public readonly List<float> Working = new(); // 作業列(origin の _instanceData + このストロークの結果)
            public int Changed;
        }

        private Stroke? _stroke;

        public FoliageBrushContribution(RuntimeChannel channel, ViewportService viewport, ISceneService scene, ISelectionService selection, ILogService log,
            SceneSyncService? sync = null)
        {
            _channel = channel;
            _viewport = viewport;
            _scene = scene;
            _selection = selection;
            _log = log;
            _sync = sync;
        }

        public void Contribute()
        {
            _channel.On<ZenEditor.Generated.Cpp.FoliageBrushMsgReader>(msg =>
            {
                uint strokeId = msg.StrokeId;
                uint phase = msg.Phase;
                bool erase = msg.Erase != 0;
                float radius = msg.Radius;
                byte[] raw = msg.Data;
                var floats = new float[raw.Length / 4];
                Buffer.BlockCopy(raw, 0, floats, 0, floats.Length * 4);
                Dispatcher.UIThread.Post(() => Receive(strokeId, phase, erase, radius, floats));
            });
            _viewport.TerrainBrushChanged += () => Dispatcher.UIThread.Post(RefreshTarget);
            _scene.Edited += _ => Dispatcher.UIThread.Post(RefreshTarget);
            _scene.ActiveSceneChanged += () => Dispatcher.UIThread.Post(RefreshTarget);
            _selection.Changed += _ => Dispatcher.UIThread.Post(RefreshTarget);
        }

        /// <summary>対象の FoliagePaintedComponent(選択中 → 最初)。</summary>
        internal (EntityId Entity, ComponentInstance Component, string Name)? FindTarget()
        {
            if (_scene.ActiveDocument is not { } document)
            {
                return null;
            }
            foreach (object payload in _selection.Selection)
            {
                if (payload is Entity selected && Find(selected) is { } found)
                {
                    return (selected.Id, found, selected.Name);
                }
            }
            foreach (Entity entity in document.Index.Entities)
            {
                if (Find(entity) is { } found)
                {
                    return (entity.Id, found, entity.Name);
                }
            }
            return null;

            static ComponentInstance? Find(Entity entity)
            {
                foreach (ComponentInstance component in entity.Components)
                {
                    if (string.Equals(component.Type.Name, ComponentTypeName, StringComparison.Ordinal))
                    {
                        return component;
                    }
                }
                return null;
            }
        }

        /// <summary>ブラシが植生を指しているとき、書けるか(対象の有無)と対象名を表示へ写す。</summary>
        internal void RefreshTarget()
        {
            ViewportService.TerrainBrushState brush = _viewport.TerrainBrush;
            if (brush.Target != Target)
            {
                return;
            }
            var target = FindTarget();
            bool canWrite = target != null;
            if (brush.CanWrite != canWrite)
            {
                _viewport.SetTerrainBrush(brush with { CanWrite = canWrite });
            }
            string text = target != null
                ? $"植生: {target.Value.Name}(Shift で消す)"
                : "植生: 対象がありません(Foliage Painted コンポーネントを持つ Entity を作って選択)";
            _viewport.SetTerrainBrushTarget(new ViewportService.TerrainBrushTargetInfo(text, canWrite, false));
        }

        private void Receive(uint strokeId, uint phase, bool erase, float radius, float[] data)
        {
            if (_stroke == null || _stroke.StrokeId != strokeId)
            {
                if (_stroke != null)
                {
                    Commit(_stroke); // 終了通知を取りこぼした前のストロークを確定してから
                    _stroke = null;
                }
                if (phase != 0)
                {
                    return; // 知らないストロークの終了
                }
                _stroke = Begin(strokeId, erase, radius);
                if (_stroke == null)
                {
                    return;
                }
            }
            if (phase == 0)
            {
                Live(_stroke, data);
                return;
            }
            Commit(_stroke);
            _stroke = null;
        }

        /// <summary>Begin: 対象を決めて操作前の値を控え、作業列を用意する。対象が無ければ null(ストロークは捨てる)。</summary>
        private Stroke? Begin(uint strokeId, bool erase, float radius)
        {
            if (_scene.ActiveDocument == null || FindTarget() is not { } target)
            {
                _log.Log(LogLevel.Warning, "植生ブラシ: 対象の Foliage Painted コンポーネントが無いので書き戻しません", "FoliageBrush");
                return null;
            }
            var stroke = new Stroke
            {
                StrokeId = strokeId, Erase = erase, Radius = radius, Entity = target.Entity, Component = target.Component, Name = target.Name,
                Origin = (StructValue)target.Component.Values.Clone(),
            };
            if (stroke.Origin.Field("_instanceData") is ArrayValue existing)
            {
                foreach (PropertyValue item in existing.Items)
                {
                    stroke.Working.Add(item is ScalarValue s && s.Boxed != null ? (float)s.AsDouble() : 0.0f);
                }
            }
            return stroke;
        }

        /// <summary>Live: 今フレームぶんを作業列へ反映し、Undo に積まずにランタイムへ再送する(ドラッグ中に見える)。</summary>
        private void Live(Stroke stroke, float[] data)
        {
            int changed;
            if (stroke.Erase)
            {
                var stamps = new List<(float X, float Z)>(data.Length / 2);
                for (int i = 0; i + 1 < data.Length; i += 2)
                {
                    stamps.Add((data[i], data[i + 1]));
                }
                changed = FoliageInstanceEdit.Erase(stroke.Working, stamps, stroke.Radius);
            }
            else
            {
                changed = FoliageInstanceEdit.Append(stroke.Working, data);
            }
            if (changed == 0 || _scene.ActiveDocument is not { } document)
            {
                return;
            }
            stroke.Changed += changed;
            document.ApplyRemoteChange(new SetComponentValuesChange(stroke.Entity, stroke.Component, BuildValues(stroke)));
            try
            {
                _sync?.ResyncEntityComponents(stroke.Entity);
            }
            catch (Exception e)
            {
                _log.Log(LogLevel.Warning, $"植生ブラシ: ライブ反映の再送に失敗しました: {e.Message}", "FoliageBrush");
            }
        }

        /// <summary>Commit: 控えへ戻してから 1 回の局所変更として適用する(Undo 1 段 + ランタイムへ確定値を再送)。</summary>
        private void Commit(Stroke stroke)
        {
            if (_scene.ActiveDocument is not { } document)
            {
                return;
            }
            if (stroke.Changed == 0)
            {
                return;
            }
            StructValue next = BuildValues(stroke);
            Restore(stroke.Component.Values, stroke.Origin);
            document.ApplyLocalChange(new SetComponentValuesChange(stroke.Entity, stroke.Component, next));
            int total = stroke.Working.Count / FoliageInstanceEdit.Stride;
            _log.Log(LogLevel.Info, stroke.Erase
                ? $"植生ブラシ: {stroke.Name} から {stroke.Changed} 本を消しました(計 {total})"
                : $"植生ブラシ: {stroke.Name} へ {stroke.Changed} 本を置きました(計 {total})", "FoliageBrush");
        }

        private static StructValue BuildValues(Stroke stroke)
        {
            var next = (StructValue)stroke.Origin.Clone();
            var array = new ArrayValue();
            foreach (float f in stroke.Working)
            {
                array.Items.Add(new ScalarValue(f));
            }
            next.Fields["_instanceData"] = array;
            return next;
        }

        // Values は get-only(差し替え不可)なので中身を置換する(ComponentFieldsSyncContribution と同じ)。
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
