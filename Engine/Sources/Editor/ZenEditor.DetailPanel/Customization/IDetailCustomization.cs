using System;
using System.Collections.Generic;
using Avalonia.Controls;
using ZenEditor.Reflection;

namespace ZenEditor.DetailPanel.Customization
{
    /// <summary>
    /// クラス単位で詳細パネルのレイアウトを組み替える拡張点。値セル単位の
    /// <see cref="IPropertyEditorRegistry"/> と対になる(行の追加/非表示/並べ替え/カテゴリ再編はこちら)。
    ///
    /// <para>
    /// <b>毎リビルド呼ばれる。</b>パネルは編集(配列の追加/削除・Reset・Undo/Redo 等)のたびに
    /// 全行を作り直す方式で、<see cref="CustomizeDetails"/> も同じ頻度で走る。だからこそ
    /// <see cref="IDetailWidgetRow"/> へ生の <see cref="Control"/> を渡してよい(次のリビルドで
    /// 作り直される)。裏返しに、ここで重い処理・I/O をしてはいけない。
    /// </para>
    /// <para>
    /// 長寿命サービスへのイベント購読等、リビルドを跨いで残ってはいけないものは
    /// <see cref="IDetailLayoutBuilder.OwnDisposable"/> へ登録する(次のリビルドで破棄される)。
    /// </para>
    /// </summary>
    public interface IDetailCustomization
    {
        void CustomizeDetails(IDetailLayoutBuilder builder);
    }

    /// <summary>
    /// <see cref="IDetailCustomization.CustomizeDetails"/> に渡されるレイアウト編集面。
    /// プロパティ名は <see cref="Property.Name"/>(スキーマ上の名前)で指定する(表示名ではない)。
    /// 存在しない名前への操作は黙って無視される(複数選択で共通フィールドから外れた場合に
    /// customization 側の分岐を不要にするため)。
    /// </summary>
    public interface IDetailLayoutBuilder
    {
        TypeRegistry Registry { get; }

        /// <summary>選択中の全編集対象。複数選択なら N 個(分岐は .Count で)。</summary>
        IReadOnlyList<IPropertyTarget> SelectedTargets { get; }

        /// <summary>選択中の各対象のクラス(<see cref="SelectedTargets"/> と同順)。</summary>
        IReadOnlyList<ZnClass> SelectedClasses { get; }

        /// <summary>表示候補のフィールド(複数選択なら共通フィールドの積集合)。宣言順。</summary>
        IReadOnlyList<Property> Properties { get; }

        /// <summary>プロパティを表示しない(エディタ Control も生成されない)。</summary>
        void HideProperty(string name);

        /// <summary>プロパティを別カテゴリへ移す(無ければカテゴリを作る)。展開キーは移動先に従う。</summary>
        void MoveProperty(string name, string category, int? sortOrder = null);

        /// <summary>カテゴリ内の並び順を指定する(未指定は宣言順のまま)。</summary>
        void SortProperty(string name, int sortOrder);

        /// <summary>
        /// 行が使うのと<b>同一インスタンス</b>の <see cref="PropertyHandle"/>(N 対象を束ねたもの)。
        /// Set は全対象へ適用され対象別 Undo が積まれる。カスタム行から値を書くならこれを使うこと —
        /// 自前でハンドルを作ると値は書けても行の変更マークや ValueChanged 通知が飛ばない。
        /// 同一性の保証は<b>トップレベルのプロパティのみ</b>(<see cref="PropertyHandle.Children"/> は
        /// 列挙のたびに新しい子ハンドルを生成する)。存在しない名前は null。
        /// </summary>
        PropertyHandle? GetProperty(string name);

        /// <summary>カテゴリの表示名/並び順/初期展開を編集する(無ければ作る)。name は内部名(展開キーの素)。</summary>
        IDetailCategoryBuilder EditCategory(string name, string? displayName = null, int? sortOrder = null);

        /// <summary>カテゴリごと表示しない(配下のプロパティも出ない)。</summary>
        void HideCategory(string name);

        /// <summary>
        /// エディタ Control の外から値を書いた後に呼ぶ(組み込みの Reset と同じ契約)。
        /// 既存のエディタ Control は値変更を購読しないため、これを呼ばないと表示が古いまま残る。
        /// </summary>
        void RequestRebuild();

        /// <summary>
        /// カスタマイザ生成物・イベント購読の破棄を今回のレイアウトの寿命(次のリビルドまで)に登録する。
        /// 長寿命サービスへ購読したら必ずここへ登録すること(しないとリビルドごとに購読が積み上がる)。
        /// </summary>
        void OwnDisposable(IDisposable disposable);
    }

    /// <summary>1 カテゴリの編集面。<see cref="IDetailLayoutBuilder.EditCategory"/> から得る。</summary>
    public interface IDetailCategoryBuilder
    {
        /// <summary>内部名(展開キーの素。<see cref="DisplayName"/> を変えても不変)。</summary>
        string Name { get; }

        string DisplayName { get; set; }

        int SortOrder { get; set; }

        bool InitiallyExpanded { get; set; }

        /// <summary>既定プロパティをこのカテゴリへ移す(<see cref="IDetailLayoutBuilder.MoveProperty"/> と同じ)。</summary>
        void AddProperty(string name, int? sortOrder = null);

        /// <summary>
        /// カスタム行を追加する。<paramref name="key"/> は展開状態・行の同一性の安定キー
        /// (このカテゴリ内で一意。重複はビルド時に例外)。
        /// </summary>
        IDetailWidgetRow AddCustomRow(string key);
    }

    /// <summary>
    /// カスタム行 1 本の記述(fluent)。名前列/値列の 2 列か、行全体占有(<see cref="WholeRowContent"/>)のどちらか。
    /// 渡した <see cref="Control"/> は今回のリビルドの寿命(次のリビルドで作り直し)。
    /// </summary>
    public interface IDetailWidgetRow
    {
        /// <summary>名前列のテキスト(検索キーの既定にもなる)。</summary>
        IDetailWidgetRow NameText(string text);

        /// <summary>名前列を任意 Control にする(<see cref="NameText"/> より優先)。</summary>
        IDetailWidgetRow NameContent(Control control);

        /// <summary>値列の Control。</summary>
        IDetailWidgetRow ValueContent(Control control);

        /// <summary>2 列分割せず行全体を 1 つの Control で占有する。</summary>
        IDetailWidgetRow WholeRowContent(Control control);

        /// <summary>
        /// 検索フィルタのヒット語。未指定は <see cref="NameText"/>、それも無ければ
        /// <b>フィルタ中も常に表示</b>(アクション行が黙って消えるのを防ぐ既定)。
        /// </summary>
        IDetailWidgetRow FilterString(string text);

        /// <summary>カテゴリ内の並び順(プロパティと同じ軸。未指定は追加順で末尾)。</summary>
        IDetailWidgetRow SortOrder(int order);

        /// <summary>
        /// 値ハンドルを結びつける。コピー/値メニュー/「複数の値」表示に参加する
        /// (変更マーク=IsModified の配線はプロパティ行専用で、カスタム行には付かない)。
        /// </summary>
        IDetailWidgetRow BoundTo(PropertyHandle handle);
    }
}
