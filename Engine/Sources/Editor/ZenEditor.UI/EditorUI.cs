using ZenEditor.Extensibility;

namespace ZenEditor.UI
{
    /// <summary>
    /// 添付ビヘイビア等の UI ヘルパが <see cref="IMenuService"/> を取得するための静的アクセサ。
    /// 起動時に App が一度だけ設定する（エディタ用途として許容）。
    /// </summary>
    public static class EditorUI
    {
        public static IMenuService? Menus { get; set; }

        public static IServiceProvider? Services { get; set; }
    }
}
