# MeshletCookQuality.md §59 の手順 3〜4: Masked を抜きで描く代理(cooked = c01 の基準の置き場)。広い 2 標本。リポジトリのルートで動かす。
#   bash Engine/Tools/MeshletBench/runs/a59_proxy_masks.sh
set -e
UV=Engine/Thirdparty/uv/uv.exe
T=Engine/Tools/MeshletBench
C=Samples/Sandbox/Saved/MeshletBench/c01/a58_base/Cooked
E=EN0.25
for n in 1 2; do
  $UV run --script $T/proxy.py --name a59_b$n --assets $T/samples/broad$n.txt --cooked $C --masks on \
    base:C0.5 "full:C0.5+G16+GC+GG+H+HWD+$E" "Honly:C0.5+H+HWD+$E" \
    "HG16:C0.5+G16+H+HWD+$E" "HGC:C0.5+GC+H+HWD+$E" "HGG:C0.5+GG+H+HWD+$E"
done
