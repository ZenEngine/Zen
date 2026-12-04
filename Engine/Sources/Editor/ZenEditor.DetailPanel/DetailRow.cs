using System;
using System.Collections.Generic;
using Avalonia;
using Avalonia.Controls;
using CommunityToolkit.Mvvm.ComponentModel;
using ZenEditor.Reflection.Entities;

namespace ZenEditor.DetailPanel
{
    public enum DetailRowKind
    {
        /// <summary>コンポーネント見出し(エンティティ選択時。Unity のコンポーネント区切り相当)。</summary>
        ComponentHeader,
        CategoryHeader,
        Property,

        /// <summary>customization(IDetailCustomization)が追加したカスタム行。</summary>
        Custom,
    }

    /// <summary>D&D 並べ替え時の挿入インジケータ位置。</summary>
    public enum DropPos
    {
        None,
        Above,
        Below,
    }

    /// <summary>
    /// Details パネルの 1 行。ツリーノード(<see cref="Children"/> + <see cref="IsExpanded"/>)と
    /// 平坦化リストの要素を兼ねる。表示用エディタ Control は構築時にレジストリで生成済み。
    /// </summary>
    public partial class DetailRow : ObservableObject
    {
        public DetailRowKind Kind { get; init; }
        public int Depth { get; init; }

        /// <summary>カテゴリ見出し or プロパティ表示名。</summary>
        public string Header { get; init; } = string.Empty;

        public string? ComponentTypeName { get; init; }
        public Avalonia.Media.IImage? Icon => IsComponentHeader
            ? UI.ComponentIcons.Resolve(ComponentTypeName ?? Component?.Type.Name) : null;

        public PropertyHandle? Handle { get; init; }

        /// <summary>右側に出すエディタ(struct/array/カテゴリは null)。</summary>
        public Control? Editor { get; init; }

        public bool IsExpandable { get; init; }

        /// <summary>展開状態の復元に使う安定キー(カテゴリ/フィールドのパス)。</summary>
        public string Key { get; init; } = string.Empty;

        public List<DetailRow> Children { get; } = new();

        [ObservableProperty]
        public partial bool IsExpanded { get; set; }

        /// <summary>値が既定と異なる(Reset を出すかの判定)。handle.Changed で更新される。</summary>
        [ObservableProperty]
        public partial bool IsModified { get; set; }

        /// <summary>
        /// <c>[RequiresRestart]</c> の説明(空 = 付いていない)。**行には出さない** —— 設定画面は行が密なので、
        /// バッジを足すと名前列が詰まって読みにくくなる。気づかせるのはツールチップで足りる
        /// (変更したときは設定画面下部のバーが出る)。
        /// </summary>
        public string RestartToolTip => Handle?.Desc.GetMeta("RequiresRestart") switch
        {
            "Runtime" => "この設定は起動時にしか読まれません。ランタイム(ビューポート)を再起動すると有効になります。",
            "RuntimeAndEditor" => "この設定は起動時にしか読まれません。エディタごと再起動すると有効になります。",
            _ => string.Empty,
        };

        /// <summary>名前列のツールチップ。表示名 +(あれば)再起動の説明。</summary>
        public string HeaderToolTip =>
            RestartToolTip.Length == 0 ? Header : Header + Environment.NewLine + Environment.NewLine + RestartToolTip;

        // 行アクション(配列ヘッダ=Add/Clear / 配列要素=Remove / プロパティ=Reset)。
        public Action? AddAction { get; set; }
        public Action? ClearAction { get; set; }
        public Action? RemoveAction { get; set; }
        public Action? ResetAction { get; set; }

        public bool CanAdd => AddAction != null;
        public bool CanClear => ClearAction != null;
        public bool CanRemove => RemoveAction != null;
        public bool CanReset => ResetAction != null;

        // 配列要素のメニュー操作(挿入/複製)。削除は RemoveAction を流用。
        public Action? InsertAction { get; set; }
        public Action? DuplicateAction { get; set; }

        /// <summary>配列要素行の操作メニューボタン(ビルダが生成。挿入/複製/削除)。</summary>
        public Control? RowMenu { get; set; }

        /// <summary>
        /// 編集条件(EditCondition)の bool が InlineEditConditionToggle のとき、値の左に埋め込むチェックボックス
        /// (その bool は自分の行を持たない)。null = 埋め込みなし。
        /// </summary>
        public Control? ConditionToggle { get; set; }

        /// <summary>編集条件(EditCondition)の bool のハンドル(埋め込みでも通常でも)。null = 条件なし。</summary>
        public PropertyHandle? ConditionHandle { get; set; }

        /// <summary>編集条件(EditCondition)の bool の現在値。false のとき値の編集子を無効にする(条件なし = true)。</summary>
        [ObservableProperty]
        public partial bool IsConditionMet { get; set; } = true;

        // 配列要素の D&D 並べ替え用。
        public bool IsArrayElement { get; set; }
        public int ElementIndex { get; set; }
        public string ArrayKey { get; set; } = string.Empty;

        /// <summary>同じ配列内で要素を index from から「ギャップ to」へ移動する(全要素行で共有)。</summary>
        public Action<int, int>? MoveElement { get; set; }

        /// <summary>D&D 中の挿入ライン位置(この行の上 or 下)。</summary>
        [ObservableProperty]
        public partial DropPos DropIndicator { get; set; }

        public bool IsDropAbove => DropIndicator == DropPos.Above;
        public bool IsDropBelow => DropIndicator == DropPos.Below;

        partial void OnDropIndicatorChanged(DropPos value)
        {
            OnPropertyChanged(nameof(IsDropAbove));
            OnPropertyChanged(nameof(IsDropBelow));
        }

        public bool IsCategory => Kind == DetailRowKind.CategoryHeader;
        public bool IsProperty => Kind == DetailRowKind.Property;
        public bool IsComponentHeader => Kind == DetailRowKind.ComponentHeader;
        public bool IsCustom => Kind == DetailRowKind.Custom;

        // ---- カスタム行(DetailRowKind.Custom)専用 ----

        /// <summary>名前列の Control(null なら Header テキストを出す)。</summary>
        public Control? NameContent { get; init; }

        /// <summary>行全体を占有する Control(非 null なら名前/値の 2 列分割をしない)。</summary>
        public Control? WholeRowContent { get; init; }

        /// <summary>検索キー(空 = フィルタ中も常に表示)。customization の FilterString 由来。</summary>
        public string FilterText { get; init; } = string.Empty;

        public bool IsCustomSplit => IsCustom && WholeRowContent == null;
        public bool IsCustomWhole => IsCustom && WholeRowContent != null;

        /// <summary>検索フィルタが照合する文字列(カスタム行は FilterText、それ以外は表示名)。</summary>
        public string SearchText => IsCustom ? FilterText : Header;

        /// <summary>コンポーネント見出し行が指すコンポーネント実体(Remove コマンドの引数)。見出し以外は null。</summary>
        public ComponentInstance? Component { get; init; }

        /// <summary>このコンポーネントを編集(削除)できるか(= アクティブシーンに属するエンティティ)。</summary>
        public bool IsEditableComponent { get; init; }

        /// <summary>コンポーネント見出しに削除ボタンを見せるか。</summary>
        public bool CanRemoveComponent => IsComponentHeader && IsEditableComponent && Component != null;

        /// <summary>
        /// テンプレート(Prefab)由来のコンポーネントか(Core の一般概念 <c>DerivedFrom</c> 非 null。基盤は Prefab を知らない)。
        /// 見出し名をアウトライナーの派生行と同じ水色にする。
        /// </summary>
        public bool IsDerivedComponent { get; init; }

        /// <summary>
        /// 派生エンティティ(Prefab インスタンス)に、このインスタンスで足されたコンポーネントか
        /// (エンティティは派生・コンポーネントは非派生)。見出しに「+ Added」タグを出す。通常のエンティティでは常に false。
        /// </summary>
        public bool IsAddedComponent { get; init; }

        /// <summary>値の右クリックメニュー(コピー/ペースト/表示名)を出す行。
        /// カスタム行はハンドルを結びつけた(BoundTo)ものだけ。</summary>
        public bool ShowValueMenu => (IsProperty && !IsExpandable) || (IsCustom && Handle != null);

        /// <summary>コピー可能か(複数選択で値が割れているときはグレーアウト)。</summary>
        public bool CanCopy => Handle != null && !Handle.HasMultipleValues();

        /// <summary>ネストの深さに応じた左インデント。</summary>
        public Thickness IndentMargin => new(Depth * 14, 0, 0, 0);

        // 名前列 / 値列の幅(VM から全行へミラーされ、スプリッタで一括変更される)。
        [ObservableProperty]
        public partial GridLength NameWidth { get; set; } = new(4, GridUnitType.Star);

        [ObservableProperty]
        public partial GridLength ValueWidth { get; set; } = new(6, GridUnitType.Star);
    }
}
