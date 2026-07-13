using System.Collections.ObjectModel;
using CommunityToolkit.Mvvm.ComponentModel;
using ZenEditor.Reflection;

namespace ZenEditor.UiLayoutEditor.Model
{
    /// <summary>
    /// マークアップ 1 ノード = ウィジェット 1 個。**C# 側にウィジェット型は一つも無い** ──
    /// 型は reflection schema の <see cref="ZnClass"/>(C++ の UiWidget 派生)、値は
    /// <see cref="StructValue"/>(フィールド名→値)で持つ。ウィジェットにプロパティが増えても
    /// C# の変更は不要(スキーマが増えるだけ)。
    /// </summary>
    public sealed partial class UiWidgetNode : ObservableObject
    {
        public UiWidgetNode(ZnClass type, StructValue properties)
        {
            Type = type;
            Properties = properties;
        }

        /// <summary>ウィジェットの型(reflection)。マークアップの <c>"type"</c> はこの型名。</summary>
        public ZnClass Type { get; }

        /// <summary>プロパティ値(フィールド名→値)。詳細パネルはこれを DocumentTarget 越しに編集する。</summary>
        public StructValue Properties { get; }

        /// <summary>階層。順序は描画順(親パネルの解釈)なので保持する。</summary>
        public ObservableCollection<UiWidgetNode> Children { get; } = new();

        /// <summary>親(ルートは null)。付け替え/削除で維持する。</summary>
        public UiWidgetNode? Parent { get; set; }

        /// <summary>階層パネルの展開状態(据え置きノードなので選択/検索を跨いで保たれる)。</summary>
        [ObservableProperty]
        public partial bool IsExpanded { get; set; } = true;

        /// <summary>階層パネルの表示名。semanticName があればそれ、無ければ型名。</summary>
        public string DisplayName =>
            Properties.Field("_semanticName") is ScalarValue { Boxed: string name } && !string.IsNullOrWhiteSpace(name)
                ? name
                : Type.Name;

        /// <summary>表示名の再評価を促す(詳細パネルで semanticName を編集したとき)。</summary>
        public void NotifyDisplayNameChanged() => OnPropertyChanged(nameof(DisplayName));

        public void AddChild(UiWidgetNode child)
        {
            child.Parent = this;
            Children.Add(child);
        }

        public void RemoveChild(UiWidgetNode child)
        {
            if (Children.Remove(child))
            {
                child.Parent = null;
            }
        }
    }
}
