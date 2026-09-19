using Avalonia.Controls;

namespace ZenEditor.WorldPartition.Views
{
    /// <summary>World Partition タブの本体(ツールバー + 地図 + ロード領域リスト)。ロジックは VM と <see cref="WorldPartitionMapView"/>。</summary>
    public partial class WorldPartitionView : UserControl
    {
        public WorldPartitionView()
        {
            InitializeComponent();
        }
    }
}
