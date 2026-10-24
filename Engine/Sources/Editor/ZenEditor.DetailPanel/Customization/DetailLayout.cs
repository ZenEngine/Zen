using System;
using System.Collections.Generic;
using Avalonia.Controls;
using ZenEditor.Reflection;

namespace ZenEditor.DetailPanel.Customization
{
    /// <summary>
    /// customization 実行後に凍結されたレイアウト(カテゴリと行の並び・カスタム行・共有ハンドル表)。
    /// <see cref="DetailRowBuilder"/> がこれを読んで行ツリーを組む。
    ///
    /// <para>
    /// 寿命は 1 回のリビルド。次のリビルドで新しいレイアウトへ交換された後、ホスト
    /// (DetailPanelViewModel)が <see cref="Dispose"/> を呼び、customization が
    /// <see cref="IDetailLayoutBuilder.OwnDisposable"/> へ預けた購読等を解放する。
    /// 検索フィルタによる行の再平坦化(Rebuild)はレイアウトの寿命を変えない = 破棄しない。
    /// </para>
    /// </summary>
    public sealed class DetailLayout : IDisposable
    {
        private readonly Dictionary<string, PropertyHandle> _handles;
        private readonly List<IDisposable> _owned;
        private bool _disposed;

        internal DetailLayout(
            IReadOnlyList<CategorySpec> categories,
            IReadOnlyList<IPropertyTarget> targets,
            Dictionary<string, PropertyHandle> handles,
            List<IDisposable> owned)
        {
            Categories = categories;
            Targets = targets;
            _handles = handles;
            _owned = owned;
        }

        /// <summary>表示順に並んだカテゴリ。</summary>
        public IReadOnlyList<CategorySpec> Categories { get; }

        /// <summary>編集対象(行構築時の baseline 解決に使う。単一選択のときだけ意味を持つ)。</summary>
        public IReadOnlyList<IPropertyTarget> Targets { get; }

        /// <summary>
        /// トップレベルプロパティの共有ハンドル。customization の
        /// <see cref="IDetailLayoutBuilder.GetProperty"/> と行構築が同じ表を引く(同一インスタンス保証)。
        /// </summary>
        public PropertyHandle? GetHandle(string propertyName) =>
            _handles.TryGetValue(propertyName, out PropertyHandle? handle) ? handle : null;

        public void Dispose()
        {
            if (_disposed)
            {
                return;
            }
            _disposed = true;
            // 逆順破棄(後から登録したものが先に解放される。購読の依存関係と自然に整合)。
            for (int i = _owned.Count - 1; i >= 0; i--)
            {
                try { _owned[i].Dispose(); }
                catch { /* 破棄中の例外で他の解放を止めない */ }
            }
            _owned.Clear();
        }
    }

    /// <summary>凍結済みカテゴリ(表示名と、並び確定済みの行アイテム)。</summary>
    public sealed class CategorySpec
    {
        internal CategorySpec(string name, string displayName, bool initiallyExpanded, IReadOnlyList<LayoutItem> items)
        {
            Name = name;
            DisplayName = displayName;
            InitiallyExpanded = initiallyExpanded;
            Items = items;
        }

        /// <summary>内部名(展開キーの素。表示名を変えても不変)。</summary>
        public string Name { get; }

        public string DisplayName { get; }

        public bool InitiallyExpanded { get; }

        public IReadOnlyList<LayoutItem> Items { get; }
    }

    /// <summary>カテゴリ内の 1 行(プロパティ or カスタム行の判別共用体)。</summary>
    public sealed class LayoutItem
    {
        internal LayoutItem(Property property) => Property = property;
        internal LayoutItem(CustomRowSpec custom) => Custom = custom;

        /// <summary>既定プロパティなら非 null。</summary>
        public Property? Property { get; }

        /// <summary>カスタム行なら非 null。</summary>
        public CustomRowSpec? Custom { get; }
    }

    /// <summary>凍結済みカスタム行。</summary>
    public sealed class CustomRowSpec
    {
        internal CustomRowSpec(string key)
        {
            Key = key;
        }

        /// <summary>カテゴリ内で一意の安定キー(作者指定)。</summary>
        public string Key { get; }

        public string Header { get; internal set; } = string.Empty;
        public Control? NameContent { get; internal set; }
        public Control? ValueContent { get; internal set; }
        public Control? WholeRowContent { get; internal set; }

        /// <summary>検索キー(空 = フィルタ中も常に表示)。</summary>
        public string FilterText { get; internal set; } = string.Empty;

        /// <summary>結びつけた値ハンドル(コピー/複数値表示用)。null 可。</summary>
        public PropertyHandle? Handle { get; internal set; }
    }
}
