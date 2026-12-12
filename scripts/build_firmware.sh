#!/usr/bin/env bash
set -euo pipefail

target="${1:-ble}"
# 保留旧发布命令的输出目录，便于已有打包流程继续运行。
case "$target" in
  off) target=ble; output_name=wifi-off ;;
  on) target=nas; output_name=wifi-on ;;
  read4k) target=nas; output_name=wifi-read4k ;;
  ble|nas|remote) output_name="$target" ;;
  remote-scaffold)
    echo "remote-scaffold 已废弃；请使用 remote 构建目标。" >&2
    exit 2 ;;
  *)
    echo "用法：$0 [ble|nas|remote]（兼容 off/on/read4k）" >&2
    exit 2 ;;
esac

repo_dir="$(cd "$(dirname "$0")/.." && pwd)"
temp_root="$(mktemp -d "${TMPDIR:-/tmp}/mimivent-build.XXXXXX")"
sketch_dir="$temp_root/MimiVent"
build_dir="$repo_dir/build/firmware-$output_name"
mkdir -p "$sketch_dir" "$repo_dir/build"
trap 'rm -rf "$temp_root"' EXIT

rsync -a \
  --exclude='.git' \
  --exclude='.codegraph' \
  --exclude='.DS_Store' \
  --exclude='build' \
  --exclude='backups' \
  "$repo_dir/" "$sketch_dir/"

# 三目标沿用正式版 C3/分区/SDK。USB CDC 提供诊断日志，不改变 BLE 通信。
fqbn="esp32:esp32:esp32c3:PartitionScheme=huge_app,CDCOnBoot=cdc"
flags=""
case "$target" in
  ble) flags+=" -DMIMIVENT_TRANSPORT_TARGET=0" ;;
  nas) flags+=" -DMIMIVENT_TRANSPORT_TARGET=1 -DMIMIVENT_OTA_DYNAMIC_WORKSPACE=1" ;;
  remote) flags+=" -DMIMIVENT_TRANSPORT_TARGET=2 -DMIMIVENT_WIFI_READ_CONTROL=1 -DMIMIVENT_OTA_DYNAMIC_WORKSPACE=1" ;;
esac
compile_args=(
  --fqbn "$fqbn"
  --build-property upload.maximum_size=1769472
  --build-path "$build_dir"
  --build-property "compiler.cpp.extra_flags=$flags"
)

if [[ "$target" == remote ]]; then
  # 在独立目录重编译 TLS；不修改 Arduino 全局 SDK。
  properties="$(arduino-cli compile "${compile_args[@]}" --show-properties=expanded "$sketch_dir")"
  sdk="$(sed -n 's/^compiler.sdk.path=//p' <<< "$properties")"
  compiler="$(sed -n 's/^compiler.path=//p' <<< "$properties")"
  archive="$repo_dir/build/remote-mbedtls-9d669ead.tar.gz"
  if [[ ! -f "$archive" ]]; then
    curl --fail --location --retry 2 \
      'https://codeload.github.com/espressif/mbedtls/tar.gz/9d669eadb1955d348986b9280156710aaaadf79f' \
      --output "$temp_root/mbedtls.tar.gz"
    mv "$temp_root/mbedtls.tar.gz" "$archive"
  fi
  python3 "$repo_dir/scripts/prepare_remote_sdk.py" "$sdk" "$compiler" \
    "$temp_root/remote-sdk" "$archive"
  compile_args+=(--build-property "compiler.sdk.path=$temp_root/remote-sdk")
fi

arduino-cli compile "${compile_args[@]}" "$sketch_dir"
if [[ "$target" == remote ]]; then
  for member in 'libmbedtls_2.a(ssl_tls.c.obj)' 'libmbedtls_2.a(ssl_msg.c.obj)' \
      'libmbedx509.a(x509_crt.c.obj)' 'libmbedcrypto.a(platform_util.c.obj)'; do
    if ! grep -Fq "$temp_root/remote-sdk/lib/$member" \
        "$build_dir/MimiVent.ino.map"; then
      echo "Remote 镜像未链接重新编译的 TLS 对象：$member" >&2
      exit 1
    fi
  done
fi
image="$build_dir/MimiVent.ino.bin"
if [[ ! -f "$image" ]]; then
  echo "没有找到固件镜像：$image" >&2
  exit 1
fi
echo "target=$target image_bytes=$(wc -c < "$image" | tr -d ' ')"
shasum -a 256 "$image"

# 构建后核对实际镜像和分区，不以宏存在代替产物验证。
python3 "$repo_dir/scripts/inspect_firmware_build.py" \
  "$image" --target "$target" --partition "$build_dir/MimiVent.ino.partitions.bin" \
  --output "$build_dir/build-manifest.json"
