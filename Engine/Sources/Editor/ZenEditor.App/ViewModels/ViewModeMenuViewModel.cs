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

        /// <summary>
        /// 最上段での区分(メニューの見出し。区分が変わる所に見出しが入る)。子(サブメニュー内)は持たない。
        /// </summary>
        public string? Section { get; internal set; }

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
        /// includePathTracer = メインビューポートのみ(viewport.pathtracer はメインビューポートのコマンドだけなのでペインには出さない)。
        /// </summary>
        public static IReadOnlyList<ViewModeNode> BuildSceneModes(bool includePathTracer)
        {
            // 最上段は区分ごとに並べ、区分名はメニューの見出しになる(右クリックメニューと同じ見た目)。
            List<ViewModeNode> viewModes = new()
            {
                new ViewModeNode("Lit", 0),
                new ViewModeNode("Unlit", 1),
                new ViewModeNode("Wireframe", 6),
            };
            if (includePathTracer)
            {
                viewModes.Add(new ViewModeNode("Path Traced", -1)); // 別系統 viewport.pathtracer の番兵
            }
            List<ViewModeNode> roots = new();
            roots.AddRange(InSection("View Mode", viewModes));
            roots.AddRange(InSection("Material", new[]
            {
                new ViewModeNode("Albedo", 2),    // ViewMode.BaseColor
                new ViewModeNode("Normal", 3),    // ViewMode.WorldNormal
                new ViewModeNode("Roughness", 4),
                new ViewModeNode("Metallic", 5),
                // G-Buffer3: エミッシブ / Unlit の色(露出のみ)とマテリアル AO(白 = 遮蔽なし)。
                new ViewModeNode("Emissive", 40),
                new ViewModeNode("Material AO", 41),
            }));
            roots.AddRange(InSection("Buffers", new[]
            {
                new ViewModeNode("Depth", 7),
                new ViewModeNode("SSAO", 8),
                new ViewModeNode("SceneColorHDR", 9),
                // バッファ/中間結果の内訳(G-Buffer の枡と各段の出力をそのまま見る)。
                new ViewModeNode("Buffers", new ViewModeNode[]
                {
                    // G-Buffer0 alpha のシェーディングモデル(灰=既定 赤=肌 SSS 緑=植生)。
                    new ViewModeNode("Shading Model", 21),
                    // 深度から復元したワールド座標の 1m グリッド(スケール/原点ずれの確認)。
                    new ViewModeNode("World Position", 22),
                    // 速度バッファ(色相=向き・明度=大きさ)。TAA off でもこのモードなら生成する。
                    new ViewModeNode("Velocity", 23),
                    // SSR term 単独(合成前)。マゼンタ = r.SSR 0 か履歴未確定。
                    new ViewModeNode("SSR", 27),
                    // 積分済み froxel の inscatter。マゼンタ = フォグボリューム無し。
                    new ViewModeNode("Volumetric Fog", 28),
                    // 肌の拡散放射照度(Subsurface パスの入力)。マゼンタ = r.SSS 0。
                    new ViewModeNode("SSS Diffuse", 29),
                    // プロファイルの枠番号の色分け(白 = 既定のプロファイル。明度 = Subsurface Scale)。
                    new ViewModeNode("SSS Profile", 42),
                    // 太陽の透過に使った厚み(青 = 薄い → 赤 = 5cm 以上。明るい灰 = 情報なし)。
                    new ViewModeNode("SSS Thickness", 43),
                }),
            }));
            roots.AddRange(InSection("Visualize", new[]
            {
                // ライティング内訳(通常描画のままライティングパスの入出力を差し替える。UE の
                // Lighting Only / Detail Lighting / 直接・間接分離に相当する枡)。
                new ViewModeNode("Lighting", new ViewModeNode[]
                {
                    // アルベドを中間グレーに潰し完全拡散で描く(光と影の分布だけが残る)。
                    new ViewModeNode("Lighting Only", 30),
                    // アルベドだけ潰し粗さ/金属度は保つ(法線マップのディテールを見る)。
                    new ViewModeNode("Detail Lighting", 31),
                    // 環境光/IBL/GI/SSR を落とす(直接光だけ)。
                    new ViewModeNode("Direct Only", 32),
                    // 直接光の全灯を落とす(間接光だけ。GI/プローブの調整用)。
                    new ViewModeNode("Indirect Only", 33),
                }),
                // アセット/マテリアルの同定と負荷(要 r.VisBuffer 1。payload → インスタンス → スロット)。
                new ViewModeNode("Assets", new ViewModeNode[]
                {
                    // マテリアル PS のコスト熱図(cook 済み DXIL 長。青灰 = 既定/組み込みで測れない)。
                    new ViewModeNode("Shader Complexity", 37),
                    // テクセル密度(緑 = 1:1・赤 = 解像度不足・青 = 過剰)。r.DebugView.TexelReference。
                    new ViewModeNode("Texel Density", 36),
                    // マテリアル同一性(paramOffset)のハッシュ色。共有できているかが見える。
                    new ViewModeNode("Material ID", 34),
                    // インスタンス同一性(pickingId)のハッシュ色。灰 = ピック対象外。
                    new ViewModeNode("Object ID", 35),
                    // テクスチャストリーミング: 要る mip と常駐 mip の比較(緑 = 適正・黄/橙 = 不足・水色/青 = 過剰・
                    // 赤 = mip 0 でも解像度不足・灰 = 対象外)。見るのはマテリアルの先頭テクスチャ(慣例でアルベド)。
                    new ViewModeNode("Texture Streaming Mip", 39),
                    // テクスチャストリーミングの見積もりの検証: cook の UV0 の密度と、画素の三角形の実際の密度の比較
                    // (緑 = 一致・水色/青 = 見積もりが細かすぎる・黄/橙 = 粗すぎる・灰 = 密度が不明)。
                    new ViewModeNode("Mesh UV Density Accuracy", 44),
                    // 見積もりの距離(箱の一番近い点まで)と、画素の実際の距離の比較(緑 = 一致・水色/青 = 実際の方が遠い = 見積もりが細かすぎる)。
                    new ViewModeNode("Primitive Distance Accuracy", 45),
                }),
                // 数値の健全性と負荷(見た目ではなく「壊れていないか/重くないか」を見る枡)。
                new ViewModeNode("Diagnostics", new ViewModeNode[]
                {
                    // クラスタあたりのローカルライト件数(青→黄→赤。上限飽和が見える)。
                    new ViewModeNode("Light Complexity", 24),
                    // 露出後輝度の false color(緑 = 中間グレー・白 = クリップ)。
                    new ViewModeNode("Luminance (EV)", 25),
                    // SceneColor の NaN=マゼンタ / Inf=黄 / 負値=シアン。
                    new ViewModeNode("NaN / Inf Check", 26),
                }),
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
                new ViewModeNode("Terrain", new ViewModeNode[]
                {
                    // 地形 WorldData 層の熱図(viewport.terrainworlddata のスロット。Terrain パネル「塗りを表示」が切り替える)。
                    new ViewModeNode("WorldData Heatmap", 38),
                }),
            }));
            return roots;
        }

        private static IEnumerable<ViewModeNode> InSection(string section, IEnumerable<ViewModeNode> nodes)
        {
            foreach (ViewModeNode node in nodes)
            {
                node.Section = section;
                yield return node;
            }
        }
    }
}
