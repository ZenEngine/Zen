using System.ComponentModel;
using ZenEditor.Settings;

namespace ZenEditor.App.Config
{
    /// <summary>
    /// 外部からの操作(AI・CLI・MCP)の個人設定(Docs/Design/Operations.md §4)。この端末でエディタの制御 API を待ち受けるか。
    /// 何を許すか(禁止リスト・読み取り専用)はチームで共有するプロジェクト設定(<c>OperationsProjectSettings</c>)。
    /// </summary>
    [SettingsFile(SettingsFileType.PerUser)]
    public sealed class OperationsUserSettings : ISettingsUIProvider
    {
        public string SettingsTitle => "外部からの操作(AI・CLI)";

        public int SettingsOrder => 90;

        [DisplayName("制御 API を待ち受ける")]
        [Category("接続")]
        [Description("オンにすると、エディタの起動時にローカルの制御 API(127.0.0.1・認証トークンつき)を開き、zen コマンドと MCP クライアントが"
            + "このエディタを操作できる。オフにしても `zen editor start` で起動したエディタは待ち受ける。変更は次回の起動から")]
        public bool Enabled { get; set; } = true;
    }
}
