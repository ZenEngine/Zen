using ZenEditor.Core.Serialization;
using CommunityToolkit.Mvvm.ComponentModel;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// UI レイアウト(ウィジェットツリー)のアセット。オーサリング形式は **JSON**
    /// (C++ <c>UiLayoutSerializer</c> の形式 = <c>{ "type", "properties", "children" }</c>)を
    /// そのまま文字列で保持し、cook で **タグ付きバイナリ**(ランタイムがパース無しで読む)へ変換する。
    /// xaml/baml と同じ二層 —— 製品ではランタイムが JSON を読むことはない。
    /// <para>
    /// 型 ID は C++ <c>ResUiLayout::kTypeId</c>('UILY')と一致させる。ずれると ContentBrowser が
    /// この型のエディタへ振り分けられず、ランタイムもリソース型を解決できない。
    /// </para>
    /// </summary>
    [AssetType("Zen.UiLayout")]
    public sealed partial class UiLayoutAsset : Asset
    {
        /// <summary>新規作成時のルート(空の <c>UiOverlay</c>)。ウィジェット型名は reflection 型名。</summary>
        public const string EmptyMarkup = "{\n  \"type\": \"UiOverlay\",\n  \"properties\": {}\n}\n";

        /// <summary>オーサリング形式のマークアップ(JSON)。エディタの階層/詳細パネルはこれを読み書きする。</summary>
        [ObservableProperty]
        [ZnProperty]
        public partial string Markup { get; set; }

        public UiLayoutAsset() => Markup = EmptyMarkup;
    }

    /// <summary>"New > UI Layout"。空のルート(UiOverlay)を持つレイアウトを作る。</summary>
    public sealed class UiLayoutFactory : IAssetFactory
    {
        public object? CreateDefaultOptions() => null;

        public Asset Create(object? options) => new UiLayoutAsset();
    }

    /// <summary>
    /// 手書き/外部生成の UI マークアップ(<c>.uilayout</c> = JSON テキスト)を取り込む。
    /// 拡張子を <c>.json</c> にしないのは、コンテンツ配下の無関係な JSON を全部さらってしまうため。
    /// </summary>
    public sealed class UiLayoutImporter : AbstractAssetImporter
    {
        protected override IReadOnlyList<string> SupportedExtensions => [".uilayout"];

        public override AssetImportResult Import(AssetImportContext context)
        {
            string markup;
            try
            {
                markup = File.ReadAllText(context.SourcePath);
            }
            catch (IOException ex)
            {
                return AssetImportResult.Fail($"Failed to read '{context.SourcePath}': {ex.Message}");
            }

            // 妥当性(未登録ウィジェット型・型不一致)は cook が TypeInfo 駆動で検証する。
            // ここで C# 側に二つ目のバリデータを作ると「二つ目の真実」になるので、素通しでよい。
            return AssetImportResult.Ok(new UiLayoutAsset { Markup = markup });
        }
    }
}
