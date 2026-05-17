using System.CommandLine;
using System.Diagnostics;
using System.Net.Http.Headers;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;

var referenceDirOption = new Option<DirectoryInfo>("--reference-dir")
{
    Description = "参照画像ディレクトリ",
    Required = true,
};
var testDirOption = new Option<DirectoryInfo>("--test-dir")
{
    Description = "テスト画像ディレクトリ",
    Required = true,
};
var outputDirOption = new Option<DirectoryInfo>("--output-dir")
{
    Description = "出力ディレクトリ",
    Required = true,
};
var flipCompareBuildOption = new Option<DirectoryInfo>("--flip-compare-build")
{
    Description = "flip_compare ビルドディレクトリ",
    Required = true,
};
var thresholdOption = new Option<double>("--threshold")
{
    Description = "合否閾値",
    DefaultValueFactory = _ => 0.05,
};
var serverUrlOption = new Option<string>("--server-url")
{
    Description = "結果アップロード先URL",
    DefaultValueFactory = _ => string.Empty,
};
var runIdOption = new Option<string>("--run-id") { DefaultValueFactory = _ => string.Empty };
var prNumberOption = new Option<string>("--pr-number") { DefaultValueFactory = _ => string.Empty };
var commitShaOption = new Option<string>("--commit-sha") { DefaultValueFactory = _ => string.Empty };
var branchOption = new Option<string>("--branch") { DefaultValueFactory = _ => string.Empty };
var repoOption = new Option<string>("--repo") { DefaultValueFactory = _ => string.Empty };
var vcsProviderOption = new Option<string>("--vcs-provider") { DefaultValueFactory = _ => string.Empty };

var summaryFileOption = new Option<FileInfo>("--summary-file")
{
    Description = "summary.json のパス",
    Required = true,
};
var uploadOutputDirOption = new Option<DirectoryInfo>("--output-dir")
{
    Description = "結果ディレクトリ",
    Required = true,
};
var filterOption = new Option<string>("--filter")
{
    Description = "更新するテスト名フィルター（空の場合は全件更新）",
    DefaultValueFactory = _ => string.Empty,
};
var dryRunOption = new Option<bool>("--dry-run")
{
    Description = "実際にはコピーせず、対象ファイルのみ表示する",
    DefaultValueFactory = _ => false,
};

var rootCommand = new RootCommand("ImageTest CLI");

var runCommand = new Command("run", "画像比較を実行して summary.json を出力");
runCommand.Add(referenceDirOption);
runCommand.Add(testDirOption);
runCommand.Add(outputDirOption);
runCommand.Add(flipCompareBuildOption);
runCommand.Add(thresholdOption);
runCommand.Add(serverUrlOption);
runCommand.Add(runIdOption);
runCommand.Add(prNumberOption);
runCommand.Add(commitShaOption);
runCommand.Add(branchOption);
runCommand.Add(repoOption);
runCommand.Add(vcsProviderOption);
runCommand.SetAction(async (parseResult, cancellationToken) =>
{
    var referenceDir = parseResult.GetRequiredValue(referenceDirOption);
    var testDir = parseResult.GetRequiredValue(testDirOption);
    var outputDir = parseResult.GetRequiredValue(outputDirOption);
    var flipCompareBuild = parseResult.GetRequiredValue(flipCompareBuildOption);
    var threshold = parseResult.GetValue(thresholdOption);

    if (!referenceDir.Exists)
    {
        Console.Error.WriteLine($"エラー: 参照ディレクトリが存在しません: {referenceDir.FullName}");
        return 1;
    }

    if (!testDir.Exists)
    {
        Console.Error.WriteLine($"エラー: テストディレクトリが存在しません: {testDir.FullName}");
        return 1;
    }

    var flipComparePath = FindFlipCompare(flipCompareBuild.FullName);
    if (string.IsNullOrEmpty(flipComparePath))
    {
        Console.Error.WriteLine($"エラー: flip_compareが見つかりません。ビルドディレクトリ: {flipCompareBuild.FullName}");
        return 1;
    }

    Console.WriteLine($"flip_compare: {flipComparePath}");

    var pairs = CollectTestPairs(referenceDir.FullName, testDir.FullName);
    if (pairs.Count == 0)
    {
        Console.Error.WriteLine("警告: テストペアが見つかりませんでした。");
        return 0;
    }

    Console.WriteLine($"\n{pairs.Count}件のテストを実行します。");

    var results = new List<Dictionary<string, object?>>();
    foreach (var pair in pairs)
    {
        cancellationToken.ThrowIfCancellationRequested();

        Console.WriteLine($"\n[{pair.TestName}] 実行中...");
        var testOutputDir = Path.Combine(outputDir.FullName, pair.TestName.Replace('/', Path.DirectorySeparatorChar));
        Directory.CreateDirectory(testOutputDir);
        var result = RunSingleTest(flipComparePath, pair.ReferencePath, pair.TestPath, testOutputDir, pair.TestName, threshold);
        results.Add(result);
    }

    var passedCount = results.Count(r => GetBool(r, "passed"));
    var failedCount = results.Count - passedCount;
    var allPassed = failedCount == 0;

    var runId = ResolveRunId(parseResult.GetValue(runIdOption) ?? string.Empty);
    var vcsProvider = DetectVcsProvider(parseResult.GetValue(vcsProviderOption) ?? string.Empty);
    var summary = new Dictionary<string, object?>
    {
        ["run_id"] = runId,
        ["pr_number"] = ResolveString(parseResult.GetValue(prNumberOption), "PR_NUMBER"),
        ["commit_sha"] = ResolveString(parseResult.GetValue(commitShaOption), "GITHUB_SHA"),
        ["branch"] = ResolveString(parseResult.GetValue(branchOption), "GITHUB_HEAD_REF"),
        ["repo"] = ResolveString(parseResult.GetValue(repoOption), "GITHUB_REPOSITORY"),
        ["vcs_provider"] = vcsProvider,
        ["total"] = results.Count,
        ["passed"] = passedCount,
        ["failed"] = failedCount,
        ["all_passed"] = allPassed,
        ["results"] = results,
    };

    Directory.CreateDirectory(outputDir.FullName);
    var summaryPath = Path.Combine(outputDir.FullName, "summary.json");
    var summaryJson = JsonSerializer.Serialize(summary, new JsonSerializerOptions { WriteIndented = true });
    await File.WriteAllTextAsync(summaryPath, summaryJson, Encoding.UTF8, cancellationToken);

    Console.WriteLine("\n=== テスト結果サマリー ===");
    Console.WriteLine($"合計: {results.Count}, 合格: {passedCount}, 不合格: {failedCount}");
    foreach (var result in results)
    {
        var status = GetBool(result, "passed") ? "✓ 合格" : "✗ 不合格";
        var meanError = GetDouble(result, "mean_error");
        Console.WriteLine($"  {status}: {GetString(result, "test_name")} (mean={meanError:F4})");
    }

    Console.WriteLine($"\nサマリーJSON: {summaryPath}");

    var serverUrl = parseResult.GetValue(serverUrlOption) ?? string.Empty;
    if (!string.IsNullOrWhiteSpace(serverUrl))
    {
        Console.WriteLine($"\n結果をサーバーにアップロード中: {serverUrl}");
        await UploadResultsAsync(serverUrl, summaryPath, outputDir.FullName, cancellationToken);
        Console.WriteLine($"  レビューURL: {serverUrl.TrimEnd('/')}/results/{runId}");
    }
    else
    {
        Console.WriteLine("\nFLIP_SERVER_URL が設定されていないため、アップロードをスキップします。");
    }

    return allPassed ? 0 : 1;
});

var uploadCommand = new Command("upload", "既存の summary.json をサーバーへアップロード");
uploadCommand.Add(summaryFileOption);
uploadCommand.Add(uploadOutputDirOption);
uploadCommand.Add(serverUrlOption);
uploadCommand.SetAction(async (parseResult, cancellationToken) =>
{
    var summaryFile = parseResult.GetRequiredValue(summaryFileOption);
    var outputDir = parseResult.GetRequiredValue(uploadOutputDirOption);
    var serverUrl = parseResult.GetValue(serverUrlOption) ?? string.Empty;

    if (string.IsNullOrWhiteSpace(serverUrl))
    {
        Console.Error.WriteLine("エラー: --server-url は必須です。");
        return 1;
    }

    if (!summaryFile.Exists)
    {
        Console.Error.WriteLine($"エラー: summary.json が見つかりません: {summaryFile.FullName}");
        return 1;
    }

    await UploadResultsAsync(serverUrl, summaryFile.FullName, outputDir.FullName, cancellationToken);
    return 0;
});

var promoteReferenceCommand = new Command("promote-reference", "テスト画像を参照画像（ゴールデン）として登録");
promoteReferenceCommand.Add(testDirOption);
promoteReferenceCommand.Add(referenceDirOption);
promoteReferenceCommand.Add(filterOption);
promoteReferenceCommand.Add(dryRunOption);
promoteReferenceCommand.SetAction(async (parseResult, cancellationToken) =>
{
    var testDir = parseResult.GetRequiredValue(testDirOption);
    var referenceDir = parseResult.GetRequiredValue(referenceDirOption);
    var filter = parseResult.GetValue(filterOption) ?? string.Empty;
    var dryRun = parseResult.GetValue(dryRunOption);

    if (!testDir.Exists)
    {
        Console.Error.WriteLine($"エラー: テストディレクトリが存在しません: {testDir.FullName}");
        return 1;
    }

    var updated = 0;
    var skipped = 0;
    foreach (var testFile in Directory.EnumerateFiles(testDir.FullName, "*.png", SearchOption.AllDirectories).OrderBy(path => path, StringComparer.OrdinalIgnoreCase))
    {
        cancellationToken.ThrowIfCancellationRequested();

        var relative = Path.GetRelativePath(testDir.FullName, testFile);
        var testName = Path.ChangeExtension(relative, null)?.Replace('\\', '/') ?? string.Empty;
        if (!string.IsNullOrWhiteSpace(filter) && !testName.Contains(filter, StringComparison.Ordinal))
        {
            skipped += 1;
            continue;
        }

        Console.WriteLine($"  {(dryRun ? "[DRY-RUN] " : string.Empty)}更新: {relative}");
        if (!dryRun)
        {
            var destination = Path.Combine(referenceDir.FullName, relative);
            var destinationDir = Path.GetDirectoryName(destination);
            if (!string.IsNullOrWhiteSpace(destinationDir))
            {
                Directory.CreateDirectory(destinationDir);
            }

            File.Copy(testFile, destination, true);
        }

        updated += 1;
    }

    Console.WriteLine($"\n更新: {updated}件, スキップ: {skipped}件");
    if (dryRun)
    {
        Console.WriteLine("（DRY-RUN モード: ファイルは変更されていません）");
    }

    await Task.CompletedTask;
    return 0;
});

rootCommand.Add(runCommand);
rootCommand.Add(uploadCommand);
rootCommand.Add(promoteReferenceCommand);

var parse = rootCommand.Parse(args);
return await parse.InvokeAsync();

static string FindFlipCompare(string buildDir)
{
    var candidates = new[]
    {
        Path.Combine(buildDir, "flip_compare", "flip_compare"),
        Path.Combine(buildDir, "flip_compare", "flip_compare.exe"),
        Path.Combine(buildDir, "flip_compare"),
        Path.Combine(buildDir, "flip_compare.exe"),
        Path.Combine(buildDir, "Release", "flip_compare.exe"),
        Path.Combine(buildDir, "Debug", "flip_compare.exe"),
    };

    return candidates.FirstOrDefault(File.Exists) ?? string.Empty;
}

static List<(string TestName, string ReferencePath, string TestPath)> CollectTestPairs(string referenceDir, string testDir)
{
    var pairs = new List<(string TestName, string ReferencePath, string TestPath)>();
    var referenceFiles = Directory
        .EnumerateFiles(referenceDir, "*.png", SearchOption.AllDirectories)
        .OrderBy(path => path, StringComparer.OrdinalIgnoreCase);

    foreach (var referencePath in referenceFiles)
    {
        var relative = Path.GetRelativePath(referenceDir, referencePath);
        var testPath = Path.Combine(testDir, relative);
        if (!File.Exists(testPath))
        {
            Console.Error.WriteLine($"  警告: テスト画像が見つかりません: {testPath}");
            continue;
        }

        var testName = Path.ChangeExtension(relative, null)!.Replace('\\', '/');
        pairs.Add((testName, referencePath, testPath));
    }

    return pairs;
}

static Dictionary<string, object?> RunSingleTest(
    string flipComparePath,
    string referencePath,
    string testPath,
    string outputDir,
    string testName,
    double threshold)
{
    var arguments =
        $"--reference \"{referencePath}\" --test \"{testPath}\" --output \"{outputDir}\" --name \"{testName}\" --threshold {threshold}";
    Console.WriteLine($"  実行: {flipComparePath} {arguments}");

    var process = new Process
    {
        StartInfo = new ProcessStartInfo
        {
            FileName = flipComparePath,
            Arguments = arguments,
            RedirectStandardOutput = true,
            RedirectStandardError = true,
            UseShellExecute = false,
        },
    };

    process.Start();
    var stdout = process.StandardOutput.ReadToEnd();
    var stderr = process.StandardError.ReadToEnd();
    process.WaitForExit();

    if (!string.IsNullOrWhiteSpace(stdout))
    {
        Console.WriteLine(stdout);
    }

    if (!string.IsNullOrWhiteSpace(stderr))
    {
        Console.Error.WriteLine(stderr);
    }

    var expectedJsonPath = Path.Combine(outputDir, $"{testName}_result.json");
    var jsonPath = File.Exists(expectedJsonPath)
        ? expectedJsonPath
        : Directory.EnumerateFiles(outputDir, "*_result.json", SearchOption.AllDirectories).FirstOrDefault() ?? string.Empty;

    if (!string.IsNullOrWhiteSpace(jsonPath))
    {
        var node = JsonNode.Parse(File.ReadAllText(jsonPath));
        if (node is JsonObject jsonObject)
        {
            return jsonObject.ToDictionary(entry => entry.Key, entry => entry.Value?.Deserialize<object>());
        }
    }

    return new Dictionary<string, object?>
    {
        ["test_name"] = testName,
        ["mean_error"] = 1.0,
        ["max_error"] = 1.0,
        ["percentile_p95"] = 1.0,
        ["threshold"] = threshold,
        ["passed"] = false,
        ["reference_image"] = referencePath,
        ["test_image"] = testPath,
        ["diff_image"] = string.Empty,
        ["width"] = 0,
        ["height"] = 0,
        ["error"] = $"flip_compareが失敗しました (終了コード: {process.ExitCode})",
    };
}

static async Task UploadResultsAsync(string serverUrl, string summaryPath, string outputDir, CancellationToken cancellationToken)
{
    var normalizedServerUrl = serverUrl.TrimEnd('/');
    var summary = JsonNode.Parse(await File.ReadAllTextAsync(summaryPath, Encoding.UTF8, cancellationToken));
    if (summary is not JsonObject summaryObject)
    {
        Console.Error.WriteLine("  警告: summary.json の読み込みに失敗しました。");
        return;
    }

    var payload = ConvertKeysToCamel(summaryObject);

    try
    {
        using var client = new HttpClient { Timeout = TimeSpan.FromSeconds(30) };
        var request = new StringContent(payload.ToJsonString(), Encoding.UTF8, "application/json");
        var response = await client.PostAsync($"{normalizedServerUrl}/api/results/upload", request, cancellationToken);
        var responseBody = await response.Content.ReadAsStringAsync(cancellationToken);
        if (!response.IsSuccessStatusCode)
        {
            Console.Error.WriteLine($"  警告: サマリーアップロードに失敗しました: {response.StatusCode} {responseBody}");
            return;
        }

        Console.WriteLine($"  サーバーレスポンス: {responseBody}");

        var runId = summaryObject["run_id"]?.GetValue<string>() ?? string.Empty;
        if (summaryObject["results"] is JsonArray results)
        {
            foreach (var item in results.OfType<JsonObject>())
            {
                var testName = item["test_name"]?.GetValue<string>() ?? string.Empty;
                await UploadImageAsync(client, normalizedServerUrl, runId, testName, "diff", ResolvePath(outputDir, item["diff_image"]?.GetValue<string>()), cancellationToken);
                await UploadImageAsync(client, normalizedServerUrl, runId, testName, "reference", ResolvePath(outputDir, item["reference_image"]?.GetValue<string>()), cancellationToken);
                await UploadImageAsync(client, normalizedServerUrl, runId, testName, "test", ResolvePath(outputDir, item["test_image"]?.GetValue<string>()), cancellationToken);
            }
        }
    }
    catch (Exception ex)
    {
        Console.Error.WriteLine($"  警告: サーバーへのアップロードに失敗しました: {ex.Message}");
    }
}

static async Task UploadImageAsync(HttpClient client, string serverUrl, string runId, string testName, string kind, string imagePath, CancellationToken cancellationToken)
{
    if (string.IsNullOrWhiteSpace(imagePath) || !File.Exists(imagePath))
    {
        return;
    }

    var encodedRunId = Uri.EscapeDataString(runId);
    var encodedTestName = Uri.EscapeDataString(testName);
    var encodedKind = Uri.EscapeDataString(kind);
    var uri = $"{serverUrl}/api/results/{encodedRunId}/image?testName={encodedTestName}&kind={encodedKind}";

    try
    {
        await using var stream = File.OpenRead(imagePath);
        using var content = new StreamContent(stream);
        content.Headers.ContentType = new MediaTypeHeaderValue("image/png");
        var response = await client.PostAsync(uri, content, cancellationToken);
        if (!response.IsSuccessStatusCode)
        {
            Console.Error.WriteLine($"  警告: 画像アップロードに失敗しました ({testName}/{kind}): {response.StatusCode}");
        }
    }
    catch (Exception ex)
    {
        Console.Error.WriteLine($"  警告: 画像アップロードに失敗しました ({testName}/{kind}): {ex.Message}");
    }
}

static string ResolvePath(string outputDir, string? imagePath)
{
    if (string.IsNullOrWhiteSpace(imagePath))
    {
        return string.Empty;
    }

    if (Path.IsPathRooted(imagePath))
    {
        return imagePath;
    }

    return Path.Combine(outputDir, imagePath);
}

static JsonNode ConvertKeysToCamel(JsonNode? node)
{
    var keyMap = new Dictionary<string, string>(StringComparer.Ordinal)
    {
        ["run_id"] = "runId",
        ["pr_number"] = "prNumber",
        ["commit_sha"] = "commitSha",
        ["vcs_provider"] = "vcsProvider",
        ["all_passed"] = "allPassed",
        ["test_name"] = "testName",
        ["mean_error"] = "meanError",
        ["max_error"] = "maxError",
        ["percentile_p95"] = "percentileP95",
    };

    if (node is JsonObject jsonObject)
    {
        var converted = new JsonObject();
        foreach (var kvp in jsonObject)
        {
            var key = keyMap.TryGetValue(kvp.Key, out var mapped) ? mapped : kvp.Key;
            converted[key] = ConvertKeysToCamel(kvp.Value);
        }

        return converted;
    }

    if (node is JsonArray jsonArray)
    {
        var converted = new JsonArray();
        foreach (var item in jsonArray)
        {
            converted.Add(ConvertKeysToCamel(item));
        }

        return converted;
    }

    return node?.DeepClone() ?? JsonValue.Create((string?)null)!;
}

static bool GetBool(Dictionary<string, object?> dict, string key)
{
    if (!dict.TryGetValue(key, out var value) || value is null)
    {
        return false;
    }

    return value switch
    {
        bool typed => typed,
        JsonElement element when element.ValueKind == JsonValueKind.True => true,
        JsonElement element when element.ValueKind == JsonValueKind.False => false,
        string text when bool.TryParse(text, out var parsed) => parsed,
        _ => false,
    };
}

static double GetDouble(Dictionary<string, object?> dict, string key)
{
    if (!dict.TryGetValue(key, out var value) || value is null)
    {
        return 0.0;
    }

    return value switch
    {
        double typed => typed,
        float typed => typed,
        decimal typed => (double)typed,
        int typed => typed,
        long typed => typed,
        JsonElement element when element.ValueKind == JsonValueKind.Number && element.TryGetDouble(out var parsed) => parsed,
        string text when double.TryParse(text, out var parsed) => parsed,
        _ => 0.0,
    };
}

static string GetString(Dictionary<string, object?> dict, string key)
{
    if (!dict.TryGetValue(key, out var value) || value is null)
    {
        return string.Empty;
    }

    return value switch
    {
        string typed => typed,
        JsonElement element when element.ValueKind == JsonValueKind.String => element.GetString() ?? string.Empty,
        _ => value.ToString() ?? string.Empty,
    };
}

static string ResolveRunId(string runId)
{
    if (!string.IsNullOrWhiteSpace(runId))
    {
        return runId;
    }

    var githubRunId = Environment.GetEnvironmentVariable("GITHUB_RUN_ID");
    if (!string.IsNullOrWhiteSpace(githubRunId))
    {
        return githubRunId;
    }

    var ciPipelineId = Environment.GetEnvironmentVariable("CI_PIPELINE_ID");
    if (!string.IsNullOrWhiteSpace(ciPipelineId))
    {
        return ciPipelineId;
    }

    return "local";
}

static string ResolveString(string? input, string envName)
{
    if (!string.IsNullOrWhiteSpace(input))
    {
        return input;
    }

    return Environment.GetEnvironmentVariable(envName) ?? string.Empty;
}

static string DetectVcsProvider(string input)
{
    if (!string.IsNullOrWhiteSpace(input))
    {
        return input.ToLowerInvariant();
    }

    return string.Equals(Environment.GetEnvironmentVariable("GITLAB_CI"), "true", StringComparison.OrdinalIgnoreCase)
        ? "gitlab"
        : "github";
}
