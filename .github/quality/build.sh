#!/usr/bin/env bash
# Copyright (c) 2026 QuanuX
# SPDX-License-Identifier: AGPL-3.0-only
set -euo pipefail
umask 077
name=${GITHUB_REPOSITORY#QuanuX/}
test "$GITHUB_REPOSITORY" = "QuanuX/$name"
test "$(git rev-parse HEAD)" = "$GITHUB_SHA"
id=${name#hivedb-}
id=${id//-/_}
base="$RUNNER_TEMP/hivedb-quality"
sdk="$base/sdk"
modules="$base/dependencies"
prefix="$base/current"
build="$base/build"
dep=
case "$id" in
  HiveDB|plugin_api|c|flatfile|fence|quorum) ;;
  indexed|ohlc|geometry|ordered_ingress|parallel|runtime|arrow|vectors) dep=plugin_api ;;
  writer_runtime) dep=runtime ;;
  writer_control) dep=writer_runtime ;;
  parquet|pipeline) dep=arrow ;;
  lake) dep=parquet ;;
  lake_s3) dep=lake ;;
  duckdb|postgres) dep=pipeline ;;
  recovery) dep=fence ;;
  *) echo "Unknown HiveDB component" >&2; exit 2 ;;
esac
download(){
  curl -qfsSL --retry 3 --max-time 120 --proto '=https' --proto-redir '=https' "$1" -o "$base/$2"
  printf '%s  %s\n' "$3" "$base/$2" | sha256sum --check --strict -
}
prepare(){
  mkdir "$base"
  test "$(dpkg --print-architecture)" = amd64
  dpkg --compare-versions "$(cmake --version | awk 'NR==1 {print $3}')" ge 3.31
  sudo apt-get -o Acquire::Retries=3 update
  sudo apt-get install -y --no-install-recommends clang-18 ninja-build zstd unzip nlohmann-json3-dev libssl-dev libcurl4-openssl-dev libxml2-dev libjson-c-dev libpq-dev
  [[ "$id" != HiveDB ]] || return 0
  sha256sum --check --strict SHA256SUMS
  archive=hivedb-0.2.0rc4-h09ab9a3_0.conda
  download "https://conda.anaconda.org/QuanuX/label/beta/linux-64/$archive" "$archive" dedf0945f26e11c758bd5254217d8788edf5bdb0ec5768e2912f17013c7b8b2a
  mkdir "$sdk"
  unzip -p "$base/$archive" 'pkg-*.tar.zst' | zstd -dq | tar -xf - -C "$sdk"
  case "$id" in
    arrow|parquet|lake|lake_s3|pipeline|duckdb|postgres)
      v=26.0.1-1
      deb="apache-arrow-apt-source_${v}_all.deb"
      download "https://packages.apache.org/artifactory/arrow/ubuntu/pool/noble/main/a/apache-arrow-apt-source/$deb" "$deb" 72dc6adc218237e61b49cd73056ede68860fe525e1ed766a237d6a3e16933a80
      sudo apt-get install -y --no-install-recommends "$base/$deb"
      sudo apt-get -o Acquire::Retries=3 update
      sudo apt-get install -y --no-install-recommends "libarrow-dev=$v" "libparquet-dev=$v"
      ;;
  esac
  if [[ "$id" == duckdb ]]; then
    download https://github.com/duckdb/duckdb/releases/download/v1.4.3/libduckdb-linux-amd64.zip duck.zip 3c7bb8d586d39ccce56442c3f6bafa97f53d7b6bb5405dac827442fcb31494aa
    unzip -q "$base/duck.zip" -d "$base/duck"
  fi
  if [[ "$id" == quorum ]]; then
    d=etcd-v3.5.37-linux-amd64
    download "https://github.com/etcd-io/etcd/releases/download/v3.5.37/$d.tar.gz" etcd.tgz 0efac60d0d5546b1745a52856fd7d3317b1485a2b5f4abbed0f45a2d39cd8974
    tar -xzf "$base/etcd.tgz" -C "$base" "$d/etcd"
  fi
  if [[ -n "$dep" ]]; then
    "$sdk/bin/hive-plugins" install --plugin "$dep" --prefix "$modules"
  fi
}
compile(){
  local paths="$sdk;$base/duck" dir
  for dir in "$modules"/*/lib/cmake; do
    [[ ! -d "$dir" ]] || paths="${dir%/lib/cmake};$paths"
  done
  local options=(-DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_LIBDIR=lib -DCMAKE_FIND_USE_PACKAGE_REGISTRY=OFF)
  case "$id" in
    HiveDB|flatfile|vectors|fence|quorum|recovery) options+=(-DBUILD_TESTING=ON) ;;
  esac
  if [[ "$id" == flatfile ]]; then
    options+=("-DHIVE_CLI=$sdk/bin/hive")
    if grep -q 'HIVEDB_FLATFILE_RECORDS' CMakeLists.txt; then options+=(-DHIVEDB_FLATFILE_RECORDS=ON); fi
  fi
  cmake -S . -B "$build" "${options[@]}" "-DCMAKE_PREFIX_PATH=$paths" "-DCMAKE_INSTALL_PREFIX=$prefix"
  cmake --build "$build" --target install
  if [[ "$id" == HiveDB ]]; then
    cmake -S query -B "$base/query" "-DCMAKE_PREFIX_PATH=$prefix" -DCMAKE_BUILD_TYPE=Release -DHIVEDB_QUERY_CLI=ON
    cmake --build "$base/query"
    return 0
  fi
  cmake -S .github/quality -B "$base/consume" "-DCMAKE_PREFIX_PATH=$prefix;$paths" \
    -DCMAKE_FIND_USE_PACKAGE_REGISTRY=OFF -DCMAKE_BUILD_TYPE=Release
  cmake --build "$base/consume"
}
check(){
  case "$id" in
    HiveDB) ctest --test-dir "$build" --no-tests=error --output-on-failure -j1 -R '^(reader|fix|records|cli|restart|mirrored_writer|mirror_partition)$'
      bash query/tests/catalog.sh "$base/query" ;;
    flatfile|vectors|fence|quorum|recovery)
      export ETCD_BIN="$base/etcd-v3.5.37-linux-amd64/etcd"
      ctest --test-dir "$build" --no-tests=error --output-on-failure -j1 ;;
  esac
  if [[ "$id" != HiveDB ]]; then
    ctest --test-dir "$base/consume" --no-tests=error --output-on-failure -j1
    sha256sum --check --strict SHA256SUMS
  fi
}
case "$1" in prepare) prepare ;; compile) compile ;; check) check ;; *) exit 2 ;; esac
