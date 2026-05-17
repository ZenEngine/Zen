#pragma once
#include <string>
#include <cstdint>

namespace ImageTest
{
    struct FlipResult
    {
        std::string testName;
        float meanError = 0.0f;
        float maxError = 0.0f;
        float percentileP95 = 0.0f;
        float threshold = 0.05f;
        bool passed = false;
        std::string referenceImage;
        std::string testImage;
        std::string diffImage;
        int32_t width = 0;
        int32_t height = 0;
    };

    // FLIP比較を実行し、結果を返す。
    // referenceImagePath: 参照画像パス (.png)
    // testImagePath: テスト画像パス (.png)
    // outputDir: 差分画像・JSONを保存するディレクトリ
    // testName: テスト識別名
    // threshold: 合否判定の閾値（デフォルト 0.05）
    FlipResult RunFlipCompare(
        const std::string& referenceImagePath,
        const std::string& testImagePath,
        const std::string& outputDir,
        const std::string& testName,
        float threshold = 0.05f);

    // FlipResultをJSONファイルとして保存する。
    bool SaveResultJson(const FlipResult& result, const std::string& outputPath);

} // namespace ImageTest
