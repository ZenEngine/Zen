using Sharpmake;

namespace Zen
{
    // Intel XeSS 超解像のプラグインモジュール(RenderPipeline ノード "XeSS.Upscaler" + Recipe カスタマイザ + r.XeSS CVar)。
    // Windows(D3D12)専用。Profile/Retail は静的 lib(同じ exe にリンク)、Debug は DLL(モジュラー)。
    // プラグイン XeSS(../../XeSS.zplugin)の Runtime モジュール: Entry へのリンクと起動時の LoadModule は
    // PluginCatalog が .zplugin から決める(手書きの参照は置かない)。
    // 既定はオフ(r.XeSS=0)。有効化は `r.XeSS 1`(r.AA 3 = External を含意)。
    [Sharpmake.Generate]
    public class XessUpscalerProject : CommonProject
    {
        public XessUpscalerProject()
        {
            AddTargets(CommonTarget.GetWin64Targets());
            Name = "XessUpscaler";
        }

        protected override string ModuleApiName => "XESSUPSCALER";

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Plugins/XeSS";

            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]/Public");

            // DLL 構成(Debug=モジュラー)では ModuleManager::LoadModule で読むプラグイン DLL なので、
            // ZEN_IMPLEMENT_MODULE に InitializeModule/DestroyModule をエクスポートさせる(Project と同じ定義)。
            // 無いと静的 registrar 展開になりエクスポートが出ず、ローダが GetProcAddress 失敗 → FreeLibrary し、
            // モジュールが無効のまま起動する。静的 lib 構成(Profile/Retail)では静的 registrar が正で、
            // この定義を付けると operator new/delete のオーバーライドが exe と重複するので付けない。
            if (conf.Output == Configuration.OutputType.Dll)
            {
                conf.Defines.Add("ZEN_DYNAMIC_MODULE=1");
            }

            EnableSharedRhiPch(conf);

            // ノード契約(IRenderPipelineNode/能力/成果)と UpscalerVelocityPass(密な MV)は Renderer の公開 API。
            conf.AddPublicDependency<RendererProject>(target);
            conf.AddPrivateDependency<CoreProject>(target);
        }

        public override void ConfigureWin64(Configuration conf, CommonTarget target)
        {
            base.ConfigureWin64(conf, target);

            // Intel XeSS SDK(ZenDependencies 配布。inc/・libxess.lib・libxess.dll コピー・ZEN_WITH_XESS=1)。
            conf.AddPrivateDependency<XeSSProject>(target);
        }
    }
}
