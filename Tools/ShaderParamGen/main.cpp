// Copyright (c) ZenEngine. All rights reserved.
// ShaderParamGen - Slang リフレクションを使ってシェーダーパラメータ用 C++ ヘッダーを生成するツール
//
// 使い方:
//   ShaderParamGen <input.slang> <output.h> [--entry <EntryPointName>] [--namespace <Namespace>]
//
// 生成されるヘッダーには以下が含まれる:
//   - 定数バッファ (cbuffer) に対応する C++ 構造体
//   - テクスチャ, サンプラー, UAV のバインディングスロット定数

#include <slang.h>
#include <slang-com-ptr.h>
#include <slang-deprecated.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

using Slang::ComPtr;

// -----------------------------------------------------------------------
// 型変換ユーティリティ
// -----------------------------------------------------------------------

/// Slang スカラー型を C++ 型文字列に変換する
static const char* ToCppScalarType(slang::TypeReflection::ScalarType scalarType)
{
    switch (scalarType)
    {
    case slang::TypeReflection::ScalarType::Float32: { return "float"; }
    case slang::TypeReflection::ScalarType::Float64: { return "double"; }
    case slang::TypeReflection::ScalarType::Float16: { return "uint16_t"; } // half は uint16_t で表現
    case slang::TypeReflection::ScalarType::Int32:   { return "int32_t"; }
    case slang::TypeReflection::ScalarType::UInt32:  { return "uint32_t"; }
    case slang::TypeReflection::ScalarType::Int64:   { return "int64_t"; }
    case slang::TypeReflection::ScalarType::UInt64:  { return "uint64_t"; }
    case slang::TypeReflection::ScalarType::Int16:   { return "int16_t"; }
    case slang::TypeReflection::ScalarType::UInt16:  { return "uint16_t"; }
    case slang::TypeReflection::ScalarType::Int8:    { return "int8_t"; }
    case slang::TypeReflection::ScalarType::UInt8:   { return "uint8_t"; }
    case slang::TypeReflection::ScalarType::Bool:    { return "uint32_t"; } // HLSL の bool は 4 バイト
    default:                                         { return "float"; }
    }
}

/// TypeReflection をもとに C++ フィールド型文字列を返す
/// 例: float4 → "float[4]", float4x4 → "float[4][4]"
static std::string ToCppFieldType(slang::TypeReflection* type, const std::string& fieldName, std::string& outFieldName)
{
    outFieldName = fieldName;

    if (type == nullptr)
    {
        return "float";
    }

    slang::TypeReflection::Kind kind = type->getKind();

    switch (kind)
    {
    case slang::TypeReflection::Kind::Scalar:
    {
        return ToCppScalarType(type->getScalarType());
    }
    case slang::TypeReflection::Kind::Vector:
    {
        const char* elemType = ToCppScalarType(type->getScalarType());
        uint32_t count = static_cast<uint32_t>(type->getElementCount());
        return std::string(elemType) + "[" + std::to_string(count) + "]";
    }
    case slang::TypeReflection::Kind::Matrix:
    {
        const char* elemType = ToCppScalarType(type->getScalarType());
        uint32_t rows    = type->getRowCount();
        uint32_t columns = type->getColumnCount();
        return std::string(elemType) + "[" + std::to_string(rows) + "][" + std::to_string(columns) + "]";
    }
    case slang::TypeReflection::Kind::Array:
    {
        uint32_t count = static_cast<uint32_t>(type->getElementCount());
        std::string innerName;
        std::string innerType = ToCppFieldType(type->getElementType(), fieldName, innerName);
        // フィールド名に配列サイズを付加
        outFieldName = fieldName + "[" + std::to_string(count) + "]";
        return innerType;
    }
    case slang::TypeReflection::Kind::Struct:
    {
        const char* typeName = type->getName();
        return typeName ? typeName : "UnknownStruct";
    }
    default:
        return "float";
    }
}

// -----------------------------------------------------------------------
// コード生成
// -----------------------------------------------------------------------

/// 定数バッファのフィールドを再帰的に出力する
static void WriteConstantBufferFields(
    std::ostream&                  out,
    slang::TypeReflection*         type,
    const std::string&             indent)
{
    if (type == nullptr || type->getKind() != slang::TypeReflection::Kind::Struct)
    {
        return;
    }

    uint32_t fieldCount = type->getFieldCount();
    for (uint32_t i = 0; i < fieldCount; ++i)
    {
        slang::VariableReflection* field = type->getFieldByIndex(i);
        if (field == nullptr)
        {
            continue;
        }

        const char* rawName = field->getName();
        std::string fieldName = rawName ? rawName : ("_field" + std::to_string(i));

        slang::TypeReflection* fieldType = field->getType();
        if (fieldType == nullptr)
        {
            continue;
        }

        std::string outName;
        std::string cppType = ToCppFieldType(fieldType, fieldName, outName);

        out << indent << cppType << " " << outName << ";\n";
    }
}

/// パラメータカテゴリーをバインディングプレフィックス文字に変換する
static char ToCategoryPrefix(slang::ParameterCategory category)
{
    switch (category)
    {
    case slang::ParameterCategory::ConstantBuffer:  { return 'b'; }
    case slang::ParameterCategory::ShaderResource:  { return 't'; }
    case slang::ParameterCategory::UnorderedAccess: { return 'u'; }
    case slang::ParameterCategory::SamplerState:    { return 's'; }
    default:                                         { return '?'; }
    }
}

/// パラメータカテゴリー名を日本語コメントとして返す
static const char* ToCategoryComment(slang::ParameterCategory category)
{
    switch (category)
    {
    case slang::ParameterCategory::ConstantBuffer:  { return "定数バッファ (CBV)"; }
    case slang::ParameterCategory::ShaderResource:  { return "シェーダーリソース (SRV)"; }
    case slang::ParameterCategory::UnorderedAccess: { return "アンオーダードアクセス (UAV)"; }
    case slang::ParameterCategory::SamplerState:    { return "サンプラー"; }
    default:                                         { return "不明"; }
    }
}

struct GenerateOptions
{
    std::string inputPath;
    std::string outputPath;
    std::string entryPoint;     // 空の場合はすべてのエントリーポイントを対象
    std::string namespaceName;  // 空の場合は名前空間なし
};

/// シェーダーファイルを解析して C++ ヘッダーを生成する
static bool GenerateHeader(const GenerateOptions& opts)
{
    // ------------------------------------------------------------------
    // 1. Slang グローバルセッションの作成
    // ------------------------------------------------------------------
    ComPtr<slang::IGlobalSession> globalSession;
    {
        SlangResult result = slang_createGlobalSession(SLANG_API_VERSION, globalSession.writeRef());
        if (SLANG_FAILED(result))
        {
            std::cerr << "[エラー] Slang グローバルセッションの作成に失敗しました。\n";
            return false;
        }
    }

    // ------------------------------------------------------------------
    // 2. コンパイルリクエストの作成
    // ------------------------------------------------------------------
    SlangCompileRequest* request = spCreateCompileRequest(globalSession);
    if (request == nullptr)
    {
        std::cerr << "[エラー] コンパイルリクエストの作成に失敗しました。\n";
        return false;
    }

    // コードジェネレーションターゲットを HLSL に設定
    // (リフレクション目的なので出力コードは使用しない)
    spSetCodeGenTarget(request, SLANG_HLSL);

    // インクルードパスとしてファイルのディレクトリを追加
    {
        std::filesystem::path inputDir = std::filesystem::path(opts.inputPath).parent_path();
        if (!inputDir.empty())
        {
            spAddSearchPath(request, inputDir.string().c_str());
        }
    }

    // ------------------------------------------------------------------
    // 3. 翻訳ユニットの追加
    // ------------------------------------------------------------------
    int32_t translationUnitIndex = spAddTranslationUnit(request, SLANG_SOURCE_LANGUAGE_SLANG, nullptr);
    spAddTranslationUnitSourceFile(request, translationUnitIndex, opts.inputPath.c_str());

    // エントリーポイントが指定されている場合のみ追加
    // (指定なしの場合は Slang がソース内のエントリーポイントを自動検出)
    if (!opts.entryPoint.empty())
    {
        spAddEntryPoint(request, translationUnitIndex, opts.entryPoint.c_str(), SLANG_STAGE_NONE);
    }

    // ------------------------------------------------------------------
    // 4. コンパイル実行
    // ------------------------------------------------------------------
    SlangResult compileResult = spCompile(request);
    {
        const char* diagnostics = spGetDiagnosticOutput(request);
        if (diagnostics && diagnostics[0] != '\0')
        {
            // 警告・エラーを標準エラーへ出力
            std::cerr << diagnostics;
        }
    }

    if (SLANG_FAILED(compileResult))
    {
        std::cerr << "[エラー] シェーダーのコンパイルに失敗しました: " << opts.inputPath << "\n";
        spDestroyCompileRequest(request);
        return false;
    }

    // ------------------------------------------------------------------
    // 5. リフレクション情報の取得
    // ------------------------------------------------------------------
    slang::ShaderReflection* reflection = slang::ShaderReflection::get(request);
    if (reflection == nullptr)
    {
        std::cerr << "[エラー] リフレクション情報の取得に失敗しました。\n";
        spDestroyCompileRequest(request);
        return false;
    }

    // ------------------------------------------------------------------
    // 6. C++ ヘッダーの生成
    // ------------------------------------------------------------------
    std::ostringstream out;

    // ファイルヘッダー
    out << "// Auto-generated by ShaderParamGen\n";
    out << "// Source: " << std::filesystem::path(opts.inputPath).filename().string() << "\n";
    out << "// このファイルは自動生成されています。手動での編集は避けてください。\n";
    out << "\n";
    out << "#pragma once\n";
    out << "\n";
    out << "#include <cstdint>\n";
    out << "\n";

    // 名前空間を開く
    if (!opts.namespaceName.empty())
    {
        out << "namespace " << opts.namespaceName << "\n{\n\n";
    }

    uint32_t paramCount = reflection->getParameterCount();

    // ------------------------------------------------------------------
    // 6a. 定数バッファ構造体の生成
    // ------------------------------------------------------------------
    bool hasConstantBuffer = false;
    for (uint32_t i = 0; i < paramCount; ++i)
    {
        slang::VariableLayoutReflection* param = reflection->getParameterByIndex(i);
        if (param == nullptr)
        {
            continue;
        }

        slang::TypeLayoutReflection* typeLayout = param->getTypeLayout();
        if (typeLayout == nullptr)
        {
            continue;
        }

        slang::TypeReflection* type = typeLayout->getType();
        if (type == nullptr)
        {
            continue;
        }

        slang::TypeReflection::Kind kind = type->getKind();

        // ConstantBuffer<T> または cbuffer の場合
        if (kind == slang::TypeReflection::Kind::ConstantBuffer)
        {
            slang::TypeReflection* elementType = type->getElementType();
            if (elementType == nullptr || elementType->getKind() != slang::TypeReflection::Kind::Struct)
            {
                continue;
            }

            const char* paramName = param->getName();
            std::string structName = paramName ? paramName : ("CBuffer" + std::to_string(i));
            // 末尾に "CB" サフィックスを付ける規則
            structName += "CB";

            out << "// cbuffer " << (paramName ? paramName : "") << " に対応する定数バッファ構造体\n";
            out << "struct " << structName << "\n";
            out << "{\n";
            WriteConstantBufferFields(out, elementType, "    ");
            out << "};\n\n";

            hasConstantBuffer = true;
        }
    }

    // ------------------------------------------------------------------
    // 6b. バインディングスロット定数の生成
    // ------------------------------------------------------------------
    // ファイル名から構造体名を導出 (例: "MyShader.slang" → "MyShaderParams")
    std::string baseName = std::filesystem::path(opts.inputPath).stem().string();
    // 先頭大文字化
    if (!baseName.empty())
    {
        baseName[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(baseName[0])));
    }
    std::string paramsStructName = baseName + "Params";

    out << "// " << baseName << " シェーダーのバインディングスロット定数\n";
    out << "struct " << paramsStructName << "\n";
    out << "{\n";

    // カテゴリーごとに定数を出力
    auto EmitCategory = [&](slang::ParameterCategory category)
    {
        bool firstInCategory = true;

        for (uint32_t i = 0; i < paramCount; ++i)
        {
            slang::VariableLayoutReflection* param = reflection->getParameterByIndex(i);
            if (param == nullptr)
            {
                continue;
            }

            slang::ParameterCategory paramCategory = param->getCategory();
            if (paramCategory != category)
            {
                continue;
            }

            const char* paramName = param->getName();
            if (paramName == nullptr)
            {
                continue;
            }

            if (firstInCategory)
            {
                out << "    // " << ToCategoryComment(category) << "\n";
                firstInCategory = false;
            }

            uint32_t bindingIndex = param->getBindingIndex();
            uint32_t bindingSpace = param->getBindingSpace();
            char prefix = ToCategoryPrefix(category);

            out << "    static constexpr uint32_t " << paramName << "_"
                << prefix << "Register = " << bindingIndex << "u;"
                << " // " << prefix << bindingIndex;
            if (bindingSpace != 0)
            {
                out << ", space" << bindingSpace;
            }
            out << "\n";

            if (bindingSpace != 0)
            {
                out << "    static constexpr uint32_t " << paramName << "_"
                    << prefix << "Space = " << bindingSpace << "u;\n";
            }
        }

        if (!firstInCategory)
        {
            out << "\n";
        }
    };

    EmitCategory(slang::ParameterCategory::ConstantBuffer);
    EmitCategory(slang::ParameterCategory::ShaderResource);
    EmitCategory(slang::ParameterCategory::UnorderedAccess);
    EmitCategory(slang::ParameterCategory::SamplerState);

    out << "};\n";

    // 名前空間を閉じる
    if (!opts.namespaceName.empty())
    {
        out << "\n} // namespace " << opts.namespaceName << "\n";
    }

    // ------------------------------------------------------------------
    // 7. ファイルへ書き出し
    // ------------------------------------------------------------------
    std::ofstream ofs(opts.outputPath, std::ios::out | std::ios::binary);
    if (!ofs)
    {
        std::cerr << "[エラー] 出力ファイルを開けませんでした: " << opts.outputPath << "\n";
        spDestroyCompileRequest(request);
        return false;
    }

    // UTF-8 BOM を付加 (MSVC での C4819 警告回避)
    const unsigned char bom[] = {0xEF, 0xBB, 0xBF};
    ofs.write(reinterpret_cast<const char*>(bom), sizeof(bom));
    ofs << out.str();
    ofs.close();

    std::cout << "[完了] " << opts.outputPath << " を生成しました。\n";

    spDestroyCompileRequest(request);
    return true;
}

// -----------------------------------------------------------------------
// エントリーポイント
// -----------------------------------------------------------------------

static void PrintUsage(const char* programName)
{
    std::cout << "使い方:\n";
    std::cout << "  " << programName << " <input.slang> <output.h> [オプション]\n\n";
    std::cout << "オプション:\n";
    std::cout << "  --entry <name>      対象エントリーポイント名 (省略時: すべて)\n";
    std::cout << "  --namespace <name>  出力する C++ 名前空間 (省略時: なし)\n";
    std::cout << "  --help              このヘルプを表示\n\n";
    std::cout << "例:\n";
    std::cout << "  " << programName << " Shaders/MyShader.slang Generated/MyShaderParams.h\n";
    std::cout << "  " << programName << " Shaders/MyShader.slang Generated/MyShaderParams.h "
              << "--entry VSMain --namespace Zen\n";
}

int main(int32_t argc, char** argv)
{
    if (argc < 3)
    {
        PrintUsage(argc > 0 ? argv[0] : "ShaderParamGen");
        return 1;
    }

    GenerateOptions opts;

    // 位置引数
    opts.inputPath  = argv[1];
    opts.outputPath = argv[2];

    // 名前付きオプションの解析
    for (int32_t i = 3; i < argc; ++i)
    {
        std::string arg = argv[i];
        if (arg == "--help" || arg == "-h")
        {
            PrintUsage(argv[0]);
            return 0;
        }
        else if (arg == "--entry" && i + 1 < argc)
        {
            opts.entryPoint = argv[++i];
        }
        else if (arg == "--namespace" && i + 1 < argc)
        {
            opts.namespaceName = argv[++i];
        }
        else
        {
            std::cerr << "[警告] 不明なオプションを無視します: " << arg << "\n";
        }
    }

    // 入力ファイルの存在確認
    if (!std::filesystem::exists(opts.inputPath))
    {
        std::cerr << "[エラー] 入力ファイルが見つかりません: " << opts.inputPath << "\n";
        return 1;
    }

    // 出力ディレクトリが存在しない場合は作成
    {
        std::filesystem::path outputDir = std::filesystem::path(opts.outputPath).parent_path();
        if (!outputDir.empty() && !std::filesystem::exists(outputDir))
        {
            std::error_code ec;
            std::filesystem::create_directories(outputDir, ec);
            if (ec)
            {
                std::cerr << "[エラー] 出力ディレクトリの作成に失敗しました: " << outputDir << "\n";
                return 1;
            }
        }
    }

    return GenerateHeader(opts) ? 0 : 1;
}
