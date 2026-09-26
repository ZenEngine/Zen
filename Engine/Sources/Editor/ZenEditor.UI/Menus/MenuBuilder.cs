namespace ZenEditor.UI
{
    /// <summary>
    /// メニュー(拡張ポイント)に対するオブジェクトハンドル。文字列 menuId を 1 度だけ捕まえ、
    /// 以降は <see cref="Section"/> 経由で項目を足す（UToolMenus の FindOrAddSection 相当）。
    /// 文字列 ID は疎結合の契約として残しつつ、生 <c>AddItem</c> の繰り返しを無くす糖衣。
    /// </summary>
    public interface IMenuGroup
    {
        /// <summary>表示ラベルを設定する（サブメニューのヘッダ等）。</summary>
        IMenuGroup Label(string display);

        /// <summary>区切り単位（セクション）のハンドルを得る。同名で呼ぶと同じセクションに足す。</summary>
        IMenuSection Section(string name = "Default");

        /// <summary>サブメニューを開く項目を既定セクションに足す。</summary>
        IMenuGroup SubMenu(string entryId, string childMenuId, string label, int order = OrderAuto);

        public const int OrderAuto = int.MinValue;
    }

    /// <summary>セクション内に項目を足すハンドル。order 省略時はセクション内で自動採番。</summary>
    public interface IMenuSection
    {
        /// <summary>
        /// コマンドを参照する項目を足す。<paramref name="id"/> 省略時は commandId を流用。
        /// <paramref name="isVisible"/> を渡すと、その文脈(選択・フォーカス等)でのみ項目を表示する
        /// (コマンドの CanExecute=有効/無効 とは別の、配置レベルの表示可否)。
        /// <paramref name="isChecked"/> を渡すとチェック可能項目になる(状態の真実はコマンド側=
        /// 実行がトグルし、メニュー再構築で表示に反映)。
        /// </summary>
        IMenuSection Add(string commandId, int order = IMenuGroup.OrderAuto,
            string? id = null, string? label = null, string? icon = null,
            System.Func<CommandContext, bool>? isVisible = null,
            System.Func<CommandContext, bool>? isChecked = null);

        /// <summary>サブメニューを開く項目を足す。<paramref name="isVisible"/> で表示可否を絞れる。</summary>
        IMenuSection AddSubMenu(string entryId, string childMenuId, string label,
            int order = IMenuGroup.OrderAuto, System.Func<CommandContext, bool>? isVisible = null);

        /// <summary>このセクションの見出し(区切り線の位置に出すカテゴリ名)を付ける。</summary>
        IMenuSection Title(string title);

        /// <summary>別セクションへ移る（チェーン継続用）。</summary>
        IMenuSection Section(string name);

        /// <summary>所属グループへ戻る。</summary>
        IMenuGroup End();
    }

    internal sealed class MenuGroup : IMenuGroup
    {
        // セクションごとに 1000 刻みの基準 order を与え、作成順でセクションが並ぶようにする。
        private const int SectionStride = 1000;

        private readonly IMenuService _service;
        private readonly string _menuId;
        private int _sectionCount;

        public MenuGroup(IMenuService service, string menuId)
        {
            _service = service;
            _menuId = menuId;
            _service.RegisterMenu(menuId);
        }

        public IMenuGroup Label(string display)
        {
            _service.RegisterMenu(_menuId, display);
            return this;
        }

        public IMenuSection Section(string name = "Default") =>
            new MenuSection(_service, this, _menuId, name, _sectionCount++ * SectionStride);

        public IMenuGroup SubMenu(string entryId, string childMenuId, string label, int order = IMenuGroup.OrderAuto)
        {
            Section().AddSubMenu(entryId, childMenuId, label, order);
            return this;
        }
    }

    internal sealed class MenuSection : IMenuSection
    {
        private readonly IMenuService _service;
        private readonly MenuGroup _group;
        private readonly string _menuId;
        private readonly string _section;
        private int _nextOrder;

        public MenuSection(IMenuService service, MenuGroup group, string menuId, string section, int baseOrder)
        {
            _service = service;
            _group = group;
            _menuId = menuId;
            _section = section;
            _nextOrder = baseOrder;
        }

        public IMenuSection Add(string commandId, int order = IMenuGroup.OrderAuto,
            string? id = null, string? label = null, string? icon = null,
            System.Func<CommandContext, bool>? isVisible = null,
            System.Func<CommandContext, bool>? isChecked = null)
        {
            _service.AddItem(_menuId, new MenuItemEntry
            {
                Id = id ?? commandId,
                CommandId = commandId,
                Label = label,
                Icon = icon,
                Section = _section,
                Order = Resolve(order),
                IsVisible = isVisible,
                IsChecked = isChecked,
            });
            return this;
        }

        public IMenuSection AddSubMenu(string entryId, string childMenuId, string label,
            int order = IMenuGroup.OrderAuto, System.Func<CommandContext, bool>? isVisible = null)
        {
            _service.AddItem(_menuId, new MenuItemEntry
            {
                Id = entryId,
                SubMenuId = childMenuId,
                Label = label,
                Section = _section,
                Order = Resolve(order),
                IsVisible = isVisible,
            });
            return this;
        }

        public IMenuSection Title(string title)
        {
            _service.SetSectionTitle(_menuId, _section, title);
            return this;
        }

        public IMenuSection Section(string name) => _group.Section(name);

        public IMenuGroup End() => _group;

        // 明示 order があればそれを尊重。無ければセクション内で 10 刻みに採番。
        private int Resolve(int order) => order == IMenuGroup.OrderAuto ? _nextOrder += 10 : order;
    }
}
