#include "HeaderGenerator.h"

#include "ShaderCompiler.h"

#include <slang.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>

namespace zen::shader_compiler
{
	namespace
	{
		struct RequiredHeaderSet final
		{
			bool usesCstdint{ false };
			bool usesCstddef{ false };
			bool usesTypeTraits{ false };
			bool usesMatrix44{ false };
			bool usesVector2{ false };
			bool usesVector3{ false };
			bool usesVector4{ false };
			bool usesShaderConstantSlot{ false };
		};

		[[nodiscard]] const char* ToCppScalarType(
			slang::TypeReflection::ScalarType scalarType,
			RequiredHeaderSet& requiredHeaders)
		{
			switch (scalarType)
			{
			case slang::TypeReflection::ScalarType::Float32: { return "float"; }
			case slang::TypeReflection::ScalarType::Float64: { return "double"; }
			case slang::TypeReflection::ScalarType::Float16:
			{
				requiredHeaders.usesCstdint = true;
				return "uint16_t";
			}
			case slang::TypeReflection::ScalarType::Int32:
			{
				requiredHeaders.usesCstdint = true;
				return "int32_t";
			}
			case slang::TypeReflection::ScalarType::UInt32:
			{
				requiredHeaders.usesCstdint = true;
				return "uint32_t";
			}
			case slang::TypeReflection::ScalarType::Int64:
			{
				requiredHeaders.usesCstdint = true;
				return "int64_t";
			}
			case slang::TypeReflection::ScalarType::UInt64:
			{
				requiredHeaders.usesCstdint = true;
				return "uint64_t";
			}
			case slang::TypeReflection::ScalarType::Int16:
			{
				requiredHeaders.usesCstdint = true;
				return "int16_t";
			}
			case slang::TypeReflection::ScalarType::UInt16:
			{
				requiredHeaders.usesCstdint = true;
				return "uint16_t";
			}
			case slang::TypeReflection::ScalarType::Int8:
			{
				requiredHeaders.usesCstdint = true;
				return "int8_t";
			}
			case slang::TypeReflection::ScalarType::UInt8:
			{
				requiredHeaders.usesCstdint = true;
				return "uint8_t";
			}
			case slang::TypeReflection::ScalarType::Bool:
			{
				requiredHeaders.usesCstdint = true;
				return "uint32_t";
			}
			default: { return "float"; }
			}
		}

		[[nodiscard]] std::string ToCppFieldType(
			slang::TypeReflection* type,
			const std::string& fieldName,
			std::string& outFieldName,
			RequiredHeaderSet& requiredHeaders)
		{
			outFieldName = fieldName;

			if (type == nullptr)
			{
				return "float";
			}

			switch (type->getKind())
			{
			case slang::TypeReflection::Kind::Scalar:
			{
				return ToCppScalarType(type->getScalarType(), requiredHeaders);
			}
			case slang::TypeReflection::Kind::Vector:
			{
				const char* elemType{ ToCppScalarType(type->getScalarType(), requiredHeaders) };
				const uint32_t count{ static_cast<uint32_t>(type->getElementCount()) };
				if (type->getScalarType() == slang::TypeReflection::ScalarType::Float32)
				{
					if (count == 2)
					{
						requiredHeaders.usesVector2 = true;
						return "::zen::Vector2f";
					}
					if (count == 3)
					{
						requiredHeaders.usesVector3 = true;
						return "::zen::Vector3f";
					}
					if (count == 4)
					{
						requiredHeaders.usesVector4 = true;
						return "::zen::Vector4f";
					}
				}
				// 非 float32 ベクトル(int2 等)は C 配列として宣言する(配列次元はフィールド名側に付ける)。
				outFieldName = fieldName + "[" + std::to_string(count) + "]";
				return elemType;
			}
			case slang::TypeReflection::Kind::Matrix:
			{
				const char* elemType{ ToCppScalarType(type->getScalarType(), requiredHeaders) };
				const uint32_t rows{ type->getRowCount() };
				const uint32_t columns{ type->getColumnCount() };
				if (type->getScalarType() == slang::TypeReflection::ScalarType::Float32 && rows == 4 && columns == 4)
				{
					requiredHeaders.usesMatrix44 = true;
					return "::zen::Matrix44f";
				}
				return std::string(elemType) + "[" + std::to_string(rows) + "][" + std::to_string(columns) + "]";
			}
			case slang::TypeReflection::Kind::Array:
			{
				const uint32_t count{ static_cast<uint32_t>(type->getElementCount()) };
				std::string innerName{};
				std::string innerType{ ToCppFieldType(type->getElementType(), fieldName, innerName, requiredHeaders) };
				// 内側が配列次元を持つ場合(ベクトルのC配列化・多次元配列)も次元順を保って連結する。
				outFieldName = fieldName + "[" + std::to_string(count) + "]" + innerName.substr(fieldName.size());
				return innerType;
			}
			case slang::TypeReflection::Kind::Struct:
			{
				const char* typeName{ type->getName() };
				return typeName ? typeName : "UnknownStruct";
			}
			default:
			{
				return "float";
			}
			}
		}

		void WriteConstantBufferFields(
			std::ostream& out,
			slang::TypeLayoutReflection* typeLayout,
			const std::string& indent,
			RequiredHeaderSet& requiredHeaders)
		{
			slang::TypeReflection* type{ typeLayout != nullptr ? typeLayout->getType() : nullptr };
			if (type == nullptr || type->getKind() != slang::TypeReflection::Kind::Struct)
			{
				return;
			}

			const uint32_t fieldCount{ typeLayout->getFieldCount() };
			for (uint32_t i{ 0 }; i < fieldCount; ++i)
			{
				slang::VariableLayoutReflection* fieldLayout{ typeLayout->getFieldByIndex(i) };
				if (fieldLayout == nullptr)
				{
					continue;
				}

				const char* rawName{ fieldLayout->getName() };
				const std::string fieldName{ rawName ? rawName : ("_field" + std::to_string(i)) };
				slang::TypeReflection* fieldType{ fieldLayout->getType() };
				if (fieldType == nullptr)
				{
					continue;
				}

				std::string outName{};
				const std::string cppType{ ToCppFieldType(fieldType, fieldName, outName, requiredHeaders) };
				out << indent << cppType << " " << outName << ";\n";
			}
		}

		void WriteConstantBufferLayoutChecks(
			std::ostream& out,
			slang::TypeLayoutReflection* typeLayout,
			const std::string& structName)
		{
			if (typeLayout == nullptr)
			{
				return;
			}

			const size_t size{ typeLayout->getSize(slang::ParameterCategory::Uniform) };
			if (size != SLANG_UNKNOWN_SIZE && size != SLANG_UNBOUNDED_SIZE)
			{
				out << "static_assert(sizeof(" << structName << ") == " << size
					<< "u, \"" << structName << " size does not match Slang layout.\");\n";
			}

			// C++ 側はスカラのみの構造体で alignof が小さくなる(例: uint のみ → 4)。アップロードの正しさに
			// 必要なのは size/offset の一致なので、alignment は「Slang の要求を超えない」ことだけ検証する。
			const int32_t alignment{ typeLayout->getAlignment(slang::ParameterCategory::Uniform) };
			if (alignment > 0)
			{
				out << "static_assert(alignof(" << structName << ") <= " << alignment
					<< "u, \"" << structName << " alignment exceeds Slang layout.\");\n";
			}

			const uint32_t fieldCount{ typeLayout->getFieldCount() };
			for (uint32_t i{ 0 }; i < fieldCount; ++i)
			{
				slang::VariableLayoutReflection* fieldLayout{ typeLayout->getFieldByIndex(i) };
				if (fieldLayout == nullptr)
				{
					continue;
				}

				const char* fieldName{ fieldLayout->getName() };
				if (fieldName == nullptr)
				{
					continue;
				}

				const size_t offset{ fieldLayout->getOffset(slang::ParameterCategory::Uniform) };
				if (offset == SLANG_UNKNOWN_SIZE || offset == SLANG_UNBOUNDED_SIZE)
				{
					continue;
				}

				out << "static_assert(offsetof(" << structName << ", " << fieldName << ") == " << offset
					<< "u, \"" << structName << "::" << fieldName
					<< " offset does not match Slang layout.\");\n";
			}
		}

		// 配列型を要素型まで剥がす(構造体配列フィールドのネスト定義発見用)。
		[[nodiscard]] slang::TypeLayoutReflection* UnwrapArrayTypeLayout(slang::TypeLayoutReflection* typeLayout)
		{
			while (typeLayout != nullptr && typeLayout->getType() != nullptr
				&& typeLayout->getType()->getKind() == slang::TypeReflection::Kind::Array)
			{
				typeLayout = typeLayout->getElementTypeLayout();
			}
			return typeLayout;
		}

		// 構造体定義 + レイアウト検証を、TU 内再定義ガード(#ifndef)付きで書き出す。
		// 同名構造体は複数の .g.h に生成されるため、同一 TU で複数 include しても衝突しないようにする。
		// (同名で異レイアウトの定義が混在した場合は先勝ちになるが、各 .g.h を単独 include する
		//  TU の static_assert が不一致を検出する)
		void EmitGuardedStructDefinition(
			std::ostream& out,
			slang::TypeLayoutReflection* typeLayout,
			const std::string& structName,
			const std::string& comment,
			RequiredHeaderSet& requiredHeaders)
		{
			out << "#ifndef ZEN_GEN_STRUCT_" << structName << "\n";
			out << "#define ZEN_GEN_STRUCT_" << structName << "\n";
			out << "// " << comment << "\n";
			out << "struct " << structName << "\n";
			out << "{\n";
			WriteConstantBufferFields(out, typeLayout, "    ", requiredHeaders);
			out << "};\n\n";
			requiredHeaders.usesTypeTraits = true;
			out << "static_assert(std::is_standard_layout_v<" << structName
				<< ">, \"" << structName << " must stay standard-layout for shader upload.\");\n";
			requiredHeaders.usesCstddef = true;
			WriteConstantBufferLayoutChecks(out, typeLayout, structName);
			out << "#endif // ZEN_GEN_STRUCT_" << structName << "\n\n";
		}

		// フィールドが参照する構造体型の定義を再帰的に(依存が先になる順で)書き出す。
		void EmitNestedStructDefinitions(
			std::ostream& out,
			slang::TypeLayoutReflection* structTypeLayout,
			RequiredHeaderSet& requiredHeaders)
		{
			if (structTypeLayout == nullptr)
			{
				return;
			}

			const uint32_t fieldCount{ structTypeLayout->getFieldCount() };
			for (uint32_t i{ 0 }; i < fieldCount; ++i)
			{
				slang::VariableLayoutReflection* fieldLayout{ structTypeLayout->getFieldByIndex(i) };
				if (fieldLayout == nullptr)
				{
					continue;
				}

				slang::TypeLayoutReflection* fieldTypeLayout{ UnwrapArrayTypeLayout(fieldLayout->getTypeLayout()) };
				slang::TypeReflection* fieldType{ fieldTypeLayout != nullptr ? fieldTypeLayout->getType() : nullptr };
				if (fieldType == nullptr || fieldType->getKind() != slang::TypeReflection::Kind::Struct)
				{
					continue;
				}

				const char* typeName{ fieldType->getName() };
				const std::string nestedName{ typeName ? typeName : "UnknownStruct" };
				EmitNestedStructDefinitions(out, fieldTypeLayout, requiredHeaders);
				EmitGuardedStructDefinition(out, fieldTypeLayout, nestedName,
					"Nested struct used by constant buffers", requiredHeaders);
			}
		}

		[[nodiscard]] char ToCategoryPrefix(slang::ParameterCategory category)
		{
			switch (category)
			{
			case slang::ParameterCategory::ConstantBuffer: { return 'b'; }
			case slang::ParameterCategory::ShaderResource: { return 't'; }
			case slang::ParameterCategory::UnorderedAccess: { return 'u'; }
			case slang::ParameterCategory::SamplerState: { return 's'; }
			default: { return '?'; }
			}
		}

		[[nodiscard]] const char* TryGetShaderConstantSlot(
			const uint32_t bindingSpace,
			const uint32_t bindingIndex)
		{
			if (bindingSpace != 0)
			{
				return nullptr;
			}
			if (bindingIndex == 1)
			{
				return "View";
			}
			if (bindingIndex == 2)
			{
				return "Pass";
			}
			return nullptr;
		}

		[[nodiscard]] const char* ToCategoryComment(slang::ParameterCategory category)
		{
			switch (category)
			{
			case slang::ParameterCategory::ConstantBuffer: { return "Constant buffers (CBV)"; }
			case slang::ParameterCategory::ShaderResource: { return "Shader resources (SRV)"; }
			case slang::ParameterCategory::UnorderedAccess: { return "Unordered access resources (UAV)"; }
			case slang::ParameterCategory::SamplerState: { return "Samplers"; }
			default: { return "Unknown"; }
			}
		}

		void WriteConstantBufferStructs(
			std::ostream& out,
			slang::ShaderReflection& reflection,
			RequiredHeaderSet& requiredHeaders)
		{
			const uint32_t paramCount{ reflection.getParameterCount() };
			for (uint32_t i{ 0 }; i < paramCount; ++i)
			{
				slang::VariableLayoutReflection* param{ reflection.getParameterByIndex(i) };
				if (param == nullptr)
				{
					continue;
				}

				slang::TypeLayoutReflection* typeLayout{ param->getTypeLayout() };
				if (typeLayout == nullptr)
				{
					continue;
				}

				slang::TypeReflection* type{ typeLayout->getType() };
				if (type == nullptr || type->getKind() != slang::TypeReflection::Kind::ConstantBuffer)
				{
					continue;
				}

				slang::TypeLayoutReflection* elementTypeLayout{ typeLayout->getElementTypeLayout() };
				slang::TypeReflection* elementType{ elementTypeLayout != nullptr ? elementTypeLayout->getType() : nullptr };
				if (elementTypeLayout == nullptr || elementType == nullptr || elementType->getKind() != slang::TypeReflection::Kind::Struct)
				{
					continue;
				}

				const char* paramName{ param->getName() };
				std::string structName{ paramName ? paramName : ("CBuffer" + std::to_string(i)) };
				structName += "CB";

				// フィールドが参照するネスト構造体を先に定義してから本体を書く。
				EmitNestedStructDefinitions(out, elementTypeLayout, requiredHeaders);
				EmitGuardedStructDefinition(out, elementTypeLayout, structName,
					std::string("Constant buffer backing struct for ") + (paramName ? paramName : ""), requiredHeaders);
			}
		}

		void WriteBindingConstants(
			std::ostream& out,
			slang::ShaderReflection& reflection,
			const GenerateOptions& opts,
			RequiredHeaderSet& requiredHeaders)
		{
			std::string baseName{ std::filesystem::path(opts.inputPath).stem().string() };
			if (!baseName.empty())
			{
				baseName[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(baseName[0])));
			}

			// 同一 slang ファイルの複数エントリの .g.h を 1 つの TU で include できるよう、
			// バインディング定数構造体はエントリ毎に一意な名前にする(登録一覧はエントリ毎に異なるため
			// ガードによる先勝ち共有はできない)。
			baseName += opts.entryPoint;

			out << "// Binding constants for " << baseName << "\n";
			out << "struct " << baseName << "Params\n";
			out << "{\n";

			const uint32_t paramCount{ reflection.getParameterCount() };
			const auto emitCategory = [&](slang::ParameterCategory category)
			{
				bool firstInCategory{ true };

				for (uint32_t i{ 0 }; i < paramCount; ++i)
				{
					slang::VariableLayoutReflection* param{ reflection.getParameterByIndex(i) };
					if (param == nullptr || param->getCategory() != category)
					{
						continue;
					}

					const char* paramName{ param->getName() };
					if (paramName == nullptr)
					{
						continue;
					}

					if (firstInCategory)
					{
						out << "    // " << ToCategoryComment(category) << "\n";
						firstInCategory = false;
					}

					const uint32_t bindingIndex{ param->getBindingIndex() };
					const uint32_t bindingSpace{ param->getBindingSpace() };
					const char prefix{ ToCategoryPrefix(category) };

					requiredHeaders.usesCstdint = true;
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

					if (category == slang::ParameterCategory::ConstantBuffer)
					{
						if (const char* slotName{ TryGetShaderConstantSlot(bindingSpace, bindingIndex) })
						{
							requiredHeaders.usesShaderConstantSlot = true;
							out << "    static constexpr ::zen::ShaderConstantSlot " << paramName
								<< "_Slot = ::zen::ShaderConstantSlot::" << slotName << ";\n";
							out << "    static_assert(" << paramName << "_"
								<< prefix << "Register == ::zen::GetShaderConstantRegister(" << paramName
								<< "_Slot), \"" << paramName << " register does not match ShaderConstantSlot::"
								<< slotName << ".\");\n";
						}
					}
				}

				if (!firstInCategory)
				{
					out << "\n";
				}
			};

			emitCategory(slang::ParameterCategory::ConstantBuffer);
			emitCategory(slang::ParameterCategory::ShaderResource);
			emitCategory(slang::ParameterCategory::UnorderedAccess);
			emitCategory(slang::ParameterCategory::SamplerState);

			out << "};\n";
		}

		[[nodiscard]] std::string BuildGeneratedHeader(
			slang::ShaderReflection& reflection,
			const GenerateOptions& opts)
		{
			std::ostringstream out{};
			std::ostringstream body{};
			RequiredHeaderSet requiredHeaders{};

			if (!opts.namespaceName.empty())
			{
				body << "namespace " << opts.namespaceName << "\n{\n\n";
			}

			WriteConstantBufferStructs(body, reflection, requiredHeaders);
			WriteBindingConstants(body, reflection, opts, requiredHeaders);

			if (!opts.namespaceName.empty())
			{
				body << "\n} // namespace " << opts.namespaceName << "\n";
			}

			out << "// Auto-generated by ZenShaderCompiler\n";
			out << "// Source: " << std::filesystem::path(opts.inputPath).filename().string() << "\n";
			out << "// Do not edit this file manually.\n\n";
			out << "#pragma once\n\n";
			if (requiredHeaders.usesMatrix44)
			{
				out << "#include <ZnCore/Math/Matrix44.h>\n";
			}
			if (requiredHeaders.usesVector2)
			{
				out << "#include <ZnCore/Math/Vector2.h>\n";
			}
			if (requiredHeaders.usesVector3)
			{
				out << "#include <ZnCore/Math/Vector3.h>\n";
			}
			if (requiredHeaders.usesVector4)
			{
				out << "#include <ZnCore/Math/Vector4.h>\n";
			}
			if (requiredHeaders.usesShaderConstantSlot)
			{
				out << "#include <ZnRenderCore/ShaderConstantSlot.h>\n";
			}
			if (requiredHeaders.usesCstddef)
			{
				out << "#include <cstddef>\n";
			}
			if (requiredHeaders.usesCstdint)
			{
				out << "#include <cstdint>\n";
			}
			if (requiredHeaders.usesTypeTraits)
			{
				out << "#include <type_traits>\n";
			}
			out << "\n";
			out << body.str();

			return out.str();
		}

		[[nodiscard]] bool WriteFile(const std::string& path, const std::string& text)
		{
			std::ofstream ofs(path, std::ios::out | std::ios::binary);
			if (!ofs)
			{
				std::cerr << "[error] Failed to open output file: " << path << "\n";
				return false;
			}

			ofs << text;
			return true;
		}
	}

	bool GenerateHeader(const GenerateOptions& opts)
	{
		ShaderProgram program{};
		if (!BuildShaderProgram(opts.inputPath, opts.entryPoint, opts.profile, opts.format, opts.optimization, opts.defines, opts.searchPaths, program))
		{
			return false;
		}

		const std::string generatedHeader{ BuildGeneratedHeader(*program.layout, opts) };
		const bool result{ WriteFile(opts.outputPath, generatedHeader) };
		if (result)
		{
			std::cout << "[done] Generated " << opts.outputPath << "\n";
		}

		return result;
	}
}
