# MeshletCookQuality.md §59 の手順 3(c): c01 の Masked のメッシュ 22 個だけで、抜きあり / 塗りつぶしの代理を比べる。リポジトリのルートで動かす。
#   bash Engine/Tools/MeshletBench/runs/a59_proxy_masked22.sh
set -e
UV=Engine/Thirdparty/uv/uv.exe
T=Engine/Tools/MeshletBench
C=Samples/Sandbox/Saved/MeshletBench/c01/a58_base/Cooked
E=EN0.25
for m in on off; do
  $UV run --script $T/proxy.py --name a59_m22_$m --assets $T/samples/c01masked22.txt --cooked $C --masks $m \
    base:C0.5 "full:C0.5+G16+GC+GG+H+HWD+$E" "Honly:C0.5+H+HWD+$E" \
    "HG16:C0.5+G16+H+HWD+$E" "HGC:C0.5+GC+H+HWD+$E" "HGG:C0.5+GG+H+HWD+$E"
done
