namespace ZenEditor.Operations
{
    /// <summary>
    /// 画像を伴う response(例: viewport.screenshot)。MCP アダプタは <see cref="ImageBytes"/> を image content として
    /// 追加し、CLI/JSON-RPC はファイルパス等の通常フィールドだけを出す(バイト列は JSON に載せない)。
    /// </summary>
    public interface IHasImage
    {
        /// <summary>エンコード済み画像(PNG 等)。JSON には含めないこと([JsonIgnore])。JSON-RPC 越し(zen.exe / MCP)では null。</summary>
        byte[]? ImageBytes { get; }

        /// <summary>画像ファイルのパス(JSON に載る)。<see cref="ImageBytes"/> が null のとき MCP アダプタはここから読む(同一マシン前提)。</summary>
        string? ImagePath { get; }

        string ImageMimeType { get; }
    }
}
