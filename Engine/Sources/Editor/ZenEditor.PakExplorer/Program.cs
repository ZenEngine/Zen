using System.Text;
using Avalonia;
using ZenEditor.PakExplorer.UnrealPak;

namespace ZenEditor.PakExplorer;

internal static class Program
{
    [STAThread]
    public static int Main(string[] args)
    {
        // 手元に UE の .pak が無くても触れるよう、サンプル生成を同梱:
        //   zen-pakexplorer --make-sample <out.pak> [--mount <mountPoint>] [--flat]
        int sample = Array.IndexOf(args, "--make-sample");
        if (sample >= 0)
        {
            if (sample + 1 >= args.Length)
            {
                Console.Error.WriteLine("usage: zen-pakexplorer --make-sample <out.pak>");
                return 2;
            }
            int mount = Array.IndexOf(args, "--mount");
            WriteSample(args[sample + 1], mount >= 0 && mount + 1 < args.Length ? args[mount + 1] : "../../../", args.Contains("--flat"));
            Console.WriteLine($"wrote {args[sample + 1]}");
            return 0;
        }

        BuildAvaloniaApp().StartWithClassicDesktopLifetime(args);
        return 0;
    }

    public static AppBuilder BuildAvaloniaApp()
        => AppBuilder.Configure<App>()
            .UsePlatformDetect()
            .WithInterFont()
            .LogToTrace();

    /// <summary>UE プロジェクト風の階層(Engine/Content, Game/Content/...)を持つ v11 Zlib pak。<paramref name="flat"/> は階層を潰す。</summary>
    private static void WriteSample(string path, string mountPoint, bool flat)
    {
        var random = new Random(42);
        var files = new List<(string, byte[])>();
        byte[] Blob(int size)
        {
            byte[] b = new byte[size];
            for (int i = 0; i < b.Length; ++i)
            {
                b[i] = (byte)((i * 7) % 253 ^ (random.Next(16) == 0 ? 0xFF : 0));
            }
            return b;
        }
        files.Add(("Engine/Config/BaseEngine.ini", Encoding.ASCII.GetBytes("[Core]\r\nSomething=1\r\n")));
        files.Add(("Engine/Content/EngineMaterials/DefaultMaterial.uasset", Blob(40_000)));
        files.Add(("Engine/Content/EngineMaterials/DefaultMaterial.uexp", Blob(120_000)));
        files.Add(("SampleGame/Config/DefaultGame.ini", Encoding.ASCII.GetBytes("[/Script/EngineSettings.GeneralProjectSettings]\r\nProjectName=Sample\r\n")));
        for (int i = 0; i < 12; ++i)
        {
            files.Add(($"SampleGame/Content/Meshes/SM_Prop_{i:00}.uasset", Blob(3_000 + i * 700)));
            files.Add(($"SampleGame/Content/Meshes/SM_Prop_{i:00}.uexp", Blob(50_000 + i * 9_000)));
        }
        for (int i = 0; i < 6; ++i)
        {
            files.Add(($"SampleGame/Content/Textures/T_Rock_{i}_D.uasset", Blob(2_000)));
            files.Add(($"SampleGame/Content/Textures/T_Rock_{i}_D.ubulk", Blob(300_000 + i * 50_000)));
        }
        files.Add(("SampleGame/Content/Maps/Main.umap", Blob(80_000)));
        files.Add(("SampleGame/Content/Maps/Main.uexp", Blob(500_000)));
        files.Add(("SampleGame/Content/Maps/Sub/Interior.umap", Blob(20_000)));
        files.Add(("SampleGame/Content/Localization/Game/ja/Game.locres", Encoding.UTF8.GetBytes("日本語テキスト")));
        files.Add(("SampleGame/AssetRegistry.bin", Blob(200_000)));
        files.Add(("SampleGame/Empty.txt", Array.Empty<byte>()));

        if (flat)
        {
            files = files.Select(f => (f.Item1[(f.Item1.LastIndexOf('/') + 1)..], f.Item2)).ToList();
        }
        PakWriter.Write(path, files, new PakWriterOptions
        {
            Version = PakVersion.Latest,
            Compression = "Zlib",
            MountPoint = mountPoint,
        });
    }
}
