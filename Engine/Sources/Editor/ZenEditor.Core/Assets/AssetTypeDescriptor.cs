using System;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// アセット型ごとのメタを 1 か所に集約する記述子(UE5.1 の AssetDefinition の発想)。
    /// UE が Factory / AssetTypeActions / Thumbnail / Reimport に散らして不整合を生んだ反省から、
    /// 型の同一性まわりはここに一本化する。各ピースは任意(全実装を強制しない)。
    /// 編集ウィンドウは Extensibility 層の IAssetEditorService が別途持つ(Core は UI 非依存のため)。
    /// </summary>
    public sealed class AssetTypeDescriptor
    {
        /// <summary>アセットの CLR 型(<c>typeof(Texture2DAsset)</c> 等)。editor 内の同一性キー。</summary>
        public required Type Type { get; init; }
        public required string DisplayName { get; init; }

        /// <summary>コンテンツブラウザ等のアイコン(グリフ or パス)。</summary>
        public string? Icon { get; init; }

        /// <summary>空アセット作成ファクトリ。null = この型は新規作成不可(インポート専用等)。</summary>
        public IAssetFactory? Factory { get; init; }

        /// <summary>サムネイル生成(任意)。</summary>
        public Func<IAsset, ObjectThumbnail?>? Thumbnail { get; init; }
    }
}
