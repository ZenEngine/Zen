# MeshletCookQuality.md §63: §62 の提案 1〜3 を c01 の配置の代理(葉の資産を除いた 114 資産)で。リポジトリのルートで動かす。
#   提案 1 = 段の誤差を LOD0 からの位置の標本誤差(E)とその分位(Q)/ 提案 2 = 位置の標本距離(SS)・属性込みの誤差を k 倍で頭打ち(SC<k>)/
#   提案 3 = 輪郭にかからないクラスタの誤差の割り引き(--silhouette。代理の中だけの試作)
#   bash Engine/Tools/MeshletBench/runs/a63_proposals.sh
set -e
UV=Engine/Thirdparty/uv/uv.exe
T=Engine/Tools/MeshletBench
C=Samples/Sandbox/Saved/MeshletBench/c01/a60_base/Cooked
$UV run --script $T/proxy.py --name a63_p --assets $T/samples/c01top120_noleaf.txt --cooked $C \
  --silhouette SIL5=0.5 --silhouette SIL25=0.25 \
  base:C0.5 SIL5:C0.5 SIL25:C0.5 SS:C0.5+SS SC1:C0.5+SC1 SC2:C0.5+SC2 E:C0.5+E EQ95:C0.5+E+Q0.95 EQ9:C0.5+E+Q0.9 EQ75:C0.5+E+Q0.75
