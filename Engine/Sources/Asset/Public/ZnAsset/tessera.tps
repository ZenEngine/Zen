<?xml version="1.0" encoding="utf-8"?>
<!-- このフォルダで tessera のコードを参考にした箇所(// @thirdparty Begin - tessera 〜 End で囲んだ範囲)の記録。 -->
<TpsData>
  <Name>tessera</Name>
  <Location>Engine/Sources/Asset/Public/ZnAsset/</Location>
  <Function>ZPRB を開くときの一括検証(ProductVerifier)で、UTF-8 を検証するバイト数の上限の式(blob の 16 倍 + 64KiB)。tessera(https://github.com/emrahsungu/tessera、commit 42ac63955c20715ca13b615f9e48333fe2428155)の cpp/include/tessera/tessera_reader.hpp(Verifier の utf8_left_)に倣った。</Function>
  <Files>
    <File>ProductBlob.h</File>
  </Files>
  <License>Apache-2.0</License>
  <Copyright>Copyright (c) Tessera contributors.</Copyright>
  <LicenseText>Engine/Sources/Core/Private/Strings/tessera.LICENSE.txt(Apache License 2.0 の全文。tessera の LICENSE の複製。tessera に NOTICE ファイルは無い)</LicenseText>
</TpsData>
