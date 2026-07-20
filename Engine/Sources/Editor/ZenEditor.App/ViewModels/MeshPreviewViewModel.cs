using CommunityToolkit.Mvvm.ComponentModel;
using ZenEditor.App.Viewport;
using ZenEditor.Controls;

namespace ZenEditor.App.ViewModels
{
    /// <summary>
    /// アセットプレビュータブの VM(薄い)。ホスト(<see cref="ExternalHwndHost"/>)の受け渡しと
    /// プレースホルダ表示だけを担い、埋め込み/IPC の実体は <see cref="MeshPreviewService"/> が持つ
    /// (ViewportViewModel ↔ ViewportService と同じ分担)。
    /// </summary>
    public sealed partial class MeshPreviewViewModel : ObservableObject
    {
        private readonly MeshPreviewService _service;

        [ObservableProperty]
        public partial bool IsPlaceholderVisible { get; set; } = true;

        [ObservableProperty]
        public partial string PlaceholderText { get; set; } = "StaticMesh をダブルクリックすると表示されます";

        public MeshPreviewViewModel(MeshPreviewService service)
        {
            _service = service;
        }

        public void AttachHost(ExternalHwndHost host)
        {
            host.StateChanged += () =>
            {
                IsPlaceholderVisible = !host.IsEmbedded;
                if (!host.IsEmbedded)
                {
                    PlaceholderText = "プレビュー起動中…";
                }
            };
            _service.Host = host;
        }
    }
}
