<?xml version="1.0" encoding="utf-8"?>
<TpsData xmlns:xsd="http://www.w3.org/2001/XMLSchema" xmlns:xsi="http://www.w3.org/2001/XMLSchema-instance">
  <Name>Mesh Processing Library (MeshSimplify)</Name>
  <Location>https://github.com/hhoppe/Mesh-processing-library</Location>
  <Function>Hugues Hoppe による progressive mesh / 属性つき二次誤差の簡約の著者実装。Zen の Hoppe 簡約器(HoppeSimplify.cpp)で、memoryless の縮約後にどの辺の費用を再評価するかの範囲(MeshSimplify.cpp の affectpq = 2: 残る頂点の辺と、その周りの面の対辺)の規則を参考にした。コードは写していない。</Function>
  <Files>Engine/Sources/MeshCook/Private/HoppeSimplify.cpp(@thirdparty Begin/End - MeshProcessingLibrary の範囲)</Files>
  <License>MIT License</License>
  <Copyright>Copyright (c) Microsoft Corporation</Copyright>
  <LicenseText>
MIT License

Copyright (c) Microsoft Corporation

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
  </LicenseText>
</TpsData>
