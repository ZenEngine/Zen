#include "FlipCompare.h"
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>

namespace
{
    void PrintUsage(const char* programName)
    {
        std::cout << "使い方: " << programName << " [オプション]\n"
                  << "\n"
                  << "必須オプション:\n"
                  << "  --reference <path>   参照画像パス (.png)\n"
                  << "  --test <path>        テスト画像パス (.png)\n"
                  << "  --output <dir>       出力ディレクトリ\n"
                  << "  --name <name>        テスト名\n"
                  << "\n"
                  << "オプション:\n"
                  << "  --threshold <value>  合否判定の閾値 (デフォルト: 0.05)\n"
                  << "  --help               このヘルプを表示\n"
                  << "\n"
                  << "戻り値:\n"
                  << "  0: テスト合格\n"
                  << "  1: テスト不合格\n"
                  << "  2: 引数エラー\n"
                  << "  3: 実行エラー\n";
    }

    std::string GetArgValue(int32_t argc, char** argv, const std::string& flag)
    {
        for (int32_t i = 1; i < argc - 1; ++i)
        {
            if (std::string(argv[i]) == flag)
            {
                return std::string(argv[i + 1]);
            }
        }
        return "";
    }

    bool HasFlag(int32_t argc, char** argv, const std::string& flag)
    {
        for (int32_t i = 1; i < argc; ++i)
        {
            if (std::string(argv[i]) == flag)
            {
                return true;
            }
        }
        return false;
    }
} // namespace

int main(int argc, char** argv)
{
    if (HasFlag(argc, argv, "--help"))
    {
        PrintUsage(argv[0]);
        return EXIT_SUCCESS;
    }

    const std::string referencePath = GetArgValue(argc, argv, "--reference");
    const std::string testPath = GetArgValue(argc, argv, "--test");
    const std::string outputDir = GetArgValue(argc, argv, "--output");
    const std::string testName = GetArgValue(argc, argv, "--name");
    const std::string thresholdStr = GetArgValue(argc, argv, "--threshold");

    if (referencePath.empty() || testPath.empty() || outputDir.empty() || testName.empty())
    {
        std::cerr << "[FlipCompare] 必須オプションが不足しています。\n";
        PrintUsage(argv[0]);
        return 2;
    }

    float threshold = 0.05f;
    if (!thresholdStr.empty())
    {
        try
        {
            threshold = std::stof(thresholdStr);
        }
        catch (const std::exception& e)
        {
            std::cerr << "[FlipCompare] 閾値の解析に失敗しました: " << e.what() << "\n";
            return 2;
        }
    }

    std::cout << "[FlipCompare] テスト開始: " << testName << "\n"
              << "  参照画像: " << referencePath << "\n"
              << "  テスト画像: " << testPath << "\n"
              << "  出力ディレクトリ: " << outputDir << "\n"
              << "  閾値: " << threshold << "\n";

    const ImageTest::FlipResult result = ImageTest::RunFlipCompare(
        referencePath, testPath, outputDir, testName, threshold);

    const std::string jsonPath = (std::filesystem::path(outputDir) / (testName + "_result.json")).string();
    if (!ImageTest::SaveResultJson(result, jsonPath))
    {
        std::cerr << "[FlipCompare] 結果JSONの保存に失敗しました。\n";
        return 3;
    }

    std::cout << "[FlipCompare] 結果:\n"
              << "  平均誤差: " << result.meanError << "\n"
              << "  最大誤差: " << result.maxError << "\n"
              << "  95パーセンタイル: " << result.percentileP95 << "\n"
              << "  判定: " << (result.passed ? "合格 ✓" : "不合格 ✗") << "\n"
              << "  差分画像: " << result.diffImage << "\n"
              << "  結果JSON: " << jsonPath << "\n";

    return result.passed ? EXIT_SUCCESS : 1;
}
