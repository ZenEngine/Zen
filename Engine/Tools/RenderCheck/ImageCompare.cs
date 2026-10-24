// RenderCheck の画像比較(Invoke-RenderCheck.ps1 が Add-Type で読み込む)。
// Windows PowerShell 5.1 の Add-Type は C# 5 相当のコンパイラなので、文字列補間・式形式メンバー・out var 等は使わない。
using System;
using System.Collections.Generic;
using System.Drawing;
using System.Drawing.Imaging;
using System.Runtime.InteropServices;

namespace ZenRenderCheck
{
	/** 8bit BGRA(PNG を 32bpp ARGB で読んだもの)。Stride は Width * 4 に詰めてある。 */
	public sealed class ImageData
	{
		public int Width;
		public int Height;
		public byte[] Bgra;
	}

	public sealed class CompareResult
	{
		public bool SameSize;
		public long ChangedPixels;   // チャンネル差の最大が threshold を超えた画素
		public double ChangedRatio;
		public int MaxDiff;          // 全画素・全チャンネルの最大差(0..255)
		public double Psnr;          // RGB の PSNR(dB)。完全一致は +∞
		public bool Identical;       // 全画素一致(threshold に依らない)
	}

	public static class ImageCompare
	{
		public static ImageData Load(string path)
		{
			using (Bitmap bitmap = new Bitmap(path))
			{
				Rectangle rect = new Rectangle(0, 0, bitmap.Width, bitmap.Height);
				BitmapData data = bitmap.LockBits(rect, ImageLockMode.ReadOnly, PixelFormat.Format32bppArgb);
				try
				{
					ImageData image = new ImageData();
					image.Width = bitmap.Width;
					image.Height = bitmap.Height;
					image.Bgra = new byte[bitmap.Width * bitmap.Height * 4];
					for (int y = 0; y < bitmap.Height; ++y)
					{
						Marshal.Copy(IntPtr.Add(data.Scan0, y * data.Stride), image.Bgra, y * bitmap.Width * 4, bitmap.Width * 4);
					}
					return image;
				}
				finally
				{
					bitmap.UnlockBits(data);
				}
			}
		}

		private static int PixelDiff(byte[] a, byte[] b, int i)
		{
			int d0 = Math.Abs(a[i] - b[i]);
			int d1 = Math.Abs(a[i + 1] - b[i + 1]);
			int d2 = Math.Abs(a[i + 2] - b[i + 2]);
			return Math.Max(d0, Math.Max(d1, d2));
		}

		public static CompareResult Compare(ImageData a, ImageData b, int threshold)
		{
			CompareResult result = new CompareResult();
			result.SameSize = a.Width == b.Width && a.Height == b.Height;
			if (!result.SameSize)
			{
				result.ChangedRatio = 1.0;
				result.MaxDiff = 255;
				result.Psnr = 0.0;
				return result;
			}
			double squaredError = 0.0;
			int n = a.Bgra.Length;
			for (int i = 0; i < n; i += 4)
			{
				int d = PixelDiff(a.Bgra, b.Bgra, i);
				if (d > threshold) { ++result.ChangedPixels; }
				if (d > result.MaxDiff) { result.MaxDiff = d; }
				for (int c = 0; c < 3; ++c)
				{
					double e = a.Bgra[i + c] - b.Bgra[i + c];
					squaredError += e * e;
				}
			}
			long pixelCount = (long)a.Width * a.Height;
			result.ChangedRatio = pixelCount > 0 ? (double)result.ChangedPixels / pixelCount : 0.0;
			result.Identical = result.MaxDiff == 0;
			double mse = pixelCount > 0 ? squaredError / (pixelCount * 3.0) : 0.0;
			result.Psnr = mse <= 0.0 ? double.PositiveInfinity : 10.0 * Math.Log10(255.0 * 255.0 / mse);
			return result;
		}

		/** 変化量を明るさにした差分画像(0 = 黒、差があれば 64 以上の黄)。 */
		public static void WriteDiffImage(ImageData a, ImageData b, string path)
		{
			int width = Math.Min(a.Width, b.Width);
			int height = Math.Min(a.Height, b.Height);
			using (Bitmap output = new Bitmap(width, height, PixelFormat.Format32bppArgb))
			{
				Rectangle rect = new Rectangle(0, 0, width, height);
				BitmapData data = output.LockBits(rect, ImageLockMode.WriteOnly, PixelFormat.Format32bppArgb);
				try
				{
					byte[] row = new byte[width * 4];
					for (int y = 0; y < height; ++y)
					{
						for (int x = 0; x < width; ++x)
						{
							int ia = (y * a.Width + x) * 4;
							int ib = (y * b.Width + x) * 4; // 寸法が違う画像どうしでも各画像の幅で添字を取る
							int d = Math.Max(Math.Abs(a.Bgra[ia] - b.Bgra[ib]),
								Math.Max(Math.Abs(a.Bgra[ia + 1] - b.Bgra[ib + 1]), Math.Abs(a.Bgra[ia + 2] - b.Bgra[ib + 2])));
							byte v = (byte)(d == 0 ? 0 : Math.Min(255, 64 + d * 8));
							row[x * 4] = 0;
							row[x * 4 + 1] = v;
							row[x * 4 + 2] = v;
							row[x * 4 + 3] = 255;
						}
						Marshal.Copy(row, 0, IntPtr.Add(data.Scan0, y * data.Stride), width * 4);
					}
				}
				finally
				{
					output.UnlockBits(data);
				}
				output.Save(path, ImageFormat.Png);
			}
		}

		/** 画素が暗すぎない(どれかのチャンネルが minValue 以上)割合。真っ黒な画像どうしの一致で通らないための健全性検査。 */
		public static double NonBlackRatio(ImageData image, int minValue)
		{
			long count = 0;
			for (int i = 0; i < image.Bgra.Length; i += 4)
			{
				if (image.Bgra[i] >= minValue || image.Bgra[i + 1] >= minValue || image.Bgra[i + 2] >= minValue) { ++count; }
			}
			long pixelCount = (long)image.Width * image.Height;
			return pixelCount > 0 ? (double)count / pixelCount : 0.0;
		}

		/**
		* パレットによる分類。classes = 分類名 → 色(RGB)の配列。各画素は tolerance 以内で一致した最初の分類に数え、
		* どれにも一致しなければ "other"。返り値 = 分類名 → 画素の割合。
		*/
		public static Dictionary<string, double> Classify(ImageData image, Dictionary<string, int[][]> classes, int tolerance)
		{
			Dictionary<string, long> counts = new Dictionary<string, long>();
			foreach (string name in classes.Keys) { counts[name] = 0; }
			counts["other"] = 0;
			for (int i = 0; i < image.Bgra.Length; i += 4)
			{
				int r = image.Bgra[i + 2];
				int g = image.Bgra[i + 1];
				int b = image.Bgra[i];
				string matched = "other";
				foreach (KeyValuePair<string, int[][]> entry in classes)
				{
					bool hit = false;
					foreach (int[] color in entry.Value)
					{
						if (Math.Abs(r - color[0]) <= tolerance && Math.Abs(g - color[1]) <= tolerance && Math.Abs(b - color[2]) <= tolerance)
						{
							hit = true;
							break;
						}
					}
					if (hit)
					{
						matched = entry.Key;
						break;
					}
				}
				counts[matched] = counts[matched] + 1;
			}
			Dictionary<string, double> ratios = new Dictionary<string, double>();
			long pixelCount = (long)image.Width * image.Height;
			foreach (KeyValuePair<string, long> entry in counts)
			{
				ratios[entry.Key] = pixelCount > 0 ? (double)entry.Value / pixelCount : 0.0;
			}
			return ratios;
		}
	}
}
