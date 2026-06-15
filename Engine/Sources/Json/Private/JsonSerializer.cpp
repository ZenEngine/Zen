#include <ZnJson/JsonSerializer.h>

#include <ZnFileSystem/FileHandle.h>
#include <ZnFileSystem/IFileProvider.h>

#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable: 5054)
#endif
#include <rapidjson/document.h>
#include <rapidjson/error/en.h>
#include <rapidjson/prettywriter.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

#include <cstring>
#include <span>

namespace zen
{
	class JsonWriter::Impl final
	{
	public:
		explicit Impl(const JsonWriteOptions options)
			: options{ options }
		{
		}

		rapidjson::Value* Attach(rapidjson::Value value)
		{
			if (stack.empty())
			{
				if (hasRoot)
				{
					SetError(u8"Only one root JSON value can be serialized.");
					return nullptr;
				}
				static_cast<rapidjson::Value&>(document).Swap(value);
				hasRoot = true;
				return &document;
			}

			rapidjson::Value* const parent{ stack.back() };
			if (parent->IsArray())
			{
				parent->PushBack(value, document.GetAllocator());
				return &(*parent)[parent->Size() - 1];
			}
			if (parent->IsObject() && nextName)
			{
				rapidjson::Value name{
					AsChar(nextName),
					static_cast<rapidjson::SizeType>(std::strlen(AsChar(nextName))),
					document.GetAllocator() };
				parent->AddMember(name, value, document.GetAllocator());
				nextName = nullptr;
				auto member{ parent->MemberEnd() - 1 };
				return &member->value;
			}

			SetError(u8"JSON object value requires a named field.");
			return nullptr;
		}

		void SetError(const StringView message)
		{
			if (error.IsEmpty())
			{
				error = message;
			}
		}

		rapidjson::Document document{};
		std::vector<rapidjson::Value*> stack{};
		const char8_t* nextName{ nullptr };
		bool hasRoot{ false };
		JsonWriteOptions options{};
		String error{};
	};

	JsonWriter::JsonWriter(const JsonWriteOptions options)
		: _impl{ std::make_unique<Impl>(options) }
	{
	}

	JsonWriter::~JsonWriter() = default;
	JsonWriter::JsonWriter(JsonWriter&&) noexcept = default;
	JsonWriter& JsonWriter::operator=(JsonWriter&&) noexcept = default;

	bool JsonWriter::HasError() const noexcept { return !_impl->error.IsEmpty(); }
	void JsonWriter::SetError(const StringView message) { _impl->SetError(message); }
	void JsonWriter::BeginField(const char8_t* name)
	{
		if (_impl->stack.empty() || !_impl->stack.back()->IsObject())
		{
			SetError(u8"JSON fields can only be written inside an object.");
			return;
		}
		if (_impl->nextName)
		{
			SetError(u8"Previous JSON field has no value.");
			return;
		}
		_impl->nextName = name;
	}
	void JsonWriter::EndField() {}

	void JsonWriter::BeginObject()
	{
		rapidjson::Value value{ rapidjson::kObjectType };
		if (rapidjson::Value* const attached{ _impl->Attach(std::move(value)) })
		{
			_impl->stack.push_back(attached);
		}
	}

	void JsonWriter::EndObject()
	{
		if (!_impl->stack.empty())
		{
			_impl->stack.pop_back();
		}
	}

	void JsonWriter::BeginArray()
	{
		rapidjson::Value value{ rapidjson::kArrayType };
		if (rapidjson::Value* const attached{ _impl->Attach(std::move(value)) })
		{
			_impl->stack.push_back(attached);
		}
	}

	void JsonWriter::EndArray() { EndObject(); }
	void JsonWriter::WriteNull() { _impl->Attach(rapidjson::Value{}); }
	void JsonWriter::WriteBool(const bool value) { _impl->Attach(rapidjson::Value{ value }); }
	void JsonWriter::WriteInt64(const int64_t value)
	{
		rapidjson::Value jsonValue;
		jsonValue.SetInt64(value);
		_impl->Attach(std::move(jsonValue));
	}

	void JsonWriter::WriteUInt64(const uint64_t value)
	{
		rapidjson::Value jsonValue;
		jsonValue.SetUint64(value);
		_impl->Attach(std::move(jsonValue));
	}

	void JsonWriter::WriteDouble(const double value)
	{
		rapidjson::Value jsonValue;
		jsonValue.SetDouble(value);
		_impl->Attach(std::move(jsonValue));
	}

	void JsonWriter::WriteString(const StringView value)
	{
		rapidjson::Value string{
			AsChar(value.data()),
			static_cast<rapidjson::SizeType>(value.size()),
			_impl->document.GetAllocator() };
		_impl->Attach(std::move(string));
	}

	void JsonWriter::SerializeBytes(const void* data, const size_t size)
	{
		BeginArray();
		const uint8_t* const bytes{ static_cast<const uint8_t*>(data) };
		for (size_t index{ 0 }; index < size; ++index)
		{
			WriteUInt64(bytes[index]);
		}
		EndArray();
	}

	JsonResult JsonWriter::Finish()
	{
		if (HasError())
		{
			return JsonResult{ .error = _impl->error, .success = false };
		}
		if (!_impl->stack.empty() || _impl->nextName)
		{
			return JsonResult{
				.error = u8"JSON serialization ended with an incomplete object or array.",
				.success = false,
			};
		}
		if (!_impl->hasRoot)
		{
			return JsonResult{ .error = u8"No JSON value was serialized.", .success = false };
		}

		rapidjson::StringBuffer buffer{};
		if (_impl->options.pretty)
		{
			rapidjson::PrettyWriter<rapidjson::StringBuffer> writer{ buffer };
			writer.SetIndent(' ', _impl->options.indentSpaces);
			_impl->document.Accept(writer);
		}
		else
		{
			rapidjson::Writer<rapidjson::StringBuffer> writer{ buffer };
			_impl->document.Accept(writer);
		}
		return JsonResult{
			.text = String{ AsUtf8(buffer.GetString(), buffer.GetSize()) },
			.success = true,
		};
	}

	class JsonReader::Impl final
	{
	public:
		Impl(const StringView json, const JsonReadOptions options)
			: options{ options }
		{
			document.Parse(
				AsChar(json.data()),
				static_cast<rapidjson::SizeType>(json.size()));
			if (document.HasParseError())
			{
				error = AsUtf8(rapidjson::GetParseError_En(document.GetParseError()));
				errorOffset = document.GetErrorOffset();
				return;
			}
			stack.push_back(&document);
		}

		[[nodiscard]] const rapidjson::Value* Current() const noexcept
		{
			return stack.empty() ? nullptr : stack.back();
		}

		void SetError(const StringView message)
		{
			if (error.IsEmpty())
			{
				error = message;
			}
		}

		rapidjson::Document document{};
		std::vector<const rapidjson::Value*> stack{};
		JsonReadOptions options{};
		String error{};
		size_t errorOffset{ 0 };
	};

	JsonReader::JsonReader(const StringView json, const JsonReadOptions options)
		: _impl{ std::make_unique<Impl>(json, options) }
	{
	}

	JsonReader::~JsonReader() = default;
	JsonReader::JsonReader(JsonReader&&) noexcept = default;
	JsonReader& JsonReader::operator=(JsonReader&&) noexcept = default;

	bool JsonReader::HasError() const noexcept { return !_impl->error.IsEmpty(); }
	void JsonReader::SetError(const StringView message) { _impl->SetError(message); }
	StringView JsonReader::GetError() const noexcept { return _impl->error; }
	size_t JsonReader::GetErrorOffset() const noexcept { return _impl->errorOffset; }

	bool JsonReader::BeginField(const char8_t* name)
	{
		const rapidjson::Value* const object{ _impl->Current() };
		if (!object || !object->IsObject())
		{
			SetError(u8"Expected a JSON object.");
			return false;
		}
		const auto member{ object->FindMember(AsChar(name)) };
		if (member == object->MemberEnd())
		{
			if (!_impl->options.allowMissingFields)
			{
				String message{ u8"Missing JSON field: " };
				message += name;
				SetError(message);
			}
			return false;
		}
		_impl->stack.push_back(&member->value);
		return true;
	}

	void JsonReader::EndField()
	{
		if (_impl->stack.size() > 1)
		{
			_impl->stack.pop_back();
		}
	}

	bool JsonReader::BeginObject()
	{
		if (!_impl->Current() || !_impl->Current()->IsObject())
		{
			SetError(u8"Expected a JSON object.");
			return false;
		}
		return true;
	}

	bool JsonReader::BeginArray(size_t& size)
	{
		if (!_impl->Current() || !_impl->Current()->IsArray())
		{
			SetError(u8"Expected a JSON array.");
			return false;
		}
		size = _impl->Current()->Size();
		return true;
	}

	void JsonReader::EndArray() {}

	bool JsonReader::BeginArrayElement(const size_t index)
	{
		const rapidjson::Value* const array{ _impl->Current() };
		if (!array || !array->IsArray() || index >= array->Size())
		{
			SetError(u8"JSON array index is out of range.");
			return false;
		}
		_impl->stack.push_back(&(*array)[static_cast<rapidjson::SizeType>(index)]);
		return true;
	}

	void JsonReader::EndArrayElement() { EndField(); }
	bool JsonReader::IsNull() const { return _impl->Current() && _impl->Current()->IsNull(); }

	bool JsonReader::ReadBool(bool& value)
	{
		if (!_impl->Current() || !_impl->Current()->IsBool())
		{
			SetError(u8"Expected a JSON boolean.");
			return false;
		}
		value = _impl->Current()->GetBool();
		return true;
	}

	bool JsonReader::ReadInt64(int64_t& value)
	{
		if (!_impl->Current() || !_impl->Current()->IsInt64())
		{
			SetError(u8"Expected a signed JSON integer.");
			return false;
		}
		value = _impl->Current()->GetInt64();
		return true;
	}

	bool JsonReader::ReadUInt64(uint64_t& value)
	{
		if (!_impl->Current() || !_impl->Current()->IsUint64())
		{
			SetError(u8"Expected an unsigned JSON integer.");
			return false;
		}
		value = _impl->Current()->GetUint64();
		return true;
	}

	bool JsonReader::ReadDouble(double& value)
	{
		if (!_impl->Current() || !_impl->Current()->IsNumber())
		{
			SetError(u8"Expected a JSON number.");
			return false;
		}
		value = _impl->Current()->GetDouble();
		return true;
	}

	bool JsonReader::ReadString(String& value)
	{
		if (!_impl->Current() || !_impl->Current()->IsString())
		{
			SetError(u8"Expected a JSON string.");
			return false;
		}
		value.assign(
			reinterpret_cast<const char8_t*>(_impl->Current()->GetString()),
			_impl->Current()->GetStringLength());
		return true;
	}

	void JsonReader::SerializeBytes(void* data, const size_t size)
	{
		size_t count{};
		if (!BeginArray(count) || count != size)
		{
			SetError(u8"JSON byte array has an unexpected size.");
			return;
		}
		uint8_t* const bytes{ static_cast<uint8_t*>(data) };
		for (size_t index{ 0 }; index < size && !HasError(); ++index)
		{
			if (BeginArrayElement(index))
			{
				uint64_t byte{};
				if (ReadUInt64(byte) && byte <= 255)
				{
					bytes[index] = static_cast<uint8_t>(byte);
				}
				else if (!HasError())
				{
					SetError(u8"JSON byte value is out of range.");
				}
				EndArrayElement();
			}
		}
	}

	bool WriteJsonFile(const StringView path, const StringView json)
	{
		std::unique_ptr<IFileHandle> file{
			IFileProvider::GetPhysicalProvider().OpenWrite(path) };
		if (!file)
		{
			return false;
		}
		const bool written{
			file->Write(std::span<const std::byte>{
				reinterpret_cast<const std::byte*>(json.data()),
				json.size() }) };
		return written && file->Flush();
	}

	JsonResult ReadJsonFile(const StringView path)
	{
		std::unique_ptr<IFileHandle> file{
			IFileProvider::GetPhysicalProvider().OpenRead(path) };
		if (!file)
		{
			return JsonResult{ .error = u8"Failed to open JSON file.", .success = false };
		}
		const int64_t size{ file->Size() };
		if (size < 0)
		{
			return JsonResult{ .error = u8"Failed to query JSON file size.", .success = false };
		}
		String text{};
		text.resize(static_cast<size_t>(size));
		if (size > 0
			&& !file->ReadExactly(std::span<std::byte>{
				reinterpret_cast<std::byte*>(text.data()),
				text.size() }))
		{
			return JsonResult{ .error = u8"Failed to read JSON file.", .success = false };
		}
		return JsonResult{ .text = std::move(text), .success = true };
	}
}
