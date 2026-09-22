#include <ZnEngine/Entity/ComponentFieldAccess.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/EntityComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Reflection/TypeInfo.h>
#include <cstring>

namespace zen
{
	namespace
	{
		[[nodiscard]] bool IsBlittableReflectedStruct(const TypeInfo& type);

		/**
		* フィールド/要素の転送サイズ。0 = 汎用転送不可(String/Vector/ResourceRef/非 blittable struct)。
		* ResourceRef は所有ハンドル(生 memcpy 禁止)のためここでは 0 —— 専用 API が扱う。
		*/
		[[nodiscard]] uint32_t GetTransferSize(const ReflectedTypeDesc& desc)
		{
			switch (desc.kind)
			{
			case ReflectedKind::Enum:
				return desc.structType != nullptr ? desc.structType->GetSize() : 0;
			case ReflectedKind::Struct:
				return desc.structType != nullptr && IsBlittableReflectedStruct(*desc.structType)
					? desc.structType->GetSize()
					: 0;
			case ReflectedKind::String:
			case ReflectedKind::Vector:
			case ReflectedKind::ResourceRef:
			case ReflectedKind::None:
				return 0;
			default:
				return GetReflectedKindSize(desc.kind);
			}
		}

		[[nodiscard]] bool IsBlittableReflectedStruct(const TypeInfo& type)
		{
			for (const TypeInfo* current{ &type }; current != nullptr; current = current->GetSuper())
			{
				for (const ReflectedField& field : current->GetFields())
				{
					if (GetTransferSize(field.type) == 0)
					{
						return false;
					}
				}
			}
			return true;
		}

		/**
		* 多相一致でコンポーネントを検索する(基底型 ID でも派生インスタンスに届く)。
		* Entity::FindComponentByType(TSubclassOf) は実型の完全一致仕様(SceneSync の upsert 用)なので使わない。
		*/
		[[nodiscard]] EntityComponent* FindComponentPolymorphic(Entity& entity, const TypeInfo& type)
		{
			EntityComponent* found{ nullptr };
			entity.ForEachComponent([&](EntityComponent& component)
				{
					if (found == nullptr && component.GetTypeInfo().IsChildOf(type))
					{
						found = &component;
					}
				});
			return found;
		}

		/** 個体(serial)で引く。その Entity に付いていて、かつ要求された型として読める(多相一致)ときだけ返す。 */
		[[nodiscard]] EntityComponent* FindComponentBySerial(Entity& entity, const uint64_t serial, const TypeInfo* type)
		{
			EntityComponent* found{ nullptr };
			entity.ForEachComponent([&](EntityComponent& component)
				{
					if (found == nullptr && component.GetComponentHandle().serial == serial
						&& (type == nullptr || component.GetTypeInfo().IsChildOf(*type)))
					{
						found = &component;
					}
				});
			return found;
		}

		struct ResolvedField final
		{
			EntityComponent* component{ nullptr };
			const ReflectedField* field{ nullptr };

			[[nodiscard]] std::byte* ValuePtr() const noexcept
			{
				return reinterpret_cast<std::byte*>(component) + field->offset;
			}
		};

		/** entity → 型 → コンポーネント → フィールドの解決(単一継承前提でオフセット直用)。 */
		[[nodiscard]] ResolvedField ResolveField(
			World& world, EntityHandle entityId, uint32_t componentTypeId, uint32_t fieldId, uint64_t componentSerial)
		{
			Entity* entity{ world.GetEntity(entityId) };
			if (entity == nullptr)
			{
				return {};
			}
			const TypeInfo* type{ TypeRegistry::Get().FindByTypeId(componentTypeId) };
			if (type == nullptr || !type->IsChildOf(EntityComponent::StaticTypeInfo()))
			{
				return {};
			}
			// serial 指定 = その個体(同型が複数あっても取り違えない)。0 = その型の最初の 1 個。
			EntityComponent* component{ componentSerial != 0
				? FindComponentBySerial(*entity, componentSerial, type)
				: FindComponentPolymorphic(*entity, *type) };
			if (component == nullptr)
			{
				return {};
			}
			const ReflectedField* field{ type->FindFieldInHierarchy(fieldId) };
			if (field == nullptr)
			{
				return {};
			}
			return ResolvedField{ component, field };
		}
	}

	ResolvedComponentField ResolveComponentField(
		World& world, EntityHandle entityId, uint32_t componentTypeId, uint32_t fieldId, uint64_t componentSerial)
	{
		const ResolvedField resolved{ ResolveField(world, entityId, componentTypeId, fieldId, componentSerial) };
		if (resolved.component == nullptr)
		{
			return {};
		}
		ResolvedComponentField result{};
		result.component = resolved.component;
		result.offset = resolved.field->offset;
		result.size = GetTransferSize(resolved.field->type);
		result.kind = resolved.field->type.kind;
		result.bitMask = resolved.field->type.bitMask;
		result.setterFn = resolved.field->setterFn;
		return result;
	}

	bool HasComponentByTypeId(World& world, EntityHandle entityId, uint32_t componentTypeId)
	{
		Entity* entity{ world.GetEntity(entityId) };
		if (entity == nullptr)
		{
			return false;
		}
		const TypeInfo* type{ TypeRegistry::Get().FindByTypeId(componentTypeId) };
		if (type == nullptr || !type->IsChildOf(EntityComponent::StaticTypeInfo()))
		{
			return false;
		}
		return FindComponentPolymorphic(*entity, *type) != nullptr;
	}

	uint64_t FindComponentSerialByTypeId(World& world, EntityHandle entityId, uint32_t componentTypeId)
	{
		Entity* entity{ world.GetEntity(entityId) };
		const TypeInfo* type{ entity != nullptr ? TypeRegistry::Get().FindByTypeId(componentTypeId) : nullptr };
		if (type == nullptr || !type->IsChildOf(EntityComponent::StaticTypeInfo()))
		{
			return 0;
		}
		const EntityComponent* component{ FindComponentPolymorphic(*entity, *type) };
		return component != nullptr ? component->GetComponentHandle().serial : 0;
	}

	uint32_t GetComponentTypeIdBySerial(World& world, EntityHandle entityId, uint64_t componentSerial)
	{
		Entity* entity{ world.GetEntity(entityId) };
		if (entity == nullptr || componentSerial == 0)
		{
			return 0;
		}
		const EntityComponent* component{ FindComponentBySerial(*entity, componentSerial, nullptr) };
		return component != nullptr ? component->GetTypeInfo().GetTypeId() : 0;
	}

	uint32_t GetComponentTypeIds(
		World& world, EntityHandle entityId, uint32_t* outTypeIds, uint32_t capacity, uint64_t* outSerials)
	{
		Entity* entity{ world.GetEntity(entityId) };
		if (entity == nullptr)
		{
			return 0;
		}
		uint32_t count{ 0 };
		entity->ForEachComponent([&](EntityComponent& component)
			{
				if (outTypeIds != nullptr && count < capacity)
				{
					outTypeIds[count] = component.GetTypeInfo().GetTypeId();
				}
				if (outSerials != nullptr && count < capacity)
				{
					outSerials[count] = component.GetComponentHandle().serial;
				}
				++count;
			});
		return count;
	}

	bool ReadComponentField(
		World& world, EntityHandle entityId, uint32_t componentTypeId, uint32_t fieldId, void* outValue, uint32_t valueSize,
		uint64_t componentSerial)
	{
		const ResolvedField resolved{ ResolveField(world, entityId, componentTypeId, fieldId, componentSerial) };
		if (resolved.component == nullptr || outValue == nullptr)
		{
			return false;
		}
		const uint32_t size{ GetTransferSize(resolved.field->type) };
		if (size == 0 || size != valueSize)
		{
			return false;
		}
		if (resolved.field->type.bitMask != 0)
		{
			*static_cast<bool*>(outValue) = ReadReflectedBool(resolved.ValuePtr(), resolved.field->type);
			return true;
		}
		std::memcpy(outValue, resolved.ValuePtr(), size);
		return true;
	}

	bool WriteComponentField(
		World& world, EntityHandle entityId, uint32_t componentTypeId, uint32_t fieldId, const void* value, uint32_t valueSize,
		uint64_t componentSerial)
	{
		const ResolvedField resolved{ ResolveField(world, entityId, componentTypeId, fieldId, componentSerial) };
		if (resolved.component == nullptr || value == nullptr)
		{
			return false;
		}
		const uint32_t size{ GetTransferSize(resolved.field->type) };
		if (size == 0 || size != valueSize)
		{
			return false;
		}
		if (resolved.field->setterFn != nullptr)
		{
			// 「正しい書き込み口」がある = 直書きでは飛ぶ副作用を持つ。ライブ書き込みなので通す。
			resolved.field->setterFn(resolved.component, value);
		}
		else if (resolved.field->type.bitMask != 0)
		{
			WriteReflectedBool(resolved.ValuePtr(), resolved.field->type, *static_cast<const bool*>(value));
		}
		else
		{
			std::memcpy(resolved.ValuePtr(), value, size);
		}
		// setter 内の MarkChanged と重複してもフレーム内 dedup(change tick)で 1 回に畳まれる。
		resolved.component->MarkChanged();
		return true;
	}

	bool ReadComponentAssetRef(
		World& world, EntityHandle entityId, uint32_t componentTypeId, uint32_t fieldId, Guid& outResourceId,
		uint64_t componentSerial)
	{
		const ResolvedField resolved{ ResolveField(world, entityId, componentTypeId, fieldId, componentSerial) };
		if (resolved.component == nullptr || resolved.field->type.kind != ReflectedKind::ResourceRef)
		{
			return false;
		}
		// TResourcePtr は identity の Guid を先頭メンバに置く契約(Resource.h)。読みはそこから 16B。
		std::memcpy(&outResourceId, resolved.ValuePtr(), sizeof(Guid));
		return true;
	}

	bool WriteComponentAssetRef(
		World& world, EntityHandle entityId, uint32_t componentTypeId, uint32_t fieldId, const Guid& assetId,
		uint64_t componentSerial)
	{
		const ResolvedField resolved{ ResolveField(world, entityId, componentTypeId, fieldId, componentSerial) };
		if (resolved.component == nullptr || resolved.field->type.kind != ReflectedKind::ResourceRef
			|| resolved.field->type.resourceAssignFn == nullptr)
		{
			return false;
		}
		resolved.field->type.resourceAssignFn(resolved.ValuePtr(), assetId);
		// セッターを通らない reflection 代入なのでここでマークする(描画反映は binder の PreRender flush)。
		resolved.component->MarkChanged();
		return true;
	}
}
