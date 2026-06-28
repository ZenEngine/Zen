using System;
using System.Collections.Generic;
using System.Collections.ObjectModel;
using System.ComponentModel;
using System.Threading.Tasks;
using Avalonia;
using Avalonia.Controls;
using CommunityToolkit.Mvvm.ComponentModel;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.Extensibility;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Mock;

namespace ZenEditor.DetailPanel.ViewModels
{
    /// <summary>
    /// Details パネルの ViewModel。スキーマ + ドキュメントから DetailRow を構築し、
    /// 展開状態と検索で平坦化して <see cref="Rows"/> に出す。
    /// v1 はエンジン未接続なので Mock オブジェクトを直接表示する。
    /// </summary>
    public partial class DetailPanelViewModel : ObservableObject
    {
        private readonly IPropertyEditorRegistry _editors = new PropertyEditorRegistry();
        private readonly IUndoService? _undo;
        private TypeRegistry _registry;
        private List<DetailRow> _root = new();

        // 複数選択対応: 共通フィールドと N 個の編集対象(native / document / schema を抽象化)。
        private IReadOnlyList<Property> _fields = Array.Empty<Property>();
        private List<IPropertyTarget> _targets = new();

        public ObservableCollection<DetailRow> Rows { get; } = new();

        [ObservableProperty]
        public partial string SearchText { get; set; } = string.Empty;

        [ObservableProperty]
        public partial string ObjectTitle { get; set; } = string.Empty;

        // 名前列 / 値列の共有幅(全行 + スプリッタで共有)。既定 4 : 6。
        [ObservableProperty]
        public partial GridLength NameWidth { get; set; } = new(4, GridUnitType.Star);

        [ObservableProperty]
        public partial GridLength ValueWidth { get; set; } = new(6, GridUnitType.Star);

        /// <summary>スプリッタのドラッグから名前列の比率(0..1)を設定する。</summary>
        public void SetNameFraction(double fraction)
        {
            double f = Math.Clamp(fraction, 0.15, 0.8);
            NameWidth = new GridLength(f, GridUnitType.Star);
            ValueWidth = new GridLength(1.0 - f, GridUnitType.Star);
            ApplyWidths(_root);
        }

        // ColumnDefinition は祖先バインドが効かないため、共有幅を各行へミラーする。
        private void ApplyWidths(IEnumerable<DetailRow> rows)
        {
            foreach (DetailRow r in rows)
            {
                r.NameWidth = NameWidth;
                r.ValueWidth = ValueWidth;
                ApplyWidths(r.Children);
            }
        }

        private readonly ISelectionService? _selection;

        // クリップボードは view 束縛(TopLevel 依存)なので、ホスト(各窓/パネル)が実装を ctor で渡す。
        // VM は中立 IClipboardService だけを見る(Avalonia 非依存)。コピペは右クリックと Ctrl+C/V で共通。
        private readonly IClipboardService? _clipboard;

        public DetailPanelViewModel(IUndoService? undo = null, TypeRegistry? registry = null, ISelectionService? selection = null, IClipboardService? clipboard = null)
        {
            _undo = undo;
            _registry = registry ?? MockSchemaProvider.Build();
            _selection = selection;
            _clipboard = clipboard;

            if (_selection != null)
            {
                // モデル層の選択を購読。Outliner / ランタイムのピッキングどちらが起点でもここで反応する。
                _selection.Changed += _ => SyncFromSelection();
                SyncFromSelection();
            }
            else
            {
                // 選択サービス未接続(テスト等)はデモ表示。
                ZnClass cls = _registry.FindClass("StaticMeshComponent")!;
                SetObjects(new (ZnClass, IPropertyTarget)[]
                {
                    (cls, new DocumentTarget(BuildDemoDocumentA(_registry, cls))),
                    (cls, new DocumentTarget(BuildDemoDocumentB(_registry, cls))),
                });
            }
        }

        /// <summary>モデル層の選択(ペイロード)から表示対象を組み立てて反映する。</summary>
        private void SyncFromSelection()
        {
            var targets = new List<(ZnClass, IPropertyTarget)>();
            foreach (object payload in _selection!.Selection)
            {
                // 直接 PropertyDocument(レガシ/モック)か、Entity の現在アクティブコンポーネント(無ければ Payload)。
                PropertyDocument? doc = payload switch
                {
                    PropertyDocument d => d,
                    Entity e => e.ActiveComponent?.ToDocument() ?? e.Payload as PropertyDocument,
                    _ => null,
                };
                if (doc != null)
                {
                    targets.Add((doc.Class, new DocumentTarget(doc.Value)));
                }
            }
            SetObjects(targets);
        }

        /// <summary>単一の <see cref="StructValue"/> ドキュメントを表示する(既定値/デモ/選択ペイロード)。</summary>
        public void SetObject(ZnClass cls, StructValue document) =>
            SetObjects(new (ZnClass, IPropertyTarget)[] { (cls, new DocumentTarget(document)) });

        /// <summary>単一の編集対象を表示する(native オブジェクト等)。</summary>
        public void SetObject(ZnClass cls, IPropertyTarget target) =>
            SetObjects(new[] { (cls, target) });

        /// <summary>複数オブジェクトを表示する(共通フィールドのみ。値が割れていれば「複数の値」)。</summary>
        public void SetObjects(IReadOnlyList<(ZnClass Class, IPropertyTarget Target)> targets)
        {
            var classes = new List<ZnClass>(targets.Count);
            _targets = new List<IPropertyTarget>(targets.Count);
            foreach ((ZnClass cls, IPropertyTarget target) in targets)
            {
                classes.Add(cls);
                _targets.Add(target);
            }
            _fields = targets.Count == 0 ? Array.Empty<Property>() : CommonFields(classes);
            ObjectTitle = targets.Count == 1 ? classes[0].Name :
                targets.Count == 0 ? string.Empty : $"{targets.Count} objects";
            RebuildAll();
        }

        /// <summary>選択中クラス群の共通フィールド(名前 + 型が全クラスに在るもの)。</summary>
        private IReadOnlyList<Property> CommonFields(IReadOnlyList<ZnClass> classes)
        {
            IReadOnlyList<Property> first = _registry.GetAllFields(classes[0]);
            if (classes.Count == 1)
            {
                return first;
            }
            // 各クラスのフィールドを名前→Property 辞書化(O(N·P))してから積集合を取る。
            var maps = new List<Dictionary<string, Property>>(classes.Count - 1);
            for (int i = 1; i < classes.Count; i++)
            {
                var map = new Dictionary<string, Property>(StringComparer.Ordinal);
                foreach (Property p in _registry.GetAllFields(classes[i]))
                {
                    map[p.Name] = p;
                }
                maps.Add(map);
            }
            var result = new List<Property>();
            foreach (Property p in first)
            {
                bool inAll = true;
                foreach (Dictionary<string, Property> map in maps)
                {
                    if (!map.TryGetValue(p.Name, out Property? q) || !SameType(p.Type, q.Type))
                    {
                        inAll = false;
                        break;
                    }
                }
                if (inAll)
                {
                    result.Add(p);
                }
            }
            return result;
        }

        private static bool SameType(ZnTypeRef a, ZnTypeRef b) => a.Kind == b.Kind && a.Kind switch
        {
            TypeKind.Enum => a.EnumId == b.EnumId,
            TypeKind.Struct => a.StructId == b.StructId,
            TypeKind.Object => a.ClassId == b.ClassId,
            _ => true,
        };

        /// <summary>いずれかのプロパティ値が編集されたとき(行ツリーの作り直しは伴わない)。
        /// ホストが編集中オブジェクトへライブ反映するために購読する。</summary>
        public event Action? ValueChanged;

        private DetailRowContext Context() => new()
        {
            Registry = _registry,
            Editors = _editors,
            RequestRebuild = RebuildAll,
            Undo = _undo,
            ValueChanged = () => ValueChanged?.Invoke(),
        };

        /// <summary>
        /// ドキュメントから行ツリーを作り直す(Add/Remove/Reset 後)。展開状態はキーで引き継ぎ、
        /// <paramref name="forceExpandKey"/> があればその行を展開する。
        /// </summary>
        private void RebuildAll(string? forceExpandKey = null)
        {
            bool hadTree = _root.Count > 0;
            var expanded = new HashSet<string>();
            CollectExpanded(_root, expanded);
            if (forceExpandKey != null)
            {
                expanded.Add(forceExpandKey);
            }

            _root = DetailRowBuilder.Build(Context(), _fields, _targets);
            if (hadTree)
            {
                ApplyExpanded(_root, expanded);
            }
            ApplyWidths(_root);
            WireExpansion(_root);
            Rebuild();
        }

        private static void CollectExpanded(IEnumerable<DetailRow> rows, HashSet<string> set)
        {
            foreach (DetailRow r in rows)
            {
                if (r.IsExpandable && r.IsExpanded)
                {
                    set.Add(r.Key);
                }
                CollectExpanded(r.Children, set);
            }
        }

        private static void ApplyExpanded(IEnumerable<DetailRow> rows, HashSet<string> set)
        {
            foreach (DetailRow r in rows)
            {
                if (r.IsExpandable)
                {
                    r.IsExpanded = set.Contains(r.Key);
                }
                ApplyExpanded(r.Children, set);
            }
        }

        private void WireExpansion(IEnumerable<DetailRow> rows)
        {
            foreach (DetailRow r in rows)
            {
                r.PropertyChanged += OnRowPropertyChanged;
                WireExpansion(r.Children);
            }
        }

        private bool _suppressExpandRebuild;

        private void OnRowPropertyChanged(object? sender, PropertyChangedEventArgs e)
        {
            if (!_suppressExpandRebuild && e.PropertyName == nameof(DetailRow.IsExpanded))
            {
                Rebuild();
            }
        }

        /// <summary>指定行のサブツリー(その行 + 子孫)だけを全展開/全折りたたみする。1回だけ平坦化。</summary>
        public void ExpandSubtree(DetailRow row, bool expanded)
        {
            _suppressExpandRebuild = true;
            SetExpandedRecursive(new[] { row }, expanded);
            _suppressExpandRebuild = false;
            Rebuild();
        }

        private static void SetExpandedRecursive(IEnumerable<DetailRow> rows, bool expanded)
        {
            foreach (DetailRow r in rows)
            {
                if (r.IsExpandable)
                {
                    r.IsExpanded = expanded;
                }
                SetExpandedRecursive(r.Children, expanded);
            }
        }

        /// <summary>値を外部から書き換えた後(ペースト等)に表示を作り直す。</summary>
        public void Refresh() => RebuildAll();

        // ===== コピー/ペースト(右クリックメニューと Ctrl+C / Ctrl+V の共通実体)=====

        /// <summary>ListBox の選択行。Ctrl+C / Ctrl+V の対象(右クリックは対象行を直接渡す)。</summary>
        [ObservableProperty]
        public partial DetailRow? SelectedRow { get; set; }

        /// <summary>選択行の値をコピーできるか(ショートカットの活性判定)。</summary>
        public bool CanCopySelected => SelectedRow?.CanCopy ?? false;

        partial void OnSelectedRowChanged(DetailRow? value) => OnPropertyChanged(nameof(CanCopySelected));

        /// <summary>行の値を JSON 化してクリップボードへ。</summary>
        public async Task CopyValueAsync(DetailRow? row)
        {
            if (row?.Handle is { } h && h.Get() is { } value && _clipboard != null)
            {
                await _clipboard.SetTextAsync(PropertyValueJson.Export(value));
            }
        }

        /// <summary>クリップボードの JSON を行の型へ読み込んで値を設定する。</summary>
        public async Task PasteValueAsync(DetailRow? row)
        {
            if (row?.Handle is { } h && _clipboard != null)
            {
                string? text = await _clipboard.GetTextAsync();
                if (text != null && PropertyValueJson.Import(text, h.Desc.Type, h.Registry) is { } value)
                {
                    h.Set(value);
                    Refresh();
                }
            }
        }

        /// <summary>行の表示名をクリップボードへ。</summary>
        public async Task CopyNameAsync(DetailRow? row)
        {
            if (row != null && _clipboard != null)
            {
                await _clipboard.SetTextAsync(row.Header);
            }
        }

        partial void OnSearchTextChanged(string value) => Rebuild();

        /// <summary>ツリーを可視行に平坦化して Rows を作り直す(展開状態 + 検索を反映)。</summary>
        private void Rebuild()
        {
            Rows.Clear();
            string filter = SearchText?.Trim() ?? string.Empty;
            bool hasFilter = filter.Length > 0;
            foreach (DetailRow cat in _root)
            {
                AddVisible(cat, hasFilter, filter);
            }
        }

        private void AddVisible(DetailRow row, bool hasFilter, string filter)
        {
            if (hasFilter && !Matches(row, filter))
            {
                return;
            }
            Rows.Add(row);

            // 検索中は一致を見せるため常に展開扱い。
            bool expanded = hasFilter || (row.IsExpandable && row.IsExpanded);
            if (expanded)
            {
                foreach (DetailRow child in row.Children)
                {
                    AddVisible(child, hasFilter, filter);
                }
            }
        }

        private static bool Matches(DetailRow row, string filter)
        {
            if (row.IsProperty &&
                row.Header.Contains(filter, StringComparison.OrdinalIgnoreCase))
            {
                return true;
            }
            foreach (DetailRow child in row.Children)
            {
                if (Matches(child, filter))
                {
                    return true;
                }
            }
            return false;
        }

        // デモ用オブジェクト A。
        private static StructValue BuildDemoDocumentA(TypeRegistry registry, ZnClass cls)
        {
            StructValue doc = DefaultValues.ForClass(registry, cls);
            if (doc.Field("RelativeLocation") is StructValue loc)
            {
                loc.Fields["X"] = new ScalarValue(120.0);
                loc.Fields["Z"] = new ScalarValue(30.0);
            }
            doc.Fields["Mobility"] = new EnumValue(2); // Movable
            doc.Fields["bVisible"] = new ScalarValue(true);
            doc.Fields["BoundsScale"] = new ScalarValue(1.0);
            doc.Fields["bCastShadow"] = new ScalarValue(true);
            SetColor(doc, 0.2, 0.6, 1.0, 1.0);
            if (doc.Field("ComponentTags") is ArrayValue tags)
            {
                tags.Items.Add(new ScalarValue("Player"));
                tags.Items.Add(new ScalarValue("Spawn"));
            }
            return doc;
        }

        // デモ用オブジェクト B。A と一部だけ値を変えて「複数の値」/「-」を見せる。
        private static StructValue BuildDemoDocumentB(TypeRegistry registry, ZnClass cls)
        {
            StructValue doc = DefaultValues.ForClass(registry, cls);
            if (doc.Field("RelativeLocation") is StructValue loc)
            {
                loc.Fields["X"] = new ScalarValue(120.0); // X は A と同じ
                loc.Fields["Z"] = new ScalarValue(50.0);  // Z は異なる → 「—」
            }
            doc.Fields["Mobility"] = new EnumValue(0);     // Static(A と異なる) → 空「複数の値」
            doc.Fields["bVisible"] = new ScalarValue(false); // 異なる → CheckBox「-」
            doc.Fields["BoundsScale"] = new ScalarValue(2.0); // 異なる → 「複数の値」
            doc.Fields["bCastShadow"] = new ScalarValue(true); // 同じ
            SetColor(doc, 0.2, 0.6, 1.0, 1.0);                 // 同じ
            if (doc.Field("ComponentTags") is ArrayValue tags)
            {
                tags.Items.Add(new ScalarValue("Player"));
            }
            return doc;
        }

        private static void SetColor(StructValue doc, double r, double g, double b, double a)
        {
            if (doc.Field("OverlayColor") is StructValue color)
            {
                color.Fields["R"] = new ScalarValue(r);
                color.Fields["G"] = new ScalarValue(g);
                color.Fields["B"] = new ScalarValue(b);
                color.Fields["A"] = new ScalarValue(a);
            }
        }
    }
}
