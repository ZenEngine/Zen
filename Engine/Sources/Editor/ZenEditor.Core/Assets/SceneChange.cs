using System.Collections.Generic;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// シーン編集の差分コマンド。<see cref="EntityDocument.ApplyLocalChange"/> が適用・Undo 記録・Runtime 送出に使う。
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
        /// <summary>永続の可視フラグ(<see cref="Entity.Visible"/>)の変更(表示だけ更新でよい。構造は不変)。</summary>
        VisibilityChanged,
        /// <summary>
        /// アウトライナーのフォルダ(<see cref="Entity.FolderPath"/> / <see cref="EntityAsset.Folders"/>)の変更。
        /// エディタ専用の整理なのでランタイムへは送らない。対象がフォルダ自体のときは <see cref="ISceneChange.Entity"/> = None。
        /// </summary>
        FolderChanged,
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
        void Apply(EntityDocument doc);

        /// <summary>直前の <see cref="Apply"/> を打ち消す(undo)。</summary>
        void Invert(EntityDocument doc);
    }

    /// <summary>
    /// 1 回の編集で適用された変更の束(<see cref="EntityDocument.Changed"/> のペイロード)。
    /// <para><paramref name="Inverted"/>: Undo による逆適用か。SceneSync はこれを見て送信方向を反転する
    /// (例: RemoveComponent の Undo=復活 → Detach ではなく Attach を送る)。型だけで方向を決めると Undo で
    /// 「削除の再送」になりランタイムが復元されない。</para>
    /// <para><paramref name="FromRemote"/>: この変更が **remote(ランタイム)適用由来**か。SceneSync の
    /// ループ防止の主役。<c>true</c>(remote 起点)は送り返さない。<c>false</c>(ローカル=エディタ起点)は転送する。
    /// これにより「remote 適用中に起きた**ローカル発の副作用**」は正しく転送される(グローバル flag だと握り潰される)。</para>
    /// </summary>
    /// <para><paramref name="FromDerived"/>: **派生ツリーの再構築由来**か(テンプレート更新の伝播)。
    /// Undo にも dirty にも乗らないが、Outliner とランタイムへは通常どおり流す。購読側は原則区別不要
    /// (「ユーザー編集ではない」ことを知りたい向き — 例えば toast を出さない — のためのフラグ)。</para>
    public sealed record SceneChangeBatch(
        IReadOnlyList<ISceneChange> Changes,
        bool Inverted = false,
        bool FromRemote = false,
        bool FromDerived = false,
        bool FromHistory = false);
    // FromHistory: 履歴の再生(Undo / Redo / Rollback)= 新しい編集ではない。値は過去の時点のものなので、
    // 「今の基準との差 = 今編集された所」という推定に使ってはいけない(Prefab の上書きの記録が典型)。
}
