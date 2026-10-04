using System.Collections.Generic;
using System.Linq;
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
    /// ビューポートのギズモで動かした transform を**エディタへ書き戻す**(ランタイム → エディタ)。
    /// エディタ → ランタイムの向きは <c>SceneSyncService</c>(文書の変更通知でランタイムへ送る)。
    ///
    /// <para>
    /// ランタイムは 3 フェーズを送る:
    /// <list type="bullet">
    /// <item><b>Begin</b>: ドラッグ**開始前**のローカル TRS。適用せず**スナップショットとして持つだけ**</item>
    /// <item><b>Live</b>: ドラッグ中(30Hz に間引き済み)。<see cref="EntityDocument.ApplyRemoteChange"/> で
    /// 適用する = Undo に積まない・dirty にしない・ランタイムへ送り返さない(FromRemote)</item>
    /// <item><b>Commit</b>: 確定値。**一度スナップショットへ戻してから** <see cref="EntityDocument.ApplyLocalChange"/>
    /// で適用する = Undo に 1 件・dirty・ランタイムへ echo(upsert なので無害)</item>
    /// </list>
    /// </para>
    ///
    /// <para>
    /// <b>スナップショットへ戻す理由</b>: <see cref="SetComponentValuesChange"/> は初回 Apply で旧値を捕捉する。
    /// Live で既に値が動いているため、そのまま Commit すると Undo が「最後の Live 値」までしか戻らない。
    /// </para>
    ///
    /// <para>
    /// <b>複数選択</b>: ランタイムは対象エンティティごとに Begin/Live/Commit を送る(1 ドラッグ = N 本)。
    /// Commit は一旦バッファし、UI スレッドの後段(Background 優先度)でまとめて
    /// <see cref="EntityDocument.ApplyLocalChanges"/> に流す = **1 ドラッグ 1 Undo エントリ**。
    /// </para>
    /// </summary>
    internal sealed class GizmoTransformSyncContribution : IModuleContribution
    {
        private const string TransformTypeName = "TransformComponent";

        private readonly ISceneService _scene;
        private readonly RuntimeChannel _runtime;

        // エンティティごとのドラッグ開始時点の値(Undo の基準)。ドラッグ中だけ入っている。
        private readonly Dictionary<EntityId, StructValue> _dragOrigins = new();
        // 同一ドラッグの Commit 群(runtime は同フレームでまとめて送る)。Background 優先度の flush で 1 バッチ化。
        private readonly List<(EntityId Id, ComponentInstance Transform, StructValue Next)> _pendingCommits = new();

        public GizmoTransformSyncContribution(ISceneService scene, RuntimeChannel runtime)
        {
            _scene = scene;
            _runtime = runtime;
        }

        public void Contribute() =>
            _runtime.On<ZenEditor.Generated.Cpp.TransformChangedMsgReader>(OnTransformChanged);

        // ソケット読みスレッドから届くので UI スレッドへマーシャリングしてから document を触る。
        private void OnTransformChanged(ZenEditor.Generated.Cpp.TransformChangedMsgReader message) =>
            Dispatcher.UIThread.Post(() => Apply(message));

        private void Apply(ZenEditor.Generated.Cpp.TransformChangedMsgReader message)
        {
            if (_scene.ActiveDocument is not { } document
                || !document.Index.TryGetEntity(new EntityId(message.EntityId), out Entity entity)
                || entity.Components.FirstOrDefault(c => c.Type.Name == TransformTypeName) is not { } transform)
            {
                return; // レベル未オープン / 未知 id(スクリプト生成等)/ transform 無しは無視
            }

            if ((RuntimeChannel.TransformPhase)message.Phase == RuntimeChannel.TransformPhase.Begin)
            {
                // ドラッグ前の値を控える(適用はしない)。複数選択はエンティティごとに Begin が届く。
                _dragOrigins[entity.Id] = (StructValue)transform.Values.Clone();
                return;
            }

            StructValue next = BuildValues(transform, message);

            if ((RuntimeChannel.TransformPhase)message.Phase == RuntimeChannel.TransformPhase.Live)
            {
                // ライブ反映: Undo にも dirty にも乗せず、ランタイムへも送り返さない。
                // 詳細パネルへの反映は DetailPanelRefreshContribution(ISceneService.Edited watch)が行う。
                document.ApplyRemoteChange(new SetComponentValuesChange(entity.Id, transform, next));
                return;
            }

            // Commit: 同一ドラッグの Commit 群(同フレームでまとめて届く)を貯め、後段で 1 バッチ適用する。
            // 個別に ApplyLocalChange すると複数選択ドラッグが N 回の Undo になってしまう。
            _pendingCommits.Add((entity.Id, transform, next));
            if (_pendingCommits.Count == 1)
            {
                // 既にキュー済みの Commit 適用(Normal 優先度の Post)より後に走る優先度で flush を予約する。
                Dispatcher.UIThread.Post(FlushCommits, DispatcherPriority.Background);
            }
        }

        // 貯めた Commit 群を 1 Undo エントリとして適用する。Undo の基準がドラッグ開始前になるよう、
        // 各コンポーネントを一度スナップショット(Begin 時の値)へ戻してから適用する。
        private void FlushCommits()
        {
            if (_pendingCommits.Count == 0)
            {
                return;
            }
            if (_scene.ActiveDocument is not { } document)
            {
                _pendingCommits.Clear();
                _dragOrigins.Clear();
                return;
            }

            var changes = new List<ISceneChange>(_pendingCommits.Count);
            foreach ((EntityId id, ComponentInstance transform, StructValue next) in _pendingCommits)
            {
                if (!document.Index.TryGetEntity(id, out _))
                {
                    continue; // flush までに消えた対象(ドキュメント切替等)は落とす
                }
                if (_dragOrigins.TryGetValue(id, out StructValue? origin))
                {
                    Restore(transform.Values, origin);
                }
                changes.Add(new SetComponentValuesChange(id, transform, next));
            }
            _pendingCommits.Clear();
            _dragOrigins.Clear();

            if (changes.Count == 1)
            {
                document.ApplyLocalChange(changes[0]);
            }
            else if (changes.Count > 1)
            {
                document.ApplyLocalChanges(changes, "Transform Entities");
            }
        }

        /// <summary>受信したローカル TRS を StructValue へ写す(キーは C++ の ZNPROPERTY 名)。</summary>
        private static StructValue BuildValues(
            ComponentInstance transform, ZenEditor.Generated.Cpp.TransformChangedMsgReader message)
        {
            var values = (StructValue)transform.Values.Clone();
            values.Fields["_translation"] = Vector3(message.Translation.X, message.Translation.Y, message.Translation.Z);
            values.Fields["_rotation"] = Quaternion(message.Qx, message.Qy, message.Qz, message.Qw);
            values.Fields["_scale"] = Vector3(message.Scale.X, message.Scale.Y, message.Scale.Z);
            return values;
        }

        private static StructValue Vector3(float x, float y, float z)
        {
            var value = new StructValue();
            value.Fields["_x"] = new ScalarValue(x);
            value.Fields["_y"] = new ScalarValue(y);
            value.Fields["_z"] = new ScalarValue(z);
            return value;
        }

        private static StructValue Quaternion(float x, float y, float z, float w)
        {
            var value = new StructValue();
            value.Fields["_x"] = new ScalarValue(x);
            value.Fields["_y"] = new ScalarValue(y);
            value.Fields["_z"] = new ScalarValue(z);
            value.Fields["_w"] = new ScalarValue(w);
            return value;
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
