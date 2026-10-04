using System.IO;
using System.Threading.Tasks;
using ZenEditor.Core.Assets;
using ZenEditor.Input;
using ZenEditor.Operations;
using ZenEditor.Operations.Contracts;

namespace ZenEditor.Operations.Headless.Handlers
{
    /// <summary>
    /// <c>migrate-input</c> の headless 実装。旧 <c>Config/Input.json</c> を InputAction / InputMappingContext
    /// アセットへ変換する(<see cref="InputJsonMigration"/>)。変換後は Input.json を削除してよい
    /// (ランタイムはもう読まない)。
    /// </summary>
    internal sealed class MigrateInputHandler(IAssetTools tools, IContentStore content)
        : IOperationHandler<MigrateInputRequest, MigrateInputResponse>
    {
        public async Task<MigrateInputResponse> HandleAsync(MigrateInputRequest request, OperationContext context)
        {
            if (!File.Exists(request.JsonPath))
            {
                throw new OperationException($"Input.json not found: {request.JsonPath}", OperationExitCode.InvalidArguments);
            }
            await content.ScanAsync();
            // 出力フォルダが無ければ作る(SaveAsNewAsset はフォルダ不在で null を返す)。
            string folder = request.Folder.TrimEnd('/');
            int slash = folder.LastIndexOf('/');
            if (slash > 0)
            {
                tools.CreateFolder(folder[..slash], folder[(slash + 1)..]); // 既存なら null が返るだけ
            }
            string json = await File.ReadAllTextAsync(request.JsonPath);
            InputJsonMigration.Result result = InputJsonMigration.Run(json, request.Folder, tools);
            foreach (string warning in result.Warnings)
            {
                context.Warning(warning);
            }
            return new MigrateInputResponse(result.CreatedAssets, result.Warnings);
        }
    }
}
