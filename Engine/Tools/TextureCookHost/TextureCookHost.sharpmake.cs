using Sharpmake;

namespace Zen
{
    // テクスチャ cook 本体(mip 生成 + BC1/3/5/7/6H ブロック圧縮 + product 書き出し)を C ABI で公開する
    // cooker DLL(binaries/tools/Zen-TextureCookHost.dll)。
    // エディタ(C#)が TextureCooker.cs から P/Invoke する(exe 起動より速く、複数テクスチャを並列に焼ける。
    // ソースピクセルはメモリ上で渡すので native がアセット payload を読まない契約にも合う)。
    // CLI の Zen-TextureCooker.exe(Tools/TextureCooker)は本 DLL の薄いラッパ。エンコーダ依存はここだけに隔離する。
    [Sharpmake.Generate]
    public class TextureCookHostProject : CommonProject
    {
        public TextureCookHostProject()
        {
            AddTargets(CommonTarget.GetWin64CookToolTargets()); // Debug + Profile(エディタの既定は Profile)
            Name = "TextureCookHost";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Tools";
            conf.Output = Configuration.OutputType.Dll; // binaries/tools/Zen-TextureCookHost.dll
            UseCookToolsTargetPath(conf, target);

            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]\Private");
            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]\Public");
            conf.ExportDefines.Add("ZEN_TEXTURECOOKHOST_DLL"); // 消費側は dllimport 宣言(Public/TextureCookHost.h)
            conf.Defines.Add("ZEN_TEXTURECOOKHOST_EXPORTS");

            conf.AddPrivateDependency<Bc7eProject>(target);        // BC7 エンコーダ(Intel ISPC 版。ZenDependencies 配布)
            conf.AddPrivateDependency<IspcTexcompProject>(target); // BC1/BC3/BC5/BC6H エンコーダ(Intel ISPC Texture Compressor)
            conf.AddPrivateDependency<TextureCookProject>(target); // mip 生成・equirect→cube・cooked 形式の書き出し
            conf.AddPrivateDependency<AssetProject>(target);       // TextureProduct.h が ZnAsset(AssetTypeIds/AssetFile)を公開 include する
            conf.AddPrivateDependency<CoreProject>(target);

            // 圧縮は重い。Debug でも本 DLL 自身のコード(パック/pad/mip)は速度最適化する。
            // CRT(/MTd)・イテレータデバッグ(IDL=2)は変えないので Debug のエンジン DLL/Lib とリンク互換。
            conf.Options.Add(Sharpmake.Options.Vc.Compiler.Optimization.MaximizeSpeed);
            conf.Options.Add(Sharpmake.Options.Vc.Compiler.Inline.AnySuitable);
            conf.Options.Add(Sharpmake.Options.Vc.Compiler.Intrinsic.Enable);
        }
    }
}
