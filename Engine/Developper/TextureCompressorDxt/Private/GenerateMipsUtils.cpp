#include <ZnTextureCompressorDxt/GenerateMipsUtils.h>
#include <ZnImage/Image.h>
#include <ZnMinimalCore/Math/SimdVector.h>
#include <algorithm>

namespace zen
{
	namespace GenerateMipsUtils
	{

		class ImageKernel2D final
		{
		public:
			ImageKernel2D() = default;

			void BuildSeparatableGaussWithSharpen(uint32_t tableSize1D)
			{
				if (tableSize1D == 2)
				{
					_kernelWeight1D[0] = _kernelWeight1D[1] = 0.5f;
					_kernelWeights[0] = _kernelWeights[1] = _kernelWeights[2] = _kernelWeights[3] = 0.25f;
					return;
				}
			}

		private:
			inline constexpr static uint32_t MaxKernelSize{ 12 };
			float _kernelWeights[MaxKernelSize * MaxKernelSize]{};
			float _kernelWeight1D[MaxKernelSize]{};
		};

		//namespace
		//{
		//	double bessel0(double x)
		//	{
		//	}
		//	double Kaiser(double alpha, double halfWidth, double x)
		//	{
		//		const double ratio{ x / halfWidth };
		//	}
		//}

		// Boundary_Op
		enum class MipGenAddressMode
		{
			Wrap = 0,
			Clamp = 1,
		};

		namespace
		{
			template<MipGenAddressMode AddressMode>
			void LookupSourceMip(const ImageView2D sourceImageView, int32_t x, int32_t y)
			{
				if constexpr (AddressMode == MipGenAddressMode::Wrap)
				{
				
				}
				else if constexpr (AddressMode == MipGenAddressMode::Clamp)
				{
					x = std::clamp(x, 0, sourceImageView.GetWidth() - 1);
					y = std::clamp(x, 0, sourceImageView.GetHeight() - 1);
				}
				else
				{
					static_assert(false, "Unsupported address mode.");
				}
			}
		}

		ZEN_FORCEINLINE Simd::Simd4f Average2x2(
			Simd::Simd4f topL, Simd::Simd4f topR,
			Simd::Simd4f botL, Simd::Simd4f botR)
		{
			const Simd::Simd4f quarter{ Simd::Set1(0.25f) };
			// (topL + topR + botL + botR) * 0.25f
			Simd::Simd4f sumTop = Simd::Add(topL, topR);
			Simd::Simd4f sumBot = Simd::Add(botL, botR);
			Simd::Simd4f sumAll = Simd::Add(sumTop, sumBot);
			return Simd::Mul(sumAll, quarter);
		}

		void GenerateMipmaps2x2Simple(const ImageView2D& sourceImageData, ImageView2D& destImageData)
		{
			for (int32_t destY{ 0 }; destY < destImageData.GetHeight(); ++destY)
			{
				float* destRow = &destImageData.GetPixels(0, destY).Component(0);
				const float* sourceRow0 = &sourceImageData.GetPixels(0, destY * 2).Component(0);
				const float* sourceRow1 = &sourceImageData.GetPixels(0, destY * 2).Component(0);

				for (int32_t destX{ 0 }; destX < destImageData.GetWidth(); ++destX)
				{
					Simd::Simd4f topLeft = Simd::Load(&sourceRow0[0]);
					Simd::Simd4f topRight = Simd::Load(&sourceRow0[LinearColor::NumComponents]);
					Simd::Simd4f bottomLeft = Simd::Load(&sourceRow1[0]);
					Simd::Simd4f bottomRight = Simd::Load(&sourceRow1[LinearColor::NumComponents]);
;
					Simd::Store(&destRow[destX * LinearColor::NumComponents],
						Average2x2(topLeft, topRight, bottomLeft, bottomRight));
					sourceRow0 += LinearColor::NumComponents * 2;
					sourceRow1 += LinearColor::NumComponents * 2;
				}
			}
		}

		void GenerateMipmaps(const Image& baseImage, uint32_t minMipSize, std::vector<Image>& outMipmaps)
		{
			if (baseImage.GetImageFormat() != RawImageFormat::Rgba32f)
			{
				return;
			}


			const int32_t firstMipWidth{ baseImage.GetWidth() >> 1 };
			for (int32_t sliceIndex{ 0 }; sliceIndex < 1; ++sliceIndex)
			{
				// DownSample
				
				for (int32_t y{ 0 }; y < baseImage.GetHeight(); ++y)
				{
					for (int32_t x{ 0 }; x < baseImage.GetWidth(); ++x)
					{
						Simd::Simd4f color{ Simd::SetZero() };

						for (int32_t kernelY{ 0 }; kernelY < 8; ++y)
						{
							for (int32_t kernelX{ 0 }; kernelX < 8; ++x)
							{
								//LookupSourceMip()
							}
						}
					}
				}
			}
		}
	};
}