namespace ZenEditor.Reflection
{
    /// <summary>
    /// 型スキーマ(<see cref="TypeRegistry"/>)の供給元。
    /// v1 は <see cref="Mock.MockSchemaProvider"/>、将来は Engine(IPC)実装が同じ I/F を実装する。
    /// </summary>
    public interface ISchemaProvider
    {
        TypeRegistry GetSchema();
    }
}
