# MeshletCookQuality.md §58 の手順 4: c01 の cook(基準・全部入り EN0.25・Hoppe だけ EN0.25)。リポジトリのルートで動かす。
#   bash Engine/Tools/MeshletBench/runs/a58_c01_cook.sh
set -e
UV=Engine/Thirdparty/uv/uv.exe
T=Engine/Tools/MeshletBench
C=Samples/Sandbox/Saved/MeshletBench/c01
$UV run --script $T/c01_cook.py --name a58_base --variant C0.5
$UV run --script $T/c01_cook.py --name a58_full --variant C0.5+G16+GC+GG+H+HWD+EN0.25 --source $C/a58_base
$UV run --script $T/c01_cook.py --name a58_honly --variant C0.5+H+HWD+EN0.25 --source $C/a58_base
