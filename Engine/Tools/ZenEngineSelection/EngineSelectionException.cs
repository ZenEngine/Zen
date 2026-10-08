namespace ZenEngineSelection
{
    /// <summary>エンジンの選択で止まるべき失敗(何を探して何が無かったかをメッセージに書く)。</summary>
    public sealed class EngineSelectionException : Exception
    {
        public EngineSelectionException(string message) : base(message)
        {
        }

        public EngineSelectionException(string message, Exception inner) : base(message, inner)
        {
        }
    }
}
