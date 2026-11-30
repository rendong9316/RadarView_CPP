#!/usr/bin/env bash
# 用法：bash scripts/check_tracktest.sh <RadarView> <档案 ADS-B CSV> <雷达 MAT>
set -eu
if [ "$#" -ne 3 ]; then
    echo "需要 RadarView 可执行文件、档案 ADS-B CSV 和雷达 MAT" >&2
    exit 1
fi
exe=$1
csv=$2
mat=$3
log="$(dirname "$exe")/tracktest.log"
temp_dir=$(mktemp -d)
renamed="$temp_dir/renamed-$(basename "$csv")"
trap 'rm -f "$renamed"; rmdir "$temp_dir"' EXIT
cp "$csv" "$renamed"

# 改名只改变档案匹配结果，地图与管理面板的回归必须执行到结尾。
rm -f "$log"
rc=0
"$exe" --tracktest "$renamed" "$mat" || rc=$?
echo "rename exit=$rc"
tail -n 1 "$log"
[ "$rc" -eq 2 ] && tail -n 1 "$log" | grep -q '^RESULT SKIP (0 failures,' || exit 1
grep -F '样本未匹配，只完成通用回归' "$log"
for marker in '已上传线段' '可见端点' '回放范围' '时间筛选后显示' '管理面板 共' \
              '删除后内存' '撤销后恢复' '重置所有筛选查询管理分页 1 次' \
              '重置所有筛选调用 applyDisplay 1 次' '重置后管理面板清除高亮与查询' \
              '重置所有筛选：' '新功能测试后 OpenGL 错误数 0'; do
    grep -F "PASS $marker" "$log"
done
cp "$log" "$(dirname "$exe")/tracktest-renamed.log"

# 验收使用匹配的档案，进程成功且本次日志以 RESULT OK 结束才通过。
rm -f "$log"
"$exe" --tracktest "$csv" "$mat"
tail -n 1 "$log" | grep '^RESULT OK (0 failures,'
