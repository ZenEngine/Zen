#pragma once
#include <ZnRenderCore/RenderCoreApi.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <cstdint>
#include <vector>

namespace zen
{
	/**
	* 動的サンプラ(rhi::SamplerDesc)の重複排除キャッシュ。同じ記述は同じ bindless サンプラ index を返す。
	* bindless サンプラヒープは小さい(BindlessSamplerCapacity=256)ので、マテリアルごとに作らず
	* 「記述の種類」ごとに 1 スロットを共有する。
	*
	* スロット 0 は**常に LinearWrap(トライリニア)**で、生成時に確保する = サンプラ index を持たない
	* 素の SRV index(上位 8bit が 0)がシェーダで既定サンプラへ復号されるための不変条件
	* (ZnShaders/Scene/ZenMaterial.slang の sampleBindless2D 群が前提にしている)。
	*
	* 単一スレッド(資源所有スレッド)前提。破棄は dtor で一括(RHI 側で遅延解放)。
	*/
	class ZNRENDERCORE_API SamplerCache final
	{
	public:
		/** 既定サンプラ(index 0)の記述。 */
		[[nodiscard]] static rhi::SamplerDesc DefaultDesc() noexcept;
		static constexpr uint32_t kDefaultSamplerIndex{ 0 };

		explicit SamplerCache(rhi::Device& device);
		~SamplerCache();

		SamplerCache(const SamplerCache&) = delete;
		SamplerCache& operator=(const SamplerCache&) = delete;

		/**
		* 記述に一致するサンプラの bindless index(GetOrCreate)。debugName は同一性に含めない。
		* ヒープ満杯で生成できない場合は既定サンプラ(index 0)へ縮退し警告を出す。
		*/
		[[nodiscard]] uint32_t GetOrCreate(const rhi::SamplerDesc& desc);

		[[nodiscard]] uint32_t Count() const noexcept { return static_cast<uint32_t>(_entries.size()); }

	private:
		struct Entry final
		{
			rhi::SamplerDesc desc{};
			rhi::SamplerHandle handle{};
			uint32_t index{ rhi::InvalidBindlessIndex };
		};

		rhi::Device& _device;
		std::vector<Entry> _entries{};
	};

	/** 2 つのサンプラ記述が同じサンプラを表すか(debugName を除く全フィールド比較)。 */
	[[nodiscard]] ZNRENDERCORE_API bool SamplerDescEquals(const rhi::SamplerDesc& a, const rhi::SamplerDesc& b) noexcept;
}
