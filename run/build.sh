#!/usr/bin/env bash
set -euo pipefail

usage() {
  cat <<'EOF'
用法: run/build.sh [选项] <CMake目标> [更多目标...]
      run/build.sh --list

在仓库根目录配置 CMake，然后只编译指定的实例或测试项；不会运行程序。

选项:
  -B, --build-dir DIR  构建目录，默认 build；相对路径从仓库根目录计算
  -j, --jobs N         并行编译数，默认 2
      --list           列出当前环境可用的 CMake 目标
  -h, --help           显示帮助

示例:
  run/build.sh wlr
  run/build.sh wlr_web_test detector_video_test
  run/build.sh -j 4 -B build-arm64 wlr
EOF
}

project_root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd -P)
build_dir="$project_root/build"
jobs=2
list_targets=false
targets=()

while (($#)); do
  case "$1" in
    -h|--help)
      usage
      exit 0
      ;;
    -B|--build-dir)
      if (($# < 2)) || [[ -z "$2" ]]; then
        printf '缺少构建目录\n' >&2
        exit 2
      fi
      build_dir=$2
      shift 2
      ;;
    -j|--jobs)
      if (($# < 2)) || [[ ! "$2" =~ ^[1-9][0-9]*$ ]]; then
        printf '并行编译数必须是正整数\n' >&2
        exit 2
      fi
      jobs=$2
      shift 2
      ;;
    --list)
      list_targets=true
      shift
      ;;
    --)
      shift
      targets+=("$@")
      break
      ;;
    -*)
      printf '未知选项: %s\n' "$1" >&2
      usage >&2
      exit 2
      ;;
    *)
      targets+=("$1")
      shift
      ;;
  esac
done

if [[ "$list_targets" == true && ${#targets[@]} -gt 0 ]]; then
  printf '%s\n' '--list 不能与构建目标同时使用' >&2
  exit 2
fi
if [[ "$list_targets" == false && ${#targets[@]} -eq 0 ]]; then
  usage >&2
  exit 2
fi
if ! command -v cmake >/dev/null 2>&1; then
  printf '%s\n' '未找到 cmake，请先安装 CMake 和项目依赖' >&2
  exit 127
fi

if [[ "$build_dir" != /* ]]; then
  build_dir="$project_root/$build_dir"
fi

printf '配置工程: %s\n构建目录: %s\n' "$project_root" "$build_dir"
cmake -S "$project_root" -B "$build_dir"

if [[ "$list_targets" == true ]]; then
  cmake --build "$build_dir" --target help
else
  printf '编译目标: %s\n' "${targets[*]}"
  cmake --build "$build_dir" --target "${targets[@]}" -j "$jobs"
fi
