#include "FlipCompare.h"

// FLIP ヘッダーオンリーライブラリ
#include <FLIP.h>

// 画像読み込み・保存ライブラリ
#define STB_IMAGE_IMPLEMENTATION
#include <stb_image.h>
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <numeric>
#include <sstream>
#include <vector>

namespace ImageTest
{
    namespace
    {
        // stb_imageでLDR画像を読み込み、float [0,1] RGB配列に変換する。
        bool LoadLdrImageAsFloat(const std::string& path, int32_t& width, int32_t& height, std::vector<float>& pixels)
        {
            int32_t bpp = 0;
            unsigned char* data = stbi_load(path.c_str(), &width, &height, &bpp, 3);
            if (data == nullptr)
            {
                std::cerr << "[FlipCompare] 画像読み込みエラー: " << path << "\n";
                return false;
            }

            const int32_t pixelCount = width * height * 3;
            pixels.resize(static_cast<size_t>(pixelCount));
            for (int32_t i = 0; i < pixelCount; ++i)
            {
                pixels[static_cast<size_t>(i)] = static_cast<float>(data[i]) / 255.0f;
            }
            stbi_image_free(data);
            return true;
        }

        // float [0,1] エラーマップをマグマカラーマップでPNG保存する。
        // FLIP::image からマグママップ適用済みのRGBデータを取得して保存。
        bool SaveErrorMapAsPng(const FLIP::image<FLIP::color3>& magmaMap, const std::string& path)
        {
            const int32_t w = static_cast<int32_t>(magmaMap.getWidth());
            const int32_t h = static_cast<int32_t>(magmaMap.getHeight());
            std::vector<uint8_t> rgb(static_cast<size_t>(w * h * 3));

            for (int32_t y = 0; y < h; ++y)
            {
                for (int32_t x = 0; x < w; ++x)
                {
                    const FLIP::color3 c = magmaMap.get(x, y);
                    const size_t idx = static_cast<size_t>((y * w + x) * 3);
                    rgb[idx + 0] = static_cast<uint8_t>(std::clamp(c.r, 0.0f, 1.0f) * 255.0f);
                    rgb[idx + 1] = static_cast<uint8_t>(std::clamp(c.g, 0.0f, 1.0f) * 255.0f);
                    rgb[idx + 2] = static_cast<uint8_t>(std::clamp(c.b, 0.0f, 1.0f) * 255.0f);
                }
            }
            return stbi_write_png(path.c_str(), w, h, 3, rgb.data(), w * 3) != 0;
        }

        // float [0,1] スカラーマップの統計値（mean, max, p95）を計算する。
        void ComputeStats(const FLIP::image<float>& errorMap, float& meanError, float& maxError, float& percentileP95)
        {
            const int32_t w = static_cast<int32_t>(errorMap.getWidth());
            const int32_t h = static_cast<int32_t>(errorMap.getHeight());
            std::vector<float> values;
            values.reserve(static_cast<size_t>(w * h));

            for (int32_t y = 0; y < h; ++y)
            {
                for (int32_t x = 0; x < w; ++x)
                {
                    values.push_back(errorMap.get(x, y));
                }
            }

            if (values.empty())
            {
                meanError = 0.0f;
                maxError = 0.0f;
                percentileP95 = 0.0f;
                return;
            }

            const double sum = std::accumulate(values.begin(), values.end(), 0.0);
            meanError = static_cast<float>(sum / static_cast<double>(values.size()));
            maxError = *std::max_element(values.begin(), values.end());

            std::sort(values.begin(), values.end());
            const size_t p95Idx = static_cast<size_t>(std::ceil(0.95 * static_cast<double>(values.size()))) - 1u;
            percentileP95 = values[p95Idx];
        }
    } // namespace

    FlipResult RunFlipCompare(
        const std::string& referenceImagePath,
        const std::string& testImagePath,
        const std::string& outputDir,
        const std::string& testName,
        float threshold)
    {
        FlipResult result;
        result.testName = testName;
        result.threshold = threshold;
        result.referenceImage = referenceImagePath;
        result.testImage = testImagePath;

        // 出力ディレクトリ作成
        std::filesystem::create_directories(outputDir);

        // 参照画像を読み込む
        int32_t refW = 0;
        int32_t refH = 0;
        std::vector<float> refPixels;
        if (!LoadLdrImageAsFloat(referenceImagePath, refW, refH, refPixels))
        {
            std::cerr << "[FlipCompare] 参照画像の読み込みに失敗しました。\n";
            result.passed = false;
            return result;
        }

        // テスト画像を読み込む
        int32_t testW = 0;
        int32_t testH = 0;
        std::vector<float> testPixels;
        if (!LoadLdrImageAsFloat(testImagePath, testW, testH, testPixels))
        {
            std::cerr << "[FlipCompare] テスト画像の読み込みに失敗しました。\n";
            result.passed = false;
            return result;
        }

        if (refW != testW || refH != testH)
        {
            std::cerr << "[FlipCompare] 画像サイズが一致しません。"
                      << "参照: " << refW << "x" << refH
                      << ", テスト: " << testW << "x" << testH << "\n";
            result.passed = false;
            return result;
        }

        result.width = refW;
        result.height = refH;

        // FLIP::image に変換
        FLIP::image<FLIP::color3> referenceImage(refW, refH);
        FLIP::image<FLIP::color3> testImage(testW, testH);

        for (int32_t y = 0; y < refH; ++y)
        {
            for (int32_t x = 0; x < refW; ++x)
            {
                const size_t idx = static_cast<size_t>((y * refW + x) * 3);
                referenceImage.set(x, y, FLIP::color3(refPixels[idx], refPixels[idx + 1], refPixels[idx + 2]));
                testImage.set(x, y, FLIP::color3(testPixels[idx], testPixels[idx + 1], testPixels[idx + 2]));
            }
        }

        // FLIP評価を実行
        FLIP::Parameters params;
        FLIP::image<float> errorMap(refW, refH, 0.0f);
        FLIP::image<float> exposureMap(refW, refH, 0.0f);

        FLIP::evaluate(false, params, referenceImage, testImage, errorMap, exposureMap);

        // 統計値を計算
        ComputeStats(errorMap, result.meanError, result.maxError, result.percentileP95);

        result.passed = (result.meanError <= threshold);

        // マグマカラーマップを適用した差分画像を生成
        FLIP::image<FLIP::color3> magmaMap(refW, refH);
        for (int32_t y = 0; y < refH; ++y)
        {
            for (int32_t x = 0; x < refW; ++x)
            {
                const float e = errorMap.get(x, y);
                magmaMap.set(x, y, FLIP::magmaMap(e));
            }
        }

        // 差分画像を保存
        const std::string diffImageName = testName + "_flip.png";
        result.diffImage = (std::filesystem::path(outputDir) / diffImageName).string();
        if (!SaveErrorMapAsPng(magmaMap, result.diffImage))
        {
            std::cerr << "[FlipCompare] 差分画像の保存に失敗しました: " << result.diffImage << "\n";
        }

        return result;
    }

    bool SaveResultJson(const FlipResult& result, const std::string& outputPath)
    {
        std::ofstream ofs(outputPath);
        if (!ofs.is_open())
        {
            std::cerr << "[FlipCompare] JSONファイルのオープンに失敗しました: " << outputPath << "\n";
            return false;
        }

        // 手動でJSONを組み立てる（外部ライブラリ不使用）
        auto escape = [](const std::string& s) -> std::string
        {
            std::string out;
            for (const char c : s)
            {
                if (c == '\\') { out += "\\\\"; }
                else if (c == '"') { out += "\\\""; }
                else { out += c; }
            }
            return out;
        };

        auto boolStr = [](bool v) -> const char* { return v ? "true" : "false"; };

        ofs << "{\n"
            << "  \"test_name\": \"" << escape(result.testName) << "\",\n"
            << "  \"mean_error\": " << result.meanError << ",\n"
            << "  \"max_error\": " << result.maxError << ",\n"
            << "  \"percentile_p95\": " << result.percentileP95 << ",\n"
            << "  \"threshold\": " << result.threshold << ",\n"
            << "  \"passed\": " << boolStr(result.passed) << ",\n"
            << "  \"width\": " << result.width << ",\n"
            << "  \"height\": " << result.height << ",\n"
            << "  \"reference_image\": \"" << escape(result.referenceImage) << "\",\n"
            << "  \"test_image\": \"" << escape(result.testImage) << "\",\n"
            << "  \"diff_image\": \"" << escape(result.diffImage) << "\"\n"
            << "}\n";

        return true;
    }

} // namespace ImageTest
