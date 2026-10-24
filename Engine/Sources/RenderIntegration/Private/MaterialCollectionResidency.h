#pragma once
#include <ZnEngine/Assets/ResMaterialParameterCollection.h>
#include <ZnEngine/Assets/Resource.h> // TResourcePtr
#include <ZnCore/Misc/Guid.h>
#include <cstdint>
#include <unordered_map>

namespace zen
{
	class MaterialCollectionBuffer; // ZnRenderer/MaterialCollectionBuffer.h

	/**
	* ResMaterialParameterCollection(純 CPU の値)→ MaterialCollectionBuffer(renderer 側 float4 レジスタ列)の翻訳層
	* (Docs/Design/MaterialParameterCollection.md)。コレクションごとにレジスタ範囲を確保し、値の世代が進んだら
	* 次フレームの Sync で書き直す(Flush = CollectNode::PrepareScene が GPU へコピー)。
	* 参照(TResourcePtr)を握るので、マテリアルが結線されている間はコレクションが生き続ける。
	* Renderer が Engine 型を知らずに済むための片方向アダプタ(TextureResidency と同じ位置づけ)。
	*/
	class MaterialCollectionResidency final
	{
	public:
		explicit MaterialCollectionResidency(MaterialCollectionBuffer& buffer);
		MaterialCollectionResidency(const MaterialCollectionResidency&) = delete;
		MaterialCollectionResidency& operator=(const MaterialCollectionResidency&) = delete;

		/**
		* コレクションのレジスタ範囲を確保して先頭レジスタを返す(初回は値も書く)。確保済みなら既存の先頭。
		* 容量溢れは MaterialCollectionBuffer::kInvalidRegister(参照は未解決のまま = 0 で描く)。
		*/
		[[nodiscard]] uint32_t Ensure(const TResourcePtr<ResMaterialParameterCollection>& collection);

		/** 世代が進んだコレクションの値をバッファへ書く(フレーム先頭に 1 回)。 */
		void Sync();

		[[nodiscard]] size_t TrackedCount() const noexcept { return _entries.size(); }

	private:
		struct Entry final
		{
			TResourcePtr<ResMaterialParameterCollection> collection{};
			uint32_t baseRegister{ 0xFFFFFFFFu };
			uint32_t registerCount{ 0 };
			uint32_t syncedGeneration{ 0 };
		};

		void Upload(Entry& entry);

		MaterialCollectionBuffer& _buffer;
		std::unordered_map<Guid, Entry> _entries{}; // コレクション Guid → レジスタ範囲
	};
}
