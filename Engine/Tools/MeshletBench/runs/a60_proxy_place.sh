# MeshletCookQuality.md §60 の手順 3: c01 の配置(c01_placement.py の c01top120)で代理を回し、c01 の値がある変更と相関を取り直す。
# 4 組(c01 の実験と同じ基準の印): 法線の重み(§9.1)/ グラフ分割(§53)/ 簡約器と再最適化(§51.13)/ EN と Hoppe(§58〜§60)。リポジトリのルートで動かす。
#   bash Engine/Tools/MeshletBench/runs/a60_proxy_place.sh
set -e
UV=Engine/Thirdparty/uv/uv.exe
T=Engine/Tools/MeshletBench
S=$T/samples/c01top120.txt
C=Samples/Sandbox/Saved/MeshletBench/c01/a60_base/Cooked
$UV run --script $T/proxy.py --name a60_n --assets $S --cooked $C \
  base:N0.5+C0 N0:N0+C0 N0.1:N0.1+C0 N0.25:N0.25+C0 N0.75:N0.75+C0 N1:N1+C0
$UV run --script $T/proxy.py --name a60_g --assets $S --cooked $C \
  base:N0.5+C0 GC:GC+C0 GG:GG+C0 GCGG:GC+GG+C0
$UV run --script $T/proxy.py --name a60_h --assets $S --cooked $C \
  base:SD+C0.5 V3R:SD+C0.5+R1.03+F0+X3+L H:SD+C0.5+H HR:SD+C0.5+H+R1.03+F0+X3+L
$UV run --script $T/proxy.py --name a60_e --assets $S --cooked $C \
  base:C0.5 D:C0.5+EN0.25 E:C0.5+E full:C0.5+G16+GC+GG+H+HWD+EN0.25 Honly:C0.5+H+HWD+EN0.25
