using System.Threading.Tasks;

namespace ZenEditor.Extensibility
{
    /// <summary>
    /// クリップボードの中立アクセス。コマンドが Avalonia の TopLevel を知らずにコピー/ペーストできるよう、
    /// UI 層がアダプタを供給する(<see cref="CommandContext.Clipboard"/> 経由で渡る)。
    /// </summary>
    public interface IClipboardService
    {
        Task<string?> GetTextAsync();
        Task SetTextAsync(string text);
    }
}
