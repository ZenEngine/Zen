using System;
using System.Collections.Generic;
using System.Linq;
using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;

namespace ZenEditor.App.ViewModels
{
    /// <summary>
    /// 表示モードメニューの 1 ノード(葉 = ViewMode 値 / グループ = 子を持つ見出し)。
    /// <see cref="IsChecked"/> は葉なら「選択中」、グループなら「子孫のどれかが選択中」= ネストしても
    /// どの枝がアクティブか親の●で分かる(UE の View Mode メニューと同じ表示規約)。
    /// </summary>
    public sealed partial class ViewModeNode : ObservableObject
    {
        public ViewModeNode(string name, int value)
        {
            Name = name;
            Value = value;
            Children = Array.Empty<ViewModeNode>();
        }

        public ViewModeNode(string name, IReadOnlyList<ViewModeNode> children)
        {
            Name = name;
            Value = null;
            Children = children;
        }

        public string Name { get; }

        /// <summary>ViewMode 値(C++ RenderViewSettings.viewMode。負 = 別系統の番兵)。null = グループ。</summary>
        public int? Value { get; }

        public IReadOnlyList<ViewModeNode> Children { get; }

        public bool IsGroup => Value is null;

        /// <summary>葉 = 選択中 / グループ = 子孫に選択中がある(親メニューの●)。</summary>
        [ObservableProperty]
        public partial bool IsChecked { get; set; }

        /// <summary>クリックで選択(所有メニューが結線。View の ItemContainerTheme が Command として束縛する)。</summary>
        public IRelayCommand<ViewModeNode>? SelectCommand { get; internal set; }

        internal bool ContainsValue(int value) =>
            Value == value || Children.Any(child => child.ContainsValue(value));

        internal void Refresh(int current)
        {
            IsChecked = ContainsValue(current);
            foreach (ViewModeNode child in Children)
            {
                child.Refresh(current);
            }
        }

        /// <summary>value へ至る名前の経路(グループ › 葉)。見つからなければ null。</summary>
        internal string? PathTo(int value)
        {
            if (Value == value)
            {
                return Name;
            }
            foreach (ViewModeNode child in Children)
            {
                if (child.PathTo(value) is { } childPath)
                {
                    return Name + " › " + childPath;
                }
            }
            return null;
        }
    }

    /// <summary>
    /// ネスト可能な表示モードメニュー(メインビューポート/4 分割ペインで共有)。真実は所有側
    /// (<see cref="Current"/> は所有 VM が <see cref="SetCurrent"/> で同期し、選択時は apply で送る)。
    /// </summary>
    public sealed partial class ViewModeMenuViewModel : ObservableObject
    {
        private readonly Action<int> _apply;
        private int _current;

        public ViewModeMenuViewModel(IReadOnlyList<ViewModeNode> roots, Action<int> apply, int initial = 0)
        {
            Roots = roots;
            _apply = apply;
            foreach (ViewModeNode root in roots)
            {
                Wire(root);
            }
            SetCurrent(initial);
        }

        public IReadOnlyList<ViewModeNode> Roots { get; }

        /// <summary>選択中の ViewMode 値。</summary>
        public int Current => _current;

        /// <summary>ドロップダウンボタンに出す現在値の表示(ネストは「グループ › 葉」)。</summary>
        public string CurrentLabel { get; private set; } = string.Empty;

        /// <summary>外部同期(所有側の真実が変わった/初期化)。apply は呼ばない。</summary>
        public void SetCurrent(int value)
        {
            _current = value;
            foreach (ViewModeNode root in Roots)
            {
                root.Refresh(value);
            }
            CurrentLabel = Roots.Select(r => r.PathTo(value)).FirstOrDefault(p => p != null) ?? $"ViewMode {value}";
            OnPropertyChanged(nameof(Current));
            OnPropertyChanged(nameof(CurrentLabel));
        }

        [RelayCommand]
        private void Select(ViewModeNode? node)
        {
            if (node?.Value is int value)
            {
                SetCurrent(value);
                _apply(value);
            }
        }

        private void Wire(ViewModeNode node)
        {
            node.SelectCommand = SelectCommand;
            foreach (ViewModeNode child in node.Children)
            {
                Wire(child);
            }
        }

        /// <summary>
        /// シーンビューポートの表示モードツリー(値 = C++ RenderViewSettings::ViewMode)。
        /// MPH(マイクロポリゴン)系のデバッグビューはグループにまとめる。
        /// includePathTracer = メインビューポートのみ(r.PathTracer はグローバル系統のためペインには出さない)。
        /// </summary>
        public static IReadOnlyList<ViewModeNode> BuildSceneModes(bool includePathTracer)
        {
            List<ViewModeNode> roots = new()
            {
                new ViewModeNode("Lit", 0),
                new ViewModeNode("Unlit", 1),
                new ViewModeNode("Wireframe", 6),
                new ViewModeNode("Albedo", 2),    // ViewMode.BaseColor
                new ViewModeNode("Normal", 3),    // ViewMode.WorldNormal
                new ViewModeNode("Roughness", 4),
                new ViewModeNode("Metallic", 5),
                new ViewModeNode("Depth", 7),
                new ViewModeNode("SSAO", 8),
                new ViewModeNode("SceneColorHDR", 9),
                new ViewModeNode("MPH", new ViewModeNode[]
                {
                    // 緑=VisBuffer/メッシュレット 赤=レガシー(=高速経路から落ちた物)暗=背景。
                    new ViewModeNode("Pipeline Attribution", 16),
                    // メッシュレット分割(色=クラスタ同一性・明度=三角形 index)。要 r.VisBuffer 1。
                    new ViewModeNode("Meshlet", 15),
                    // 深度ピラミッド(r.Hzb.Mip で mip 選択)。オクルージョンカリングの土台確認。
                    new ViewModeNode("Hi-Z", 14),
                    // GDC2026 Anvil p91: 三角形のスクリーン面積(緑=1三角形/px・青=粗い・赤=1px未満=SW ラスタ向き)。
                    new ViewModeNode("Triangle Density", 17),
                    // クラスタ LOD 段(cullInfo.lodError の log2 バンド。白=LOD0・灰=DAG 無し)。
                    new ViewModeNode("Cluster LOD", 18),
                    // SW/HW ラスタ帰属(hybrid r.VisBuffer.SwRaster 2 の slotClass。シアン=HW・橙=SW)。
                    new ViewModeNode("SW/HW Raster", 19),
                    // 画素あたりのラスタ回数(HW 経路の PS カウンタ。1=暗緑 → 8+=赤)。
                    new ViewModeNode("Overdraw", 20),
                }),
            };
            if (includePathTracer)
            {
                roots.Add(new ViewModeNode("Path Traced", -1)); // 別系統 r.PathTracer の番兵
            }
            return roots;
        }
    }
}
