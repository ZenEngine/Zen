namespace ZenEditor.Core.Services
{
    /// <summary>
    /// 実行中の埋め込みランタイム(ビューポート)の PID を提供する seam。
    /// VS デバッガアタッチ等のツール連携が、App の <c>ViewportService</c> 具象に直接依存せず PID を得るための境界。
    /// </summary>
    public interface IRuntimeProcessProvider
    {
        /// <summary>埋め込みランタイムの PID(未起動なら null)。</summary>
        int? RuntimeProcessId { get; }
    }
}
