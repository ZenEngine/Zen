# 参照画像 (ゴールデン) ディレクトリ

このディレクトリには FLIP 画像テストで使用する参照画像（ゴールデン）を格納します。

## 使い方

### 参照画像の追加

テスト画像を参照画像として登録するには以下の C# CLI を使用します:

```bash
dotnet run --project Engine/Tools/ImageTest/ImageTest.Cli/ImageTest.Cli.csproj -c Release -- \
  promote-reference \
  --test-dir /tmp/test_images \
  --reference-dir Engine/Tests/ImageTest/Reference
```

### ディレクトリ構造

```
Reference/
├── GBufferAlbedo.png
├── GBufferNormal.png
├── GBufferDepth.png
└── ...
```

各 `.png` ファイルが1つのテストケースに対応します。

## Git LFS の推奨

画像ファイルはサイズが大きいため、Git LFS の使用を推奨します:

```bash
git lfs install
git lfs track "Engine/Tests/ImageTest/Reference/*.png"
git add .gitattributes
```
