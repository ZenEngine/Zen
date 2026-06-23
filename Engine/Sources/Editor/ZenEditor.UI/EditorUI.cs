using ZenEditor.Extensibility;

namespace ZenEditor.UI
{
    /// <summary>
    /// 添付ビヘイビア等の UI ヘルパが拡張ポイントを取得するための<b>狭い・型付き</b>静的アクセサ。
    /// 起動時に App が一度だけ設定する（エディタ用途として許容）。コンテナ(IServiceProvider)は公開しない。
    /// </summary>
    public static class EditorUI
    {
        public static IMenuService? Menus { get; set; }
        public static ICommandRegistry? Commands { get; set; }
        public static IKeymap? Keymap { get; set; }
        public static IContextKeyService? ContextKeys { get; set; }
    }
}
