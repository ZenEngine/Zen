using ZenEditor.Core;

namespace ZenEditor.Operations.Headless
{
    /// <summary>リフレクションのスキーマが無いときの案内(置き場と、エディタ無しで作る手順)。</summary>
    internal static class SchemaHint
    {
        /// <summary>
        /// スキーマ(C++ の SchemaDump が書く <see cref="EditorPaths.ReflectionSchemaFile"/>)とスクリプトのスキーマ
        /// (ランタイムが起動時に書く <see cref="EditorPaths.ScriptSchemaFile"/>)の場所と作り方。
        /// </summary>
        public static string Missing =>
            $"Start the editor once, or run `Zen-Entry --run=SchemaDump --out=\"{EditorPaths.ReflectionSchemaFile}\"`. "
            + $"Script types are written to \"{EditorPaths.ScriptSchemaFile}\" when the runtime loads the game assembly from "
            + "<project>/Binaries/Managed (start the runtime with the project once). Then retry.";
    }
}
