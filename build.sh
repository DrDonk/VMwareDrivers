#!/usr/bin/env bash
#
# Out-of-tree EDK II build for VmwareNvramPkg.
#
# Fetches a pinned upstream EDK II into .edk2/ (or uses $EDK2_DIR), builds
# BaseTools once, then builds this package with PACKAGES_PATH=<repo>:<edk2>.
# Nothing in EDK II or OpenCorePkg is modified.
#
#   ./build.sh                       X64+IA32, DEBUG+RELEASE, run host tests
#   ./build.sh -a X64 -b RELEASE     subset
#   ./build.sh -t CLANGDWARF         pick toolchain
#   ./build.sh --no-test             skip host tests
#   ./build.sh --clean               remove Build/ and dist/ first
#
# Environment:
#   EDK2_DIR   existing EDK II checkout to use (default: <repo>/.edk2)
#   EDK2_TAG   tag/branch to fetch when cloning (default below)
#   CLANG_BIN  LLVM bin dir with trailing slash for CLANG* toolchains
#
# Copyright (C) 2026-2027, David Parsons. All rights reserved.
# SPDX-License-Identifier: BSD-3-Clause
#

set -euo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PKG=VmwareNvramPkg
DRIVERS="VmwareNvram VmwareTimeout VmwareMouse"
PRODUCT=VmwareDrivers

EDK2_TAG="${EDK2_TAG:-edk2-stable202511}"
EDK2_DIR="${EDK2_DIR:-$REPO/.edk2}"

ARCHS="X64,IA32"
TARGETS="DEBUG,RELEASE"
TOOLCHAIN=""
RUN_TESTS=1
CLEAN=0

usage() { sed -n '3,22p' "$0" | sed 's/^# \{0,1\}//'; exit "${1:-0}"; }
die()   { echo "error: $*" >&2; exit 1; }

while [ $# -gt 0 ]; do
  case "$1" in
    -a|--arch)      ARCHS="$2"; shift 2 ;;
    -b|--target)    TARGETS="$2"; shift 2 ;;
    -t|--toolchain) TOOLCHAIN="$2"; shift 2 ;;
    --no-test)      RUN_TESTS=0; shift ;;
    --clean)        CLEAN=1; shift ;;
    -h|--help)      usage 0 ;;
    *)              echo "unknown option: $1" >&2; usage 1 ;;
  esac
done

case "$(uname -s)" in
  Linux)  HOST=linux ;;
  Darwin) HOST=macos ;;
  *)      die "unsupported host $(uname -s); use Linux, macOS or WSL" ;;
esac

if [ -z "$TOOLCHAIN" ]; then
  if [ "$HOST" = linux ]; then TOOLCHAIN=GCC; else TOOLCHAIN=CLANGDWARF; fi
fi

# --- prerequisites -----------------------------------------------------------

for tool in git make python3 nasm; do
  command -v "$tool" >/dev/null 2>&1 || die "'$tool' not found (Debian/Ubuntu: apt install build-essential nasm uuid-dev python3; macOS: brew install nasm llvm lld)"
done

case "$TOOLCHAIN" in
  CLANG*)
    if [ -z "${CLANG_BIN:-}" ] && [ "$HOST" = macos ] && command -v brew >/dev/null 2>&1; then
      # Apple clang cannot emit ELF/PE for EDK II; use Homebrew LLVM + lld.
      LLVM_PREFIX="$(brew --prefix llvm 2>/dev/null || true)"
      LLD_PREFIX="$(brew --prefix lld 2>/dev/null || true)"
      [ -x "$LLVM_PREFIX/bin/clang" ] || die "Homebrew LLVM not found: brew install llvm lld nasm"
      export CLANG_BIN="$LLVM_PREFIX/bin/"
      [ -n "$LLD_PREFIX" ] && [ -d "$LLD_PREFIX/bin" ] && export PATH="$LLD_PREFIX/bin:$PATH"
    fi
    export CLANG_BIN="${CLANG_BIN:-}"
    ;;
esac

# --- EDK II ------------------------------------------------------------------

if [ ! -f "$EDK2_DIR/edksetup.sh" ]; then
  echo "==> Fetching EDK II $EDK2_TAG into $EDK2_DIR"
  git clone --depth 1 --branch "$EDK2_TAG" https://github.com/tianocore/edk2.git "$EDK2_DIR"
fi

# Only the submodules MdePkg and BaseTools reference. The rest (OpenSSL,
# mbedTLS, ...) is not needed and is several hundred MB.
SUBMODULES=(
  BaseTools/Source/C/BrotliCompress/brotli
  MdePkg/Library/MipiSysTLib/mipisyst
  MdePkg/Library/BaseFdtLib/libfdt
)
(
  cd "$EDK2_DIR"
  for sm in "${SUBMODULES[@]}"; do
    if [ -z "$(ls -A "$sm" 2>/dev/null)" ]; then
      echo "==> Submodule $sm"
      git submodule update --init --depth 1 "$sm"
    fi
  done
)

if [ ! -x "$EDK2_DIR/BaseTools/Source/C/bin/GenFw" ]; then
  echo "==> Building BaseTools"
  make -C "$EDK2_DIR/BaseTools" -j"$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)" >"$REPO/basetools.log" 2>&1 \
    || { tail -40 "$REPO/basetools.log"; die "BaseTools build failed (see basetools.log)"; }
fi

# --- build -------------------------------------------------------------------

if [ "$CLEAN" = 1 ]; then
  rm -rf "$REPO/Build" "$REPO/dist"
fi

export WORKSPACE="$REPO"
export PACKAGES_PATH="$REPO:$EDK2_DIR"
export CONF_PATH="$EDK2_DIR/Conf"
export EDK_TOOLS_PATH="$EDK2_DIR/BaseTools"
mkdir -p "$CONF_PATH"

# edksetup.sh must be sourced from the EDK II tree; it relies on unset vars.
set +u
pushd "$EDK2_DIR" >/dev/null
# shellcheck disable=SC1091
. ./edksetup.sh >/dev/null
popd >/dev/null
set -u

ARCH_ARGS=()
IFS=',' read -r -a ARCH_LIST <<<"$ARCHS"
for a in "${ARCH_LIST[@]}"; do ARCH_ARGS+=(-a "$a"); done

IFS=',' read -r -a TARGET_LIST <<<"$TARGETS"

VERSION="$(git -C "$REPO" describe --tags --always --dirty 2>/dev/null || echo dev)"
mkdir -p "$REPO/dist"

for target in "${TARGET_LIST[@]}"; do
  echo "==> Building $PKG $target ${ARCH_LIST[*]} ($TOOLCHAIN)"
  build -p "$PKG/$PKG.dsc" -b "$target" -t "$TOOLCHAIN" "${ARCH_ARGS[@]}" \
        -n "$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)" \
        >"$REPO/build-$target.log" 2>&1 \
    || { grep -E "error|Error" "$REPO/build-$target.log" | tail -30; die "build failed (see build-$target.log)"; }

  stage="$REPO/dist/$PRODUCT-$VERSION-$target"
  rm -rf "$stage"
  for a in "${ARCH_LIST[@]}"; do
    mkdir -p "$stage/$a"
    for d in $DRIVERS; do
      cp "$REPO/Build/$PKG/${target}_${TOOLCHAIN}/$a/$d.efi" "$stage/$a/"
    done
  done
  cp "$REPO/README.md" "$REPO/LICENSE" "$stage/"
  (cd "$REPO/dist" && rm -f "$(basename "$stage").zip" && zip -qr "$(basename "$stage").zip" "$(basename "$stage")")
  echo "    dist/$(basename "$stage").zip"
done

# --- host tests --------------------------------------------------------------

if [ "$RUN_TESTS" = 1 ]; then
  echo "==> Host tests"
  make -s -C "$REPO/Tests" EDK2_DIR="$EDK2_DIR" run
fi
