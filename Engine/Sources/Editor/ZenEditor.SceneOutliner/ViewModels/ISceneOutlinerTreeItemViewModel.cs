using ZenEditor.Core.Assets;

namespace ZenEditor.SceneOutliner.ViewModels
{
    /// <summary>
    /// アウトライナー1行の ViewModel 契約。Model 層をラップする
    /// <see cref="LevelTreeItemViewModel"/>(レベル= <see cref="WorldAsset"/>)と
    /// <see cref="EntityTreeItemViewModel"/>(エンティティ= <see cref="Entity"/>)が実装する。
    /// 表示・インラインリネームの共通面を公開する。
    /// </summary>
    public interface ISceneOutlinerTreeItemViewModel
    {
        /// <summary>「Name」列の表示名(リネームで Model へ書き戻す)。</summary>
        string DisplayName { get; set; }

        /// <summary>「Type」列の種別ラベル(例: "Level" / クラス名)。</summary>
        string TypeLabel { get; }

        /// <summary>展開状態(子を持つ行のみ意味を持つ)。</summary>
        bool IsExpanded { get; set; }

        /// <summary>インラインリネーム中かどうか(F2 / 右クリック「Rename」で開始)。</summary>
        bool IsEditing { get; set; }

        /// <summary>リネーム編集用バッファ。</summary>
        string EditingName { get; set; }

        /// <summary>表示名をバッファに入れて編集状態へ入る。</summary>
        void BeginRename();

        /// <summary>編集中テキストを確定する(空なら変更しない)。</summary>
        void CommitRename();

        /// <summary>編集を取り消す。</summary>
        void CancelRename();
    }
}
