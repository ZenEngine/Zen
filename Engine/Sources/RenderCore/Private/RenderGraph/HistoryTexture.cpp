#include <ZnRenderCore/RenderGraph/HistoryTexture.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/AssertionMacros.h>
#include <string>
#include <cstdint>
#include <utility>

namespace zen
{
	namespace
	{
		[[nodiscard]] std::u8string MakeHistoryName(const char8_t* base, const char8_t* suffix)
		{
			std::u8string name{ base != nullptr ? base : u8"HistoryTexture" };
			name += suffix;
			return name;
		}
	}

	HistoryTexture::HistoryTexture(rhi::Device& device, const char8_t* debugName, rhi::PipelineAccess steadyAccess)
		: _device{ &device }
		, _namePrev{ MakeHistoryName(debugName, u8"(Prev)") }
		, _nameCur{ MakeHistoryName(debugName, u8"(Cur)") }
		, _steadyAccess{ steadyAccess }
	{
		// 読み側の不変条件が成立するアクセスであること(steadyAccess は prev の SRV 読み開始状態を兼ねる)。
		ZEN_EXPECTS(steadyAccess == rhi::PipelineAccess::SrvPixel || steadyAccess == rhi::PipelineAccess::SrvCompute
			|| steadyAccess == rhi::PipelineAccess::SrvNonPixel);
	}

	HistoryTexture::~HistoryTexture()
	{
		ReleaseTextures();
	}

	HistoryTexture::HistoryTexture(HistoryTexture&& other) noexcept
		: _device{ other._device }
		, _namePrev{ std::move(other._namePrev) }
		, _nameCur{ std::move(other._nameCur) }
		, _steadyAccess{ other._steadyAccess }
		, _desc{ other._desc }
		, _parity{ other._parity }
		, _hasHistory{ other._hasHistory }
		, _lastImportFrame{ other._lastImportFrame }
	{
		_textures[0] = other._textures[0];
		_textures[1] = other._textures[1];
		other._textures[0] = {};
		other._textures[1] = {};
		other._hasHistory = false;
	}

	HistoryTexture& HistoryTexture::operator=(HistoryTexture&& other) noexcept
	{
		if (this != &other)
		{
			ReleaseTextures();
			_device = other._device;
			_namePrev = std::move(other._namePrev);
			_nameCur = std::move(other._nameCur);
			_steadyAccess = other._steadyAccess;
			_textures[0] = other._textures[0];
			_textures[1] = other._textures[1];
			_desc = other._desc;
			_parity = other._parity;
			_hasHistory = other._hasHistory;
			_lastImportFrame = other._lastImportFrame;
			other._textures[0] = {};
			other._textures[1] = {};
			other._hasHistory = false;
		}
		return *this;
	}

	bool HistoryTexture::DescChanged(const rhi::TextureDesc& desc) const noexcept
	{
		return _desc.width != desc.width
			|| _desc.height != desc.height
			|| _desc.depthOrArraySize != desc.depthOrArraySize
			|| _desc.format != desc.format
			|| _desc.numMipLevels != desc.numMipLevels
			|| _desc.numSamples != desc.numSamples
			|| _desc.dimension != desc.dimension
			|| _desc.usage != desc.usage
			|| _desc.srgb != desc.srgb;
	}

	void HistoryTexture::ReleaseTextures() noexcept
	{
		// DestroyTexture はフェンス完了まで遅延解放されるため、インフライトでも安全(SkyLightFeature と同じ契約)。
		if (_device != nullptr)
		{
			if (_textures[0].IsValid()) { _device->DestroyTexture(_textures[0]); }
			if (_textures[1].IsValid()) { _device->DestroyTexture(_textures[1]); }
		}
		_textures[0] = {};
		_textures[1] = {};
	}

	HistoryTextureHandles HistoryTexture::Import(RenderGraph& graph, const rhi::TextureDesc& desc, uint64_t frameIndex)
	{
		// フレームにつき 1 回だけ(2 回呼ぶとパリティが壊れ、prev と cur が同一物理テクスチャを指しうる)。
		ZEN_EXPECTS(_lastImportFrame != frameIndex);
		_lastImportFrame = frameIndex;

		// 初回、またはリサイズ/フォーマット変更で作り直し(履歴は無効化)。
		if (!_textures[0].IsValid() || DescChanged(desc))
		{
			ReleaseTextures();
			rhi::TextureCreateDesc createDesc{};
			static_cast<rhi::TextureDesc&>(createDesc) = desc;
			createDesc.debugName = _namePrev.c_str(); // 物理名は代表 1 つで足りる(役割は毎フレーム入れ替わる)
			_textures[0] = _device->CreateTexture(createDesc);
			createDesc.debugName = _nameCur.c_str();
			_textures[1] = _device->CreateTexture(createDesc);
			_desc = desc;
			_parity = 0;
			_hasHistory = false;
		}

		HistoryTextureHandles handles{};
		handles.valid = _hasHistory;

		// prev: 前グラフ終端で steadyAccess へ遷移済み(epilogue 不変条件)。履歴が無いときは内容未定義なので
		// Undefined(discard)で import し、消費側は valid==false を見て読まない。
		handles.prev = graph.ImportTexture(_namePrev.c_str(), _textures[_parity ^ 1u], _desc,
			_hasHistory ? _steadyAccess : rhi::PipelineAccess::Undefined, _steadyAccess);

		// cur: 常に discard で import(前々フレームの内容は使わない)。消費側が全域を上書きする契約。
		handles.cur = graph.ImportTexture(_nameCur.c_str(), _textures[_parity], _desc,
			rhi::PipelineAccess::Undefined, _steadyAccess);

		// 今フレームの cur が次フレームの prev になる。
		_hasHistory = true;
		_parity ^= 1u;
		return handles;
	}
}
