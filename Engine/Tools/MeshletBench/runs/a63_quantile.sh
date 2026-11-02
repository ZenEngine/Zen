# MeshletCookQuality.md §63 の提案 1: 段の誤差 = LOD0 からの位置の標本誤差(E)の分位。c01 の配置の代理。リポジトリのルートで動かす。
#   bash Engine/Tools/MeshletBench/runs/a63_quantile.sh
set -e
UV=Engine/Thirdparty/uv/uv.exe
T=Engine/Tools/MeshletBench
C=Samples/Sandbox/Saved/MeshletBench/c01/a60_base/Cooked
$UV run --script $T/proxy.py --name a63_q --assets $T/samples/c01top120.txt --cooked $C \
  base:C0.5 E:C0.5+E EQ95:C0.5+E+Q0.95 EQ9:C0.5+E+Q0.9 EQ75:C0.5+E+Q0.75 EQ5:C0.5+E+Q0.5
