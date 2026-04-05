// Copyright (c) ZenEngine. All rights reserved.
// Slang プレビルドバイナリ設定 (Windows x64)
//
// 前提: Thirdparty/slang フォルダに以下の構成でバイナリが配置されていること
//   bin/windows-x64/
//     slang.dll
//     slang.lib   (インポートライブラリ)
//     slang-rt.dll
//   include/
//     slang.h
//     slang-com-ptr.h
//     ...

using Sharpmake;
using System.IO;

namespace ZenEngine
{
    [Generate]
    public class Slang : Project
    {
        // このファイルから見た slang フォルダへの相対パス
        public static readonly string SlangRootPath = @"[project.SharpmakeCsPath]\slang";

        public Slang()
        {
            Name = "Slang";
            IsFileNameToLower = false;

            // ソースファイルは持たない（プレビルドバイナリのみ参照）
            SourceFilesExtensions.Clear();
            ResourceFilesExtensions.Clear();
        }

        [Configure]
        public void Configure(Configuration conf, Target target)
        {
            conf.SolutionFolder = "Thirdparty";

            // このプロジェクト自体はヘッダーのみを提供するため、
            // 出力成果物は不要
            conf.Output = Configuration.OutputType.None;

            // インクルードパス
            conf.IncludePaths.Add(Path.Combine(SlangRootPath, "include"));

            if (target.Platform == Platform.win64)
            {
                string binDir = Path.Combine(SlangRootPath, "bin", "windows-x64");

                // インポートライブラリ
                conf.LibraryPaths.Add(binDir);
                conf.LibraryFiles.Add("slang.lib");

                // 実行時に必要な DLL をターゲットの出力ディレクトリへコピー
                conf.TargetCopyFiles.Add(Path.Combine(binDir, "slang.dll"));
                conf.TargetCopyFiles.Add(Path.Combine(binDir, "slang-rt.dll"));
            }
        }
    }
}
