using System;
using System.Collections.Generic;
using System.Linq;
using Avalonia.Controls;
using ZenEditor.Reflection;

namespace ZenEditor.DetailPanel.Customization
{
    /// <summary>
    /// <see cref="IDetailLayoutBuilder"/> の実装(可変コレクタ)。
    /// 既定レイアウト(= 現在の DetailRowBuilder と同じ「Property.Category でグルーピング・宣言順」)から
    /// 出発し、customization の編集を受けて <see cref="Freeze"/> で <see cref="DetailLayout"/> へ確定する。
    ///
    /// <para>並び順の解決は (sortOrder ?? int.MaxValue, 宣言順/初出順) の安定ソート。
    /// 何も編集しなければ既定レイアウトと完全に同じ並びになる。</para>
    /// </summary>
    public sealed class DetailLayoutBuilder : IDetailLayoutBuilder
    {
        private const string DefaultCategory = "General";

        private sealed class PropertyEntry
        {
            public required Property Desc { get; init; }
            public required int DeclIndex { get; init; }
            public required string Category { get; set; }
            public int? SortOrder { get; set; }
            public bool Hidden { get; set; }
        }

        private sealed class CategoryEntry
        {
            public required string Name { get; init; }
            public required int FirstSeenIndex { get; init; }
            public string? DisplayName { get; set; }
            public int? SortOrder { get; set; }
            public bool InitiallyExpanded { get; set; } = true;
            public bool Hidden { get; set; }
            public List<WidgetRow> CustomRows { get; } = new();
        }

        private readonly DetailRowContext _ctx;
        private readonly IReadOnlyList<IPropertyTarget> _targets;
        private readonly Dictionary<string, PropertyEntry> _properties = new(StringComparer.Ordinal);
        private readonly List<PropertyEntry> _declarationOrder = new();
        private readonly Dictionary<string, CategoryEntry> _categories = new(StringComparer.Ordinal);
        private readonly Dictionary<string, PropertyHandle> _handles = new(StringComparer.Ordinal);
        private readonly List<IDisposable> _owned = new();
        private int _customRowCounter;

        public DetailLayoutBuilder(
            DetailRowContext ctx,
            IReadOnlyList<ZnClass> classes,
            IReadOnlyList<Property> fields,
            IReadOnlyList<IPropertyTarget> targets)
        {
            _ctx = ctx;
            SelectedClasses = classes;
            Properties = fields;
            _targets = targets;

            // 既定レイアウト: Property.Category(空なら "General")でグルーピング、宣言順。
            for (int i = 0; i < fields.Count; i++)
            {
                Property p = fields[i];
                string category = string.IsNullOrEmpty(p.Category) ? DefaultCategory : p.Category;
                var entry = new PropertyEntry { Desc = p, DeclIndex = i, Category = category };
                _properties[p.Name] = entry;
                _declarationOrder.Add(entry);
                EnsureCategory(category);
            }
        }

        public TypeRegistry Registry => _ctx.Registry;

        public IReadOnlyList<IPropertyTarget> SelectedTargets => _targets;

        public IReadOnlyList<ZnClass> SelectedClasses { get; }

        public IReadOnlyList<Property> Properties { get; }

        public void HideProperty(string name)
        {
            if (_properties.TryGetValue(name, out PropertyEntry? entry))
            {
                entry.Hidden = true;
            }
        }

        public void MoveProperty(string name, string category, int? sortOrder = null)
        {
            if (_properties.TryGetValue(name, out PropertyEntry? entry))
            {
                entry.Category = category;
                if (sortOrder is { } order)
                {
                    entry.SortOrder = order;
                }
                EnsureCategory(category);
            }
        }

        public void SortProperty(string name, int sortOrder)
        {
            if (_properties.TryGetValue(name, out PropertyEntry? entry))
            {
                entry.SortOrder = sortOrder;
            }
        }

        public PropertyHandle? GetProperty(string name) =>
            _properties.TryGetValue(name, out PropertyEntry? entry) ? GetOrCreateHandle(entry.Desc) : null;

        public IDetailCategoryBuilder EditCategory(string name, string? displayName = null, int? sortOrder = null)
        {
            CategoryEntry entry = EnsureCategory(name);
            if (displayName != null)
            {
                entry.DisplayName = displayName;
            }
            if (sortOrder is { } order)
            {
                entry.SortOrder = order;
            }
            return new CategoryBuilder(this, entry);
        }

        public void HideCategory(string name)
        {
            EnsureCategory(name).Hidden = true;
        }

        public void RequestRebuild() => _ctx.RequestRebuild(null);

        public void OwnDisposable(IDisposable disposable) => _owned.Add(disposable);

        /// <summary>編集結果を凍結する。以後このビルダは触らない(レイアウトは 1 リビルド限り)。</summary>
        public DetailLayout Freeze()
        {
            var specs = new List<CategorySpec>();
            IOrderedEnumerable<CategoryEntry> orderedCategories = _categories.Values
                .Where(c => !c.Hidden)
                .OrderBy(c => c.SortOrder ?? int.MaxValue)
                .ThenBy(c => c.FirstSeenIndex);

            foreach (CategoryEntry category in orderedCategories)
            {
                // プロパティとカスタム行を同じ並び軸((sortOrder ?? MaxValue, 出現順))へ混ぜる。
                var items = new List<(int? Sort, int Tie, LayoutItem Item)>();
                foreach (PropertyEntry p in _declarationOrder)
                {
                    if (!p.Hidden && p.Category == category.Name)
                    {
                        items.Add((p.SortOrder, p.DeclIndex, new LayoutItem(p.Desc)));
                    }
                }
                foreach (WidgetRow row in category.CustomRows)
                {
                    items.Add((row.Order, _declarationOrder.Count + row.AddIndex, new LayoutItem(row.ToSpec())));
                }
                if (items.Count == 0)
                {
                    continue; // 空カテゴリは出さない(既定レイアウトと同じ)
                }

                List<LayoutItem> ordered = items
                    .OrderBy(i => i.Sort ?? int.MaxValue)
                    .ThenBy(i => i.Tie)
                    .Select(i => i.Item)
                    .ToList();
                specs.Add(new CategorySpec(
                    category.Name, category.DisplayName ?? category.Name, category.InitiallyExpanded, ordered));
            }

            // 可視プロパティのハンドルを確定させる(行構築が表から引く。非表示は作らない =
            // 非表示行のエディタ Control もハンドルも生成されない)。
            foreach (PropertyEntry p in _declarationOrder)
            {
                if (!p.Hidden && _categories.TryGetValue(p.Category, out CategoryEntry? cat) && !cat.Hidden)
                {
                    _ = GetOrCreateHandle(p.Desc);
                }
            }

            return new DetailLayout(specs, _targets, _handles, _owned);
        }

        /// <summary>
        /// トップレベルプロパティの共有ハンドル(無ければ作って表へ)。生成時に Undo/リビルド要求/
        /// ライブ通知(ValueChanged)を配線する — DetailRowBuilder が行ごとにやっていた配線と同じ。
        /// </summary>
        internal PropertyHandle GetOrCreateHandle(Property p)
        {
            if (_handles.TryGetValue(p.Name, out PropertyHandle? existing))
            {
                return existing;
            }
            var slots = new IValueSlot[_targets.Count];
            for (int i = 0; i < _targets.Count; i++)
            {
                slots[i] = _targets[i].Slot(p);
            }
            var handle = new PropertyHandle(_ctx.Registry, p, slots, _ctx.Undo, () => _ctx.RequestRebuild(null));
            if (_ctx.ValueChanged is { } onChanged)
            {
                handle.Changed += onChanged;
            }
            _handles[p.Name] = handle;
            return handle;
        }

        private CategoryEntry EnsureCategory(string name)
        {
            if (!_categories.TryGetValue(name, out CategoryEntry? entry))
            {
                entry = new CategoryEntry { Name = name, FirstSeenIndex = _categories.Count };
                _categories[name] = entry;
            }
            return entry;
        }

        private sealed class CategoryBuilder : IDetailCategoryBuilder
        {
            private readonly DetailLayoutBuilder _owner;
            private readonly CategoryEntry _entry;

            public CategoryBuilder(DetailLayoutBuilder owner, CategoryEntry entry)
            {
                _owner = owner;
                _entry = entry;
            }

            public string Name => _entry.Name;

            public string DisplayName
            {
                get => _entry.DisplayName ?? _entry.Name;
                set => _entry.DisplayName = value;
            }

            public int SortOrder
            {
                get => _entry.SortOrder ?? int.MaxValue;
                set => _entry.SortOrder = value;
            }

            public bool InitiallyExpanded
            {
                get => _entry.InitiallyExpanded;
                set => _entry.InitiallyExpanded = value;
            }

            public void AddProperty(string name, int? sortOrder = null) =>
                _owner.MoveProperty(name, _entry.Name, sortOrder);

            public IDetailWidgetRow AddCustomRow(string key)
            {
                if (_entry.CustomRows.Any(r => r.Key == key))
                {
                    // キー重複は展開状態の共有・毎リビルドのリセットを起こすので黙って通さない。
                    throw new ArgumentException(
                        $"カテゴリ '{_entry.Name}' に同じキー '{key}' のカスタム行が既にあります。", nameof(key));
                }
                var row = new WidgetRow(key, _owner._customRowCounter++);
                _entry.CustomRows.Add(row);
                return row;
            }
        }

        private sealed class WidgetRow : IDetailWidgetRow
        {
            public WidgetRow(string key, int addIndex)
            {
                Key = key;
                AddIndex = addIndex;
            }

            public string Key { get; }
            public int AddIndex { get; }
            public int? Order { get; private set; }

            private string _nameText = string.Empty;
            private string? _filter;
            private Control? _nameContent;
            private Control? _valueContent;
            private Control? _wholeRow;
            private PropertyHandle? _handle;

            public IDetailWidgetRow NameText(string text) { _nameText = text; return this; }
            public IDetailWidgetRow NameContent(Control control) { _nameContent = control; return this; }
            public IDetailWidgetRow ValueContent(Control control) { _valueContent = control; return this; }
            public IDetailWidgetRow WholeRowContent(Control control) { _wholeRow = control; return this; }
            public IDetailWidgetRow FilterString(string text) { _filter = text; return this; }
            public IDetailWidgetRow SortOrder(int order) { Order = order; return this; }
            public IDetailWidgetRow BoundTo(PropertyHandle handle) { _handle = handle; return this; }

            public CustomRowSpec ToSpec() => new(Key)
            {
                Header = _nameText,
                NameContent = _nameContent,
                ValueContent = _valueContent,
                WholeRowContent = _wholeRow,
                // 検索キー: FilterString → NameText → 空(= 常に表示)。
                FilterText = _filter ?? _nameText,
                Handle = _handle,
            };
        }
    }
}
