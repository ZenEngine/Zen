#include "ReflectionManifestGenerator.h"

#include "ShaderCompiler.h"

#include <cctype>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace zen::shader_compiler
{
	namespace
	{
		[[nodiscard]] const char* ToCategoryName(const slang::ParameterCategory category)
		{
			switch (category)
			{
			case slang::ParameterCategory::ConstantBuffer: { return "ConstantBuffer"; }
			case slang::ParameterCategory::ShaderResource: { return "ShaderResource"; }
			case slang::ParameterCategory::UnorderedAccess: { return "UnorderedAccess"; }
			case slang::ParameterCategory::SamplerState: { return "SamplerState"; }
			default: { return "Unknown"; }
			}
		}

		[[nodiscard]] const char* ToTypeKindName(const slang::TypeReflection::Kind kind)
		{
			switch (kind)
			{
			case slang::TypeReflection::Kind::Scalar: { return "Scalar"; }
			case slang::TypeReflection::Kind::Vector: { return "Vector"; }
			case slang::TypeReflection::Kind::Matrix: { return "Matrix"; }
			case slang::TypeReflection::Kind::Array: { return "Array"; }
			case slang::TypeReflection::Kind::Struct: { return "Struct"; }
			case slang::TypeReflection::Kind::ConstantBuffer: { return "ConstantBuffer"; }
			case slang::TypeReflection::Kind::Resource: { return "Resource"; }
			default: { return "Unknown"; }
			}
		}

		[[nodiscard]] const char* ToBytecodeFormatName(const BytecodeFormat format)
		{
			switch (format)
			{
			case BytecodeFormat::Dxil: { return "dxil"; }
			case BytecodeFormat::Spirv: { return "spirv"; }
			case BytecodeFormat::Hlsl: { return "hlsl"; }
			default: { return "unknown"; }
			}
		}

		[[nodiscard]] const char* ToShaderStageName(const SlangStage stage)
		{
			switch (stage)
			{
			case SLANG_STAGE_VERTEX: { return "Vertex"; }
			case SLANG_STAGE_HULL: { return "Hull"; }
			case SLANG_STAGE_DOMAIN: { return "Domain"; }
			case SLANG_STAGE_GEOMETRY: { return "Geometry"; }
			case SLANG_STAGE_FRAGMENT: { return "Fragment"; }
			case SLANG_STAGE_COMPUTE: { return "Compute"; }
			case SLANG_STAGE_RAY_GENERATION: { return "RayGeneration"; }
			case SLANG_STAGE_INTERSECTION: { return "Intersection"; }
			case SLANG_STAGE_ANY_HIT: { return "AnyHit"; }
			case SLANG_STAGE_CLOSEST_HIT: { return "ClosestHit"; }
			case SLANG_STAGE_MISS: { return "Miss"; }
			case SLANG_STAGE_CALLABLE: { return "Callable"; }
			case SLANG_STAGE_MESH: { return "Mesh"; }
			case SLANG_STAGE_AMPLIFICATION: { return "Amplification"; }
			default: { return "Unknown"; }
			}
		}

		[[nodiscard]] std::string EscapeJson(const std::string& text)
		{
			std::string result{};
			result.reserve(text.size());
			for (const char c : text)
			{
				switch (c)
				{
				case '\\': { result += "\\\\"; break; }
				case '"': { result += "\\\""; break; }
				case '\n': { result += "\\n"; break; }
				case '\r': { result += "\\r"; break; }
				case '\t': { result += "\\t"; break; }
				default: { result += c; break; }
				}
			}
			return result;
		}

		[[nodiscard]] bool IsKnownSize(const size_t value)
		{
			return value != SLANG_UNKNOWN_SIZE && value != SLANG_UNBOUNDED_SIZE;
		}

		void AppendHashText(uint64_t& hash, const std::string& text)
		{
			for (const unsigned char c : text)
			{
				hash ^= static_cast<uint64_t>(c);
				hash *= 1099511628211ull;
			}
			hash ^= 0xFFu;
			hash *= 1099511628211ull;
		}

		void AppendHashUInt(uint64_t& hash, const uint64_t value)
		{
			for (uint32_t i{ 0 }; i < 8; ++i)
			{
				hash ^= (value >> (i * 8)) & 0xFFu;
				hash *= 1099511628211ull;
			}
		}

		[[nodiscard]] const char* TryGetShaderConstantSlotForManifest(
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

		void WriteFieldManifest(
			std::ostream& out,
			slang::TypeLayoutReflection* typeLayout,
			const std::string& indent)
		{
			if (typeLayout == nullptr)
			{
				return;
			}

			const uint32_t fieldCount{ typeLayout->getFieldCount() };
			for (uint32_t i{ 0 }; i < fieldCount; ++i)
			{
				slang::VariableLayoutReflection* field{ typeLayout->getFieldByIndex(i) };
				if (field == nullptr)
				{
					continue;
				}

				slang::TypeLayoutReflection* fieldTypeLayout{ field->getTypeLayout() };
				slang::TypeReflection* fieldType{ fieldTypeLayout != nullptr ? fieldTypeLayout->getType() : nullptr };
				const char* fieldName{ field->getName() };
				const size_t offset{ field->getOffset(slang::ParameterCategory::Uniform) };
				const size_t size{ fieldTypeLayout != nullptr ? fieldTypeLayout->getSize(slang::ParameterCategory::Uniform) : SLANG_UNKNOWN_SIZE };
				const int32_t alignment{ fieldTypeLayout != nullptr ? fieldTypeLayout->getAlignment(slang::ParameterCategory::Uniform) : 0 };

				out << indent << "{";
				out << "\"name\":\"" << EscapeJson(fieldName ? fieldName : "") << "\"";
				out << ",\"kind\":\"" << (fieldType != nullptr ? ToTypeKindName(fieldType->getKind()) : "Unknown") << "\"";
				if (IsKnownSize(offset))
				{
					out << ",\"offset\":" << offset;
				}
				if (IsKnownSize(size))
				{
					out << ",\"size\":" << size;
				}
				if (alignment > 0)
				{
					out << ",\"alignment\":" << alignment;
				}
				out << "}";
				if (i + 1 < fieldCount)
				{
					out << ",";
				}
				out << "\n";
			}
		}

		void AppendFieldLayoutHash(
			uint64_t& hash,
			slang::TypeLayoutReflection* typeLayout)
		{
			if (typeLayout == nullptr)
			{
				return;
			}

			const uint32_t fieldCount{ typeLayout->getFieldCount() };
			AppendHashUInt(hash, fieldCount);
			for (uint32_t i{ 0 }; i < fieldCount; ++i)
			{
				slang::VariableLayoutReflection* field{ typeLayout->getFieldByIndex(i) };
				if (field == nullptr)
				{
					continue;
				}

				slang::TypeLayoutReflection* fieldTypeLayout{ field->getTypeLayout() };
				slang::TypeReflection* fieldType{ fieldTypeLayout != nullptr ? fieldTypeLayout->getType() : nullptr };
				const char* fieldName{ field->getName() };
				const size_t offset{ field->getOffset(slang::ParameterCategory::Uniform) };
				const size_t size{ fieldTypeLayout != nullptr ? fieldTypeLayout->getSize(slang::ParameterCategory::Uniform) : SLANG_UNKNOWN_SIZE };
				const int32_t alignment{ fieldTypeLayout != nullptr ? fieldTypeLayout->getAlignment(slang::ParameterCategory::Uniform) : 0 };

				AppendHashText(hash, fieldName ? fieldName : "");
				AppendHashText(hash, fieldType != nullptr ? ToTypeKindName(fieldType->getKind()) : "Unknown");
				AppendHashUInt(hash, IsKnownSize(offset) ? offset : 0);
				AppendHashUInt(hash, IsKnownSize(size) ? size : 0);
				AppendHashUInt(hash, alignment > 0 ? static_cast<uint64_t>(alignment) : 0);
			}
		}

		[[nodiscard]] uint64_t BuildLayoutHash(slang::ShaderReflection& reflection)
		{
			uint64_t hash{ 14695981039346656037ull };
			const uint32_t paramCount{ reflection.getParameterCount() };
			AppendHashUInt(hash, paramCount);
			for (uint32_t i{ 0 }; i < paramCount; ++i)
			{
				slang::VariableLayoutReflection* param{ reflection.getParameterByIndex(i) };
				if (param == nullptr)
				{
					continue;
				}

				slang::TypeLayoutReflection* typeLayout{ param->getTypeLayout() };
				slang::TypeReflection* type{ typeLayout != nullptr ? typeLayout->getType() : nullptr };
				AppendHashText(hash, param->getName() ? param->getName() : "");
				AppendHashText(hash, ToCategoryName(param->getCategory()));
				AppendHashText(hash, type != nullptr ? ToTypeKindName(type->getKind()) : "Unknown");
				AppendHashUInt(hash, param->getBindingIndex());
				AppendHashUInt(hash, param->getBindingSpace());

				if (type != nullptr && type->getKind() == slang::TypeReflection::Kind::ConstantBuffer)
				{
					slang::TypeLayoutReflection* elementLayout{ typeLayout != nullptr ? typeLayout->getElementTypeLayout() : nullptr };
					const size_t size{ elementLayout != nullptr ? elementLayout->getSize(slang::ParameterCategory::Uniform) : SLANG_UNKNOWN_SIZE };
					const int32_t alignment{ elementLayout != nullptr ? elementLayout->getAlignment(slang::ParameterCategory::Uniform) : 0 };
					AppendHashUInt(hash, IsKnownSize(size) ? size : 0);
					AppendHashUInt(hash, alignment > 0 ? static_cast<uint64_t>(alignment) : 0);
					AppendFieldLayoutHash(hash, elementLayout);
				}
			}
			return hash;
		}

		void WriteLayoutHash(std::ostream& out, const uint64_t hash)
		{
			std::ios_base::fmtflags flags{ out.flags() };
			out << "  \"layoutHash\":\"0x" << std::hex << std::uppercase << hash << std::dec << "\",\n";
			out.flags(flags);
		}

		void WriteEntryPointManifest(
			std::ostream& out,
			slang::ShaderReflection& reflection,
			const ReflectOptions& opts)
		{
			out << "  \"entryPoints\":[\n";

			const uint32_t entryPointCount{ static_cast<uint32_t>(reflection.getEntryPointCount()) };
			for (uint32_t i{ 0 }; i < entryPointCount; ++i)
			{
				slang::EntryPointReflection* entryPoint{ reflection.getEntryPointByIndex(i) };
				const char* entryPointName{ entryPoint != nullptr ? entryPoint->getName() : nullptr };
				const SlangStage stage{ entryPoint != nullptr ? entryPoint->getStage() : SLANG_STAGE_NONE };

				out << "    {";
				out << "\"name\":\"" << EscapeJson(entryPointName ? entryPointName : opts.entryPoint) << "\"";
				out << ",\"stage\":\"" << ToShaderStageName(stage) << "\"";
				out << ",\"profile\":\"" << EscapeJson(opts.profile) << "\"";
				out << ",\"format\":\"" << ToBytecodeFormatName(opts.format) << "\"";
				if (!opts.bytecodeFileName.empty())
				{
					out << ",\"bytecode\":\"" << EscapeJson(opts.bytecodeFileName) << "\"";
				}
				out << "}";
				if (i + 1 < entryPointCount)
				{
					out << ",";
				}
				out << "\n";
			}

			if (entryPointCount == 0)
			{
				out << "    {";
				out << "\"name\":\"" << EscapeJson(opts.entryPoint) << "\"";
				out << ",\"stage\":\"Unknown\"";
				out << ",\"profile\":\"" << EscapeJson(opts.profile) << "\"";
				out << ",\"format\":\"" << ToBytecodeFormatName(opts.format) << "\"";
				if (!opts.bytecodeFileName.empty())
				{
					out << ",\"bytecode\":\"" << EscapeJson(opts.bytecodeFileName) << "\"";
				}
				out << "}\n";
			}

			out << "  ],\n";
		}

		void WriteBindingLayoutManifest(
			std::ostream& out,
			slang::ShaderReflection& reflection)
		{
			out << "  \"bindingLayout\":[\n";

			const uint32_t paramCount{ reflection.getParameterCount() };
			for (uint32_t i{ 0 }; i < paramCount; ++i)
			{
				slang::VariableLayoutReflection* param{ reflection.getParameterByIndex(i) };
				if (param == nullptr)
				{
					continue;
				}

				slang::TypeLayoutReflection* typeLayout{ param->getTypeLayout() };
				slang::TypeReflection* type{ typeLayout != nullptr ? typeLayout->getType() : nullptr };
				const uint32_t bindingIndex{ param->getBindingIndex() };
				const uint32_t bindingSpace{ param->getBindingSpace() };
				const char* paramName{ param->getName() };

				out << "    {";
				out << "\"name\":\"" << EscapeJson(paramName ? paramName : "") << "\"";
				out << ",\"category\":\"" << ToCategoryName(param->getCategory()) << "\"";
				out << ",\"kind\":\"" << (type != nullptr ? ToTypeKindName(type->getKind()) : "Unknown") << "\"";
				out << ",\"register\":" << bindingIndex;
				out << ",\"space\":" << bindingSpace;
				if (const char* slotName{ TryGetShaderConstantSlotForManifest(bindingSpace, bindingIndex) })
				{
					out << ",\"engineSlot\":\"" << slotName << "\"";
				}
				out << "}";
				if (i + 1 < paramCount)
				{
					out << ",";
				}
				out << "\n";
			}

			out << "  ],\n";
		}

		[[nodiscard]] std::string BuildManifest(
			slang::ShaderReflection& reflection,
			const ReflectOptions& opts)
		{
			std::ostringstream out{};
			out << "{\n";
			out << "  \"source\":\"" << EscapeJson(std::filesystem::path(opts.inputPath).filename().string()) << "\",\n";
			out << "  \"entryPoint\":\"" << EscapeJson(opts.entryPoint) << "\",\n";
			WriteLayoutHash(out, BuildLayoutHash(reflection));
			WriteEntryPointManifest(out, reflection, opts);
			WriteBindingLayoutManifest(out, reflection);
			out << "  \"parameters\":[\n";

			const uint32_t paramCount{ reflection.getParameterCount() };
			for (uint32_t i{ 0 }; i < paramCount; ++i)
			{
				slang::VariableLayoutReflection* param{ reflection.getParameterByIndex(i) };
				if (param == nullptr)
				{
					continue;
				}

				slang::TypeLayoutReflection* typeLayout{ param->getTypeLayout() };
				slang::TypeReflection* type{ typeLayout != nullptr ? typeLayout->getType() : nullptr };
				const char* paramName{ param->getName() };

				out << "    {\n";
				out << "      \"name\":\"" << EscapeJson(paramName ? paramName : "") << "\",\n";
				out << "      \"category\":\"" << ToCategoryName(param->getCategory()) << "\",\n";
				out << "      \"kind\":\"" << (type != nullptr ? ToTypeKindName(type->getKind()) : "Unknown") << "\",\n";
				out << "      \"register\":" << param->getBindingIndex() << ",\n";
				out << "      \"space\":" << param->getBindingSpace();

				if (type != nullptr && type->getKind() == slang::TypeReflection::Kind::ConstantBuffer)
				{
					const uint32_t bindingIndex{ param->getBindingIndex() };
					const uint32_t bindingSpace{ param->getBindingSpace() };
					if (const char* slotName{ TryGetShaderConstantSlotForManifest(bindingSpace, bindingIndex) })
					{
						out << ",\n      \"shaderConstantSlot\":\"" << slotName << "\"";
						out << ",\n      \"expectedRegister\":" << bindingIndex;
					}

					slang::TypeLayoutReflection* elementLayout{ typeLayout != nullptr ? typeLayout->getElementTypeLayout() : nullptr };
					const size_t size{ elementLayout != nullptr ? elementLayout->getSize(slang::ParameterCategory::Uniform) : SLANG_UNKNOWN_SIZE };
					const int32_t alignment{ elementLayout != nullptr ? elementLayout->getAlignment(slang::ParameterCategory::Uniform) : 0 };

					if (IsKnownSize(size))
					{
						out << ",\n      \"size\":" << size;
					}
					if (alignment > 0)
					{
						out << ",\n      \"alignment\":" << alignment;
					}
					out << ",\n      \"fields\":[\n";
					WriteFieldManifest(out, elementLayout, "        ");
					out << "      ]";
				}

				out << "\n    }";
				if (i + 1 < paramCount)
				{
					out << ",";
				}
				out << "\n";
			}

			out << "  ]\n";
			out << "}\n";
			return out.str();
		}

		[[nodiscard]] bool WriteTextFile(const std::string& path, const std::string& text)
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

	bool GenerateReflectionManifest(const ReflectOptions& opts)
	{
		ShaderProgram program{};
		if (!BuildShaderProgram(opts.inputPath, opts.entryPoint, opts.profile, opts.format, opts.optimization, opts.defines, opts.searchPaths, program))
		{
			return false;
		}

		const std::string manifest{ BuildManifest(*program.layout, opts) };
		const bool result{ WriteTextFile(opts.outputPath, manifest) };
		if (result)
		{
			std::cout << "[done] Generated " << opts.outputPath << "\n";
		}
		return result;
	}
}
