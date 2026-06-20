using System;
using System.Threading.Tasks;
using Avalonia.Input.Platform;
using ZenEditor.Extensibility;

namespace ZenEditor.UI
{
    /// <summary>Avalonia の <see cref="IClipboard"/> を中立 <see cref="IClipboardService"/> に橋渡しする。</summary>
    public sealed class AvaloniaClipboard : IClipboardService
    {
        private readonly Func<IClipboard?> _resolve;

        /// <summary>クリップボードは TopLevel 依存で起動時に未確定なこともあるため、遅延解決する。</summary>
        public AvaloniaClipboard(Func<IClipboard?> resolve) => _resolve = resolve;

        public Task<string?> GetTextAsync() => _resolve()?.GetTextAsync() ?? Task.FromResult<string?>(null);

        public Task SetTextAsync(string text) => _resolve()?.SetTextAsync(text) ?? Task.CompletedTask;
    }
}
