#!/usr/bin/env bash
# Copyright (c) 2026 QuanuX
# SPDX-License-Identifier: AGPL-3.0-only
set -euo pipefail
umask 077
bin=$(cd "${1:?query binary directory}" && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cd "$work"
mkdir -p store/plugins
printf 'example\t%040d\n' 1 > store/plugins/catalog.tsv
digest(){ shasum -a 256 "$1" | cut -c1-64; }
printf 'protocol=hivedb.query/1\nreference=review\nplugins=%s\n' "$(digest store/plugins/catalog.tsv)" > manifest
pin=$(digest manifest)
read_plugins(){
  "$@" plugins --store-fd 3 --manifest-sha256 "$pin" < manifest 3<store
}
read_plugins "$bin/hive-query" > standalone
read_plugins "$bin/hive" query > integrated
cmp standalone integrated
grep -Fq '"name":"example"' standalone
printf 'extra\t%040d\n' 2 >>store/plugins/catalog.tsv
if read_plugins "$bin/hive-query" > rejected; then exit 1; fi
test ! -s rejected
