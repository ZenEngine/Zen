# MeshletCookQuality.md §58 の手順 2: EN0.25 の全部入りから 1 つずつ外す(H は残す)。広い 2 標本。リポジトリのルートで動かす。
#   bash Engine/Tools/MeshletBench/runs/a58_ablation.sh
set -e
UV=Engine/Thirdparty/uv/uv.exe
T=Engine/Tools/MeshletBench
E=EN0.25
for n in 1 2; do
  $UV run --script $T/proxy.py --name a58_b$n --assets $T/samples/broad$n.txt \
    base:C0.5 "D:C0.5+$E" "full:C0.5+G16+GC+GG+H+HWD+$E" "noG16:C0.5+GC+GG+H+HWD+$E" "noGC:C0.5+G16+GG+H+HWD+$E" \
    "noGG:C0.5+G16+GC+H+HWD+$E" "noHWD:C0.5+G16+GC+GG+H+$E" "Honly:C0.5+H+HWD+$E"
done
