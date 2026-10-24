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
            $"Start the editor once, or run `Zen-Entry --run=SchemaDump --project=<project .znproj> --out=\"{EditorPaths.ReflectionSchemaFile}\"` "
            + $"(script types are added to \"{EditorPaths.ScriptSchemaFile}\" when the runtime starts with the game scripts), then retry.";
    }
}
