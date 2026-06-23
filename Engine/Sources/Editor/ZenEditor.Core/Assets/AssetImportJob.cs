namespace ZenEditor.Core.Assets
{
    public abstract record AssetImportJob
    {
        public static AssetImportJob InProcess(
            AssetImportContext context,
            Func<AssetImportContext, AssetImportResult> execute) =>
            new InProcessAssetImportJob(context, execute);

        public static AssetImportJob External(
            string executablePath,
            IReadOnlyList<string> arguments,
            string workingDirectory,
            string manifestPath,
            TimeSpan? timeout = null) =>
            new ExternalAssetImportJob(executablePath, arguments, workingDirectory, manifestPath, timeout);
    }

    public sealed record InProcessAssetImportJob(
        AssetImportContext Context,
        Func<AssetImportContext, AssetImportResult> Execute) : AssetImportJob;

    public sealed record ExternalAssetImportJob(
        string ExecutablePath,
        IReadOnlyList<string> Arguments,
        string WorkingDirectory,
        string ManifestPath,
        TimeSpan? Timeout) : AssetImportJob;
}
