using System.ComponentModel;
using System.Threading.Tasks;
using Avalonia.Media.Imaging;
using Avalonia.Threading;
using CommunityToolkit.Mvvm.ComponentModel;
using ZenEditor.Core.Assets;
using ZenEditor.Material.Model.Nodes;
using ZenEditor.UI.Services;

namespace ZenEditor.MaterialEditor.ViewModels
{
    /// <summary>
    /// Texture Sample ノードの VM。基本の <see cref="MaterialNodeViewModel"/> に加え、選択中テクスチャの
    /// サムネイル(共有 <see cref="IThumbnailService"/> 経由)をノード上に表示する。Texture 変更で更新。
    /// </summary>
    public sealed partial class TextureSampleNodeViewModel : MaterialNodeViewModel
    {
        private readonly TextureSampleNode _node;
        private readonly IThumbnailService? _thumbnails;

        public TextureSampleNodeViewModel(TextureSampleNode model, IThumbnailService? thumbnails)
            : base(model)
        {
            _node = model;
            _thumbnails = thumbnails;
            model.PropertyChanged += OnModelChanged;
            Reload();
        }

        /// <summary>選択テクスチャのサムネイル(未選択/未生成なら null)。</summary>
        [ObservableProperty]
        public partial Bitmap? Thumbnail { get; set; }

        /// <summary>サムネイルがあるか("No Texture" プレースホルダの出し分け)。</summary>
        public bool HasThumbnail => Thumbnail != null;

        partial void OnThumbnailChanged(Bitmap? value) => OnPropertyChanged(nameof(HasThumbnail));

        private void OnModelChanged(object? sender, PropertyChangedEventArgs e)
        {
            if (e.PropertyName == nameof(TextureSampleNode.Texture))
            {
                Reload();
            }
        }

        private void Reload()
        {
            AssetId id = _node.Texture.Value;
            if (!id.IsValid || _thumbnails == null)
            {
                Thumbnail = null;
                return;
            }
            // 背景デコード → UI スレッドで代入。読込中に Texture が変わっていたら(現在値と不一致)破棄。
            _ = _thumbnails.GetAsync(id).ContinueWith(
                task =>
                {
                    if (task.Status == TaskStatus.RanToCompletion)
                    {
                        Dispatcher.UIThread.Post(() =>
                        {
                            if (_node.Texture.Value == id)
                            {
                                Thumbnail = task.Result;
                            }
                        });
                    }
                },
                TaskScheduler.Default);
        }
    }
}
