using System.Buffers;
using System.CommandLine;
using System.IO;
using System.IO.Compression;
using System.Security.Cryptography;
using System.Text.Json;
using System.Text.RegularExpressions;

namespace ZenDependencies
{
    public readonly record struct DownloadProgress(int totalEntryCount, int completedEntryCount, long totalByteCount, long completedByteCount);

    internal class Program
    {
        private static readonly HttpClient httpClient = new HttpClient();

        private async Task<string> DownloadFileAsync(string uri, string outputPath, string sha512, IProgress<DownloadProgress>? progress, CancellationToken cancellationToken) => await DownloadFileAsync(uri, outputPath, 81920, sha512, progress, cancellationToken);

        private async static Task<string> DownloadFileAsync(string uri, string outputPath, int bufferSize, string sha512, IProgress<DownloadProgress>? progress, CancellationToken cancellationToken)
        {
            if (!Uri.TryCreate(uri, UriKind.Absolute, out Uri? downloadUri) ||
                downloadUri.Scheme != Uri.UriSchemeHttps)
            {
                throw new InvalidDataException($"Package URL must use https: {uri}");
            }

            using (var request = new HttpRequestMessage(HttpMethod.Get, uri))
            using (var response = await httpClient.SendAsync(request, HttpCompletionOption.ResponseHeadersRead, cancellationToken))
            {
                response.EnsureSuccessStatusCode();
                using (var content = response.Content)
                using (var responseStream = await content.ReadAsStreamAsync(cancellationToken))
                {
                    string? fileName = null;

                    var cd = response.Content.Headers.ContentDisposition;
                    if (cd != null)
                    {
                        fileName = cd.FileNameStar ?? cd.FileName;
                    }

                    if (string.IsNullOrEmpty(fileName))
                    {
                        fileName = Path.GetFileName(new Uri(uri).LocalPath);
                    }

                    fileName ??= "download";
                    string filePath = Path.Combine(outputPath, fileName);

                    // Content-Length が取得できれば totalBytes に格納（不明な場合は null）
                    long? contentSize = response.Content.Headers.ContentLength;
                    bool hasContentSize = contentSize.HasValue && contentSize.Value > 0;

                    using (var fileStream = new FileStream(filePath, FileMode.Create, FileAccess.Write, FileShare.None, bufferSize, useAsync: true))
                    {
                        using var actualSHA512 = SHA512.Create();
                        byte[] buffer = ArrayPool<byte>.Shared.Rent(bufferSize);
                        var memory = buffer.AsMemory();
                        try
                        {
                            long downloadedBytes = 0;
                            int bytesRead;
                            while ((bytesRead = await responseStream.ReadAsync(memory, cancellationToken).ConfigureAwait(false)) != 0)
                            {
                                await fileStream.WriteAsync(memory.Slice(0, bytesRead), cancellationToken).ConfigureAwait(false);
                                actualSHA512.TransformBlock(buffer, 0, bytesRead, null, 0);

                                downloadedBytes += bytesRead;
                                progress?.Report(new DownloadProgress(0, 0, hasContentSize ? contentSize!.Value : 0, downloadedBytes));
                            }

                            actualSHA512.TransformFinalBlock([], 0, 0);
                            var hash = actualSHA512.Hash ?? throw new InvalidOperationException("SHA512ハッシュの計算に失敗しました");

                            var actualHashHex = Convert.ToHexString(hash);
                            if (!actualHashHex.Equals(sha512, StringComparison.OrdinalIgnoreCase))
                            {
                                fileStream.Close();
                                File.Delete(filePath);
                                throw new InvalidDataException(
                                    $"SHA512が一致しません: {uri}\n  期待: {sha512}\n  実際: {actualHashHex}\n" +
                                    "  (ZenDeps.json の SHA512 をこの実際の値に更新してください)");
                            }

                            return filePath;
                        }
                        finally
                        {
                            ArrayPool<byte>.Shared.Return(buffer);
                        }
                    }
                }
            }
        }

        private static async Task InstallFilesFromManifest(string manifestFilePath, string platform, CancellationToken token)
        {
            string? manifestFileDir = Path.GetDirectoryName(manifestFilePath);
            if (manifestFileDir == null)
            {
                return;
            }

            var options = new JsonSerializerOptions
            {
                PropertyNameCaseInsensitive = true,
                AllowTrailingCommas = true
            };

            await using var stream = File.OpenRead(manifestFilePath);

            var manifest = await JsonSerializer.DeserializeAsync<PackageManifest>(stream, options);

            if (manifest == null)
            {
                throw new InvalidOperationException();
            }

            var progress = new Progress<DownloadProgress>(p =>
            {
                // UIスレッド（またはキャプチャされたコンテキスト）で実行される
                Console.Write($"\r({p.completedByteCount / 1024 / 1024:F1} / {p.totalByteCount / 1024 / 1024:F1} MB)");
            });

            foreach (var package in manifest.Packages)
            {
                if (package.Entries.TryGetValue(platform, out var packageEntry))
                {
                    var extractPath = Path.Combine(manifestFileDir, packageEntry.ExtractTo);

                    Console.WriteLine($"Downloading: {packageEntry.Url}");
                    Directory.CreateDirectory(extractPath);
                    string filePath = await DownloadFileAsync(packageEntry.Url, extractPath, 81920, packageEntry.SHA512, progress, token);

                    Console.WriteLine();
                    Console.WriteLine($"  Extracting... {extractPath}");

                    ExtractArchive(filePath, extractPath, packageEntry.Filter, packageEntry.StripComponents);
                    File.Delete(filePath);

                    Console.WriteLine($"  Done.\n");
                }
            }
        }


        // 書庫を展開する。zip / tar / tar.xz をフォーマット非依存で扱い、filters(glob)と stripComponents を適用する。
        private static void ExtractArchive(string archivePath, string destDir, string[]? filters, int stripComponents)
        {
            string fullDestDir = Path.GetFullPath(destDir);
            string fullDestDirWithSeparator = Path.EndsInDirectorySeparator(fullDestDir)
                ? fullDestDir
                : fullDestDir + Path.DirectorySeparatorChar;

            using var fileStream = File.OpenRead(archivePath);

            SharpCompress.Readers.IReader reader;
            if (archivePath.EndsWith(".tar.xz", StringComparison.OrdinalIgnoreCase) || archivePath.EndsWith(".txz", StringComparison.OrdinalIgnoreCase))
            {
                // .tar.xz は ReaderFactory が自動判定しないため、xz 展開 → tar 読み出しを明示する。
                var xzStream = new SharpCompress.Compressors.Xz.XZStream(fileStream);
                reader = SharpCompress.Readers.ReaderFactory.OpenReader(xzStream);
            }
            else
            {
                reader = SharpCompress.Readers.ReaderFactory.OpenReader(fileStream);
            }

            using (reader)
            {
                while (reader.MoveToNextEntry())
                {
                    var entry = reader.Entry;
                    if (entry.IsDirectory)
                    {
                        continue;
                    }

                    string key = (entry.Key ?? string.Empty).Replace('\\', '/');
                    if (filters is { Length: > 0 } && !filters.Any(pattern => GlobMatch(pattern, key)))
                    {
                        continue;
                    }

                    string relative = StripLeadingComponents(key, stripComponents);
                    if (relative.Length == 0)
                    {
                        continue;
                    }

                    string target = Path.GetFullPath(Path.Combine(fullDestDir, relative.Replace('/', Path.DirectorySeparatorChar)));
                    StringComparison pathComparison = OperatingSystem.IsWindows()
                        ? StringComparison.OrdinalIgnoreCase
                        : StringComparison.Ordinal;
                    if (!target.StartsWith(fullDestDirWithSeparator, pathComparison))
                    {
                        throw new InvalidDataException($"Archive entry escapes extract directory: {key}");
                    }

                    Directory.CreateDirectory(Path.GetDirectoryName(target)!);

                    using var entryStream = reader.OpenEntryStream();
                    using var outStream = File.Create(target);
                    entryStream.CopyTo(outStream);
                }
            }
        }

        private static string StripLeadingComponents(string path, int count)
        {
            if (count <= 0)
            {
                return path;
            }
            string[] parts = path.Split('/');
            return count >= parts.Length ? string.Empty : string.Join('/', parts.Skip(count));
        }

        // glob: '**' は '/' を跨ぐ任意文字列、'*' は '/' を跨がない任意文字列、'?' は任意1文字。
        private static bool GlobMatch(string pattern, string path)
        {
            string regex = "^" + Regex.Escape(pattern)
                .Replace(@"\*\*", ".*")
                .Replace(@"\*", "[^/]*")
                .Replace(@"\?", ".") + "$";
            return Regex.IsMatch(path, regex, RegexOptions.IgnoreCase);
        }

        private static void WriteError(string message)
        {
            Console.ForegroundColor = ConsoleColor.Red;
            Console.Error.WriteLine(message);
            Console.ResetColor();
        }

        static async Task<int> Main(string[] args)
        {
            try
            {
                var manifestArgument = new Argument<string>("manifest");
                var platformOption = new Option<string>("--platform")
                {
                    Required = true
                };

                var installCommand = new Command("install", "Install from manifest")
                {
                    Arguments = { manifestArgument },
                    Options = { platformOption },
                };

                installCommand.SetAction(async parseResult =>
                {
                    try
                    {
                        string manifest = parseResult.GetRequiredValue(manifestArgument);
                        string platform = parseResult.GetRequiredValue(platformOption);
                        await InstallFilesFromManifest(manifest, platform, CancellationToken.None);
                        return 0;
                    }
                    catch (Exception ex) when (ex is not OperationCanceledException)
                    {
                        Console.Error.WriteLine();
                        WriteError("ZenDependencies failed.");
                        WriteError(ex.Message);
                        return 1;
                    }
                });

                var rootCommand = new RootCommand("コマンド全体の説明")
                {
                    Subcommands = { installCommand, ThirdpartyCommands.Create() }
                };

                ParseResult parseResult = rootCommand.Parse(args);
                return await parseResult.InvokeAsync();
            }
            catch (Exception ex) when (ex is not OperationCanceledException)
            {
                Console.Error.WriteLine();
                WriteError("ZenDependencies failed.");
                WriteError(ex.Message);
                return 1;
            }
        }
    }
}
