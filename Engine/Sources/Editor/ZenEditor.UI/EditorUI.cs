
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

        /// <summary>
        /// アセットをコンテンツブラウザで表示する(AssetEditorShelf の Browse ボタン等)。
        /// 実装はコンテンツブラウザ側の配線(navigator + メイン窓前面化)。未設定なら機能は出ない。
        /// </summary>
        public static System.Action<ZenEditor.Primitives.AssetId>? RevealAsset { get; set; }

        /// <summary>
        /// アセットを封筒の取り込み記録から再インポートできるか(AssetEditorShelf の Reimport ボタンの活性)。
        /// 「取り込み記録があり、ソースが解決できて存在する」をアセット横断で 1 か所が答える(エディタごとに実装しない)。
        /// </summary>
        public static System.Func<ZenEditor.Primitives.AssetId, bool>? CanReimportAsset { get; set; }

        /// <summary>アセットを再インポートする(同一 AssetId のまま焼き直し)。結果 = 成功したか。未設定なら機能は出ない。</summary>
        public static System.Func<ZenEditor.Primitives.AssetId, System.Threading.Tasks.Task<bool>>? ReimportAsset { get; set; }
    }
}
