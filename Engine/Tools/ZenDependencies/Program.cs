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
        // ネットワーク読み取りバッファ。80KB は小さすぎて反復/syscall が多かったため 1MiB に拡大。
        private const int DefaultDownloadBufferSize = 1 << 20;

        private static readonly HttpClient httpClient = CreateHttpClient();

        private static HttpClient CreateHttpClient()
        {
            var handler = new SocketsHttpHandler
            {
                // 接続確立だけ短く区切る（全体タイムアウトは無効化するので、ハングは接続段階かOSのTCPで切れる）。
                ConnectTimeout = TimeSpan.FromSeconds(30),
                PooledConnectionLifetime = TimeSpan.FromMinutes(2),
                AutomaticDecompression = System.Net.DecompressionMethods.None, // アーカイブは既に圧縮済み。二重展開のCPUを避ける
                AllowAutoRedirect = true,
                MaxAutomaticRedirections = 10,
                EnableMultipleHttp2Connections = true,
                // HTTP/2 のストリーム受信ウィンドウ既定値(64KB)は、GitHub CDN のような高RTT回線で
                // スループットを window/RTT に律速する（64KB / 60ms ≈ 1MB/s）。大きいアーカイブDLが
                // これで数十倍遅くなるため、ウィンドウを 16MB に拡大する（.NET 7+）。
                InitialHttp2StreamWindowSize = 16 * 1024 * 1024,
            };
            return new HttpClient(handler)
            {
                // 進捗付きストリーミングDL。大きいアーカイブが既定100sの全体タイムアウトで途中失敗→リトライするのを防ぐ。
                Timeout = Timeout.InfiniteTimeSpan,
            };
        }

        private async Task<string> DownloadFileAsync(string uri, string outputPath, string sha512, IProgress<DownloadProgress>? progress, CancellationToken cancellationToken) => await DownloadFileAsync(uri, outputPath, DefaultDownloadBufferSize, sha512, progress, cancellationToken);

        private async static Task<string> DownloadFileAsync(string uri, string outputPath, int bufferSize, string sha512, IProgress<DownloadProgress>? progress, CancellationToken cancellationToken)
        {
            if (!Uri.TryCreate(uri, UriKind.Absolute, out Uri? downloadUri) ||
                downloadUri.Scheme != Uri.UriSchemeHttps)
            {
                throw new InvalidDataException($"Package URL must use https: {uri}");
            }

            // SHA512 は 64バイト = 128桁の16進。空やプレースホルダ("REPLACE_WITH_...")を早期に弾く
            // ことで、検証なしのダウンロードを構造的に不可能にする。
            if (sha512 is null || sha512.Length != 128 || !IsHexString(sha512))
            {
                throw new InvalidDataException(
                    $"Package SHA512 must be a 128-character hex digest before download is allowed: {uri}\n  (got: '{sha512}')");
            }

            // private リポジトリの release 資産は匿名アクセスだと 404 になる。開発者が既に済ませている
            // ログイン(環境変数 → gh → git 資格情報)からトークンを解決して付与する（初回ホストが
            // github.com のときだけ。署名済みリダイレクト先には .NET が Authorization を引き継がないので
            // S3 等へ漏れない）。GitHub は User-Agent も要求する。
            string? gitHubToken = IsGitHubHost(downloadUri.Host) ? ResolveGitHubToken() : null;

            // GitHub のブラウザDL用 URL(github.com/.../releases/download/...)は private だと Bearer トークンでも
            // 404 になる(session cookie 前提)。トークンがある private 前提のときは、REST の releases API で
            // アセットを名前解決し、asset の API URL(api.github.com/.../releases/assets/{id})から取得する。
            string effectiveUrl = uri;
            bool acceptOctetStream = false;
            if (!string.IsNullOrEmpty(gitHubToken)
                && TryParseGitHubReleaseDownload(downloadUri, out string owner, out string repo, out string tag, out string assetName))
            {
                string? assetApiUrl = await ResolveGitHubAssetApiUrlAsync(owner, repo, tag, assetName, gitHubToken, cancellationToken);
                if (assetApiUrl != null)
                {
                    effectiveUrl = assetApiUrl;
                    acceptOctetStream = true; // asset の実体(バイナリ)を要求。JSON メタではなく本体を返させる
                }
            }

            using (var request = new HttpRequestMessage(HttpMethod.Get, effectiveUrl))
            {
                request.Headers.UserAgent.ParseAdd("ZenDependencies");
                if (!string.IsNullOrEmpty(gitHubToken))
                {
                    request.Headers.Authorization = new System.Net.Http.Headers.AuthenticationHeaderValue("Bearer", gitHubToken);
                }
                if (acceptOctetStream)
                {
                    request.Headers.Accept.ParseAdd("application/octet-stream");
                }

                using var response = await httpClient.SendAsync(request, HttpCompletionOption.ResponseHeadersRead, cancellationToken);
                if (!response.IsSuccessStatusCode)
                {
                    string hint = (response.StatusCode == System.Net.HttpStatusCode.NotFound && IsGitHubHost(downloadUri.Host) && string.IsNullOrEmpty(gitHubToken))
                        ? "\n  ※ private な GitHub リポジトリの可能性があります。次のいずれかで認証してください:\n" +
                          "     - `gh auth login` 済みにする（gh CLI があれば自動でトークンを再利用します）\n" +
                          "     - private リポジトリを git clone 済みなら Git Credential Manager の資格情報を自動再利用します\n" +
                          "     - CI なら GITHUB_TOKEN / GH_TOKEN 環境変数に PAT(repo 読み取り可)を設定\n" +
                          "     - もしくは release を public にする"
                        : "";
                    throw new HttpRequestException($"Download failed: {(int)response.StatusCode} {response.ReasonPhrase} for {uri}{hint}");
                }

                // リダイレクトで https → http にダウングレードされていないか最終URLを検証する。
                var finalUri = response.RequestMessage?.RequestUri;
                if (finalUri != null && finalUri.Scheme != Uri.UriSchemeHttps)
                {
                    throw new InvalidDataException($"Refusing non-https redirect target: {finalUri}");
                }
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
                            // 進捗は ~5回/秒に間引く。以前はチャンク毎(80KB)に Console.Write していて、
                            // 同期コンソール書き込み + ThreadPool への大量ポストが転送を律速していた。
                            long totalForProgress = hasContentSize ? contentSize!.Value : 0;
                            var progressTimer = System.Diagnostics.Stopwatch.StartNew();
                            long lastReportMs = -1000;
                            while ((bytesRead = await responseStream.ReadAsync(memory, cancellationToken).ConfigureAwait(false)) != 0)
                            {
                                await fileStream.WriteAsync(memory.Slice(0, bytesRead), cancellationToken).ConfigureAwait(false);
                                actualSHA512.TransformBlock(buffer, 0, bytesRead, null, 0);

                                downloadedBytes += bytesRead;
                                long nowMs = progressTimer.ElapsedMilliseconds;
                                if (progress != null && nowMs - lastReportMs >= 200)
                                {
                                    lastReportMs = nowMs;
                                    progress.Report(new DownloadProgress(0, 0, totalForProgress, downloadedBytes));
                                }
                            }
                            progress?.Report(new DownloadProgress(0, 0, totalForProgress, downloadedBytes)); // 最終値を必ず表示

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

        private static async Task InstallFilesFromManifest(string manifestFilePath, string platform, string[]? packageNames, CancellationToken token)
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
                double doneMb = p.completedByteCount / 1024.0 / 1024.0;
                if (p.totalByteCount > 0)
                {
                    double pct = 100.0 * p.completedByteCount / p.totalByteCount;
                    Console.Write($"\r  {doneMb:F1} / {p.totalByteCount / 1024.0 / 1024.0:F1} MB ({pct:F0}%)   ");
                }
                else
                {
                    Console.Write($"\r  {doneMb:F1} MB   ");
                }
            });

            // --package 指定があればその名前(大文字小文字無視)だけを処理する。不明な名前は typo として失敗させる。
            if (packageNames is { Length: > 0 })
            {
                var known = manifest.Packages.Select(p => p.Name).ToHashSet(StringComparer.OrdinalIgnoreCase);
                var unknown = packageNames.Where(n => !known.Contains(n)).ToArray();
                if (unknown.Length > 0)
                {
                    throw new InvalidOperationException(
                        $"Unknown package(s): {string.Join(", ", unknown)}\n  known: {string.Join(", ", known)}");
                }
            }

            foreach (var package in manifest.Packages)
            {
                if (packageNames is { Length: > 0 } && !packageNames.Contains(package.Name, StringComparer.OrdinalIgnoreCase))
                {
                    continue;
                }

                if (package.Entries.TryGetValue(platform, out var packageEntry))
                {
                    var extractPath = Path.Combine(manifestFileDir, packageEntry.ExtractTo);

                    Console.WriteLine($"Downloading: {packageEntry.Url}");
                    Directory.CreateDirectory(extractPath);
                    string filePath = await DownloadFileAsync(packageEntry.Url, extractPath, DefaultDownloadBufferSize, packageEntry.SHA512, progress, token);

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

            // 解凍爆弾対策: 展開後の総バイト数とエントリ数に上限を設ける。
            const long maxTotalExtractedBytes = 16L * 1024 * 1024 * 1024; // 16 GiB
            const int maxEntryCount = 200_000;
            long totalExtractedBytes = 0;
            int entryCount = 0;

            using (reader)
            {
                while (reader.MoveToNextEntry())
                {
                    var entry = reader.Entry;
                    if (entry.IsDirectory)
                    {
                        continue;
                    }

                    if (++entryCount > maxEntryCount)
                    {
                        throw new InvalidDataException($"Archive has too many entries (> {maxEntryCount}); refusing to extract.");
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
                    CopyCapped(entryStream, outStream, ref totalExtractedBytes, maxTotalExtractedBytes);
                }
            }
        }

        // 上限を超えたら途中で打ち切って例外を投げる、サイズ制限付きコピー（解凍爆弾対策）。
        private static void CopyCapped(Stream source, Stream destination, ref long runningTotal, long cap)
        {
            byte[] buffer = ArrayPool<byte>.Shared.Rent(81920);
            try
            {
                int read;
                while ((read = source.Read(buffer, 0, buffer.Length)) > 0)
                {
                    runningTotal += read;
                    if (runningTotal > cap)
                    {
                        throw new InvalidDataException(
                            $"Extracted data exceeds the maximum allowed size ({cap} bytes); refusing to continue (possible decompression bomb).");
                    }
                    destination.Write(buffer, 0, read);
                }
            }
            finally
            {
                ArrayPool<byte>.Shared.Return(buffer);
            }
        }

        // 開発者が既に済ませているログインから GitHub トークンを解決する（手動 PAT の配布不要）。
        // 優先度: 環境変数(CI) → gh CLI(`gh auth login` 済み、SSO 認可込み) → git 資格情報(GCM)。
        // いずれも見つからなければ null（＝匿名アクセス）。
        private static string? ResolveGitHubToken()
        {
            string? env = Environment.GetEnvironmentVariable("GITHUB_TOKEN") ?? Environment.GetEnvironmentVariable("GH_TOKEN");
            if (!string.IsNullOrWhiteSpace(env))
            {
                return env.Trim();
            }

            // gh CLI: `gh auth login` 済みなら（org の SSO 認可を含む）トークンをそのまま再利用できる。
            string? gh = TryRunProcess("gh", "auth token", stdin: null, timeoutMs: 15000)?.Trim();
            if (!string.IsNullOrWhiteSpace(gh))
            {
                return gh;
            }

            // git 資格情報: private リポジトリを clone 済みなら Git Credential Manager が github.com の
            // トークンを保持している。未キャッシュなら GCM がブラウザ(SSO)で認証を促す。ヘルパー未設定なら
            // 空応答で即戻るためハングしない（保険で timeout も設定）。
            string? credOut = TryRunProcess("git", "credential fill", stdin: "protocol=https\nhost=github.com\n\n", timeoutMs: 120000);
            if (credOut != null)
            {
                foreach (string line in credOut.Split('\n'))
                {
                    string trimmed = line.Trim();
                    if (trimmed.StartsWith("password=", StringComparison.Ordinal))
                    {
                        string pw = trimmed.Substring("password=".Length);
                        return string.IsNullOrWhiteSpace(pw) ? null : pw;
                    }
                }
            }

            return null;
        }

        // 外部プロセスを起動し標準出力を返す。exit!=0/未検出/timeout は null。stderr は継承（情報表示のため）。
        private static string? TryRunProcess(string fileName, string arguments, string? stdin, int timeoutMs)
        {
            try
            {
                var psi = new System.Diagnostics.ProcessStartInfo(fileName, arguments)
                {
                    RedirectStandardOutput = true,
                    RedirectStandardInput = stdin != null,
                    UseShellExecute = false,
                    CreateNoWindow = true,
                    // 既定の StandardInput エンコーディングは先頭に UTF-8 BOM を書き、`git credential fill` が
                    // 「missing protocol field」で失敗する。BOM 無し UTF-8 で書く。
                    StandardInputEncoding = stdin != null ? new System.Text.UTF8Encoding(encoderShouldEmitUTF8Identifier: false) : null,
                };
                using var proc = System.Diagnostics.Process.Start(psi);
                if (proc == null)
                {
                    return null;
                }

                var stdoutTask = proc.StandardOutput.ReadToEndAsync();
                if (stdin != null)
                {
                    proc.StandardInput.Write(stdin);
                    proc.StandardInput.Close();
                }

                if (!proc.WaitForExit(timeoutMs))
                {
                    try { proc.Kill(entireProcessTree: true); } catch { /* best effort */ }
                    return null;
                }

                string output = stdoutTask.GetAwaiter().GetResult();
                return proc.ExitCode == 0 ? output : null;
            }
            catch
            {
                // 実行ファイルが無い（gh 未インストール等）場合も含め、失敗は「トークン無し」として扱う。
                return null;
            }
        }

        // 初回リクエスト先が GitHub 本体か（トークンを付けてよいホストか）。
        // *.githubusercontent.com などのリダイレクト先には付けない（トークン漏洩防止）。
        private static bool IsGitHubHost(string host) =>
            host.Equals("github.com", StringComparison.OrdinalIgnoreCase) ||
            host.Equals("api.github.com", StringComparison.OrdinalIgnoreCase);

        // github.com/{owner}/{repo}/releases/download/{tag}/{asset} を分解する。
        private static bool TryParseGitHubReleaseDownload(Uri uri, out string owner, out string repo, out string tag, out string assetName)
        {
            owner = repo = tag = assetName = string.Empty;
            if (!uri.Host.Equals("github.com", StringComparison.OrdinalIgnoreCase))
            {
                return false;
            }
            string[] seg = uri.AbsolutePath.Trim('/').Split('/');
            if (seg.Length >= 6 && seg[2] == "releases" && seg[3] == "download")
            {
                owner = Uri.UnescapeDataString(seg[0]);
                repo = Uri.UnescapeDataString(seg[1]);
                tag = Uri.UnescapeDataString(seg[4]);
                assetName = Uri.UnescapeDataString(string.Join('/', seg.Skip(5)));
                return true;
            }
            return false;
        }

        // REST の releases API で tag のリリースを引き、名前一致するアセットの API URL
        // (api.github.com/.../releases/assets/{id})を返す。private リリースはこの URL からのみ
        // トークンでバイナリを取得できる(ブラウザDL用 URL では 404)。見つからなければ null。
        private static async Task<string?> ResolveGitHubAssetApiUrlAsync(
            string owner, string repo, string tag, string assetName, string token, CancellationToken cancellationToken)
        {
            string tagsApi = $"https://api.github.com/repos/{owner}/{repo}/releases/tags/{Uri.EscapeDataString(tag)}";
            using var request = new HttpRequestMessage(HttpMethod.Get, tagsApi);
            request.Headers.UserAgent.ParseAdd("ZenDependencies");
            request.Headers.Authorization = new System.Net.Http.Headers.AuthenticationHeaderValue("Bearer", token);
            request.Headers.Accept.ParseAdd("application/vnd.github+json");

            using var response = await httpClient.SendAsync(request, HttpCompletionOption.ResponseContentRead, cancellationToken);
            if (!response.IsSuccessStatusCode)
            {
                return null;
            }
            await using var stream = await response.Content.ReadAsStreamAsync(cancellationToken);
            using var doc = await JsonDocument.ParseAsync(stream, cancellationToken: cancellationToken);
            if (doc.RootElement.TryGetProperty("assets", out JsonElement assets) && assets.ValueKind == JsonValueKind.Array)
            {
                foreach (JsonElement asset in assets.EnumerateArray())
                {
                    if (asset.TryGetProperty("name", out JsonElement name)
                        && string.Equals(name.GetString(), assetName, StringComparison.Ordinal)
                        && asset.TryGetProperty("url", out JsonElement apiUrl))
                    {
                        return apiUrl.GetString();
                    }
                }
            }
            return null;
        }

        // 文字列が16進数字のみで構成されているか。
        private static bool IsHexString(string value)
        {
            foreach (char c in value)
            {
                bool isHex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
                if (!isHex)
                {
                    return false;
                }
            }
            return true;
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

                var packageOption = new Option<string[]>("--package")
                {
                    Description = "Install only these package names (default: all packages in the manifest)",
                    AllowMultipleArgumentsPerToken = true,
                };

                var installCommand = new Command("install", "Install from manifest")
                {
                    Arguments = { manifestArgument },
                    Options = { platformOption, packageOption },
                };

                installCommand.SetAction(async parseResult =>
                {
                    try
                    {
                        string manifest = parseResult.GetRequiredValue(manifestArgument);
                        string platform = parseResult.GetRequiredValue(platformOption);
                        string[]? packages = parseResult.GetValue(packageOption);
                        await InstallFilesFromManifest(manifest, platform, packages, CancellationToken.None);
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
