using System.Collections.Generic;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// シーン編集の差分コマンド。<see cref="LevelDocument.ApplyLocalChange"/> が適用・Undo 記録・Runtime 送出に使う。
    /// <see cref="Apply"/> 後に逆変換できるよう、必要な旧状態は初回適用時に自身へ捕捉する(ChangeLog=Undo を兼ねる)。
    /// </summary>
    /// <summary>変更の種別(購読側=Outliner 等が該当ノードだけ更新するために使う)。</summary>
    public enum SceneChangeKind
    {
        /// <summary>エンティティ新規作成(構造変更)。</summary>
        Created,
        /// <summary>エンティティ削除(構造変更)。</summary>
        Deleted,
        /// <summary>エンティティ改名(表示のみ更新でよい)。</summary>
        Renamed,
        /// <summary>エンティティ親子付け替え(構造変更)。</summary>
        Reparented,
        /// <summary>コンポーネントの追加/付け替え(エンティティ内。Outliner には影響しない)。</summary>
        ComponentChanged,
    }

    public interface ISceneChange
    {
        /// <summary>Undo 履歴に出すラベル。</summary>
        string Label { get; }

        /// <summary>変更種別(購読側の差分更新用)。</summary>
        SceneChangeKind Kind { get; }

        /// <summary>主たる対象エンティティ(購読側がノードを特定する)。</summary>
        EntityId Entity { get; }

        /// <summary>変更を適用する(redo もこれ)。初回適用で逆変換用の旧状態を捕捉する。</summary>
        void Apply(LevelDocument doc);

        /// <summary>直前の <see cref="Apply"/> を打ち消す(undo)。</summary>
        void Invert(LevelDocument doc);
    }

    /// <summary>1 回の編集で適用された変更の束(<see cref="LevelDocument.Changed"/> のペイロード)。</summary>
    public sealed record SceneChangeBatch(IReadOnlyList<ISceneChange> Changes);
}
