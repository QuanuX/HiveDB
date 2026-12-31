#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-only
# Compare both native entry points on a fresh tests/fixture.sh output.
set -eu
umask 077
export GLOG_minloglevel=2
query=$1
hive=$2
cd "$3"
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
pin=$(shasum -a 256 manifest | cut -c1-64)
call(){
    op=$1
    shift
    "$query" "$op" --store-fd 3 --manifest-sha256 "$pin" "$@" 3<store <manifest > "$work/out"
    "$hive" query "$op" --store-fd 3 --manifest-sha256 "$pin" "$@" 3<store <manifest > "$work/cli"
    cmp "$work/out" "$work/cli"
    jq -e --arg pin "$pin" --arg op "$op" '.protocol=="hivedb.query/1" and .reference=="example" and .manifestSha256==$pin and .operation==$op' "$work/out" >/dev/null
}
refuse(){
    op=$1
    shift
    if "$query" "$op" --store-fd 3 --manifest-sha256 "$pin" "$@" 3<"$dir" <manifest > "$work/out" 2>"$work/error"; then
        echo "unexpected success for $op" >&2
        exit 1
    fi
    test ! -s "$work/out"
}
dir=store
call capabilities
jq -e '.result.operations==["capabilities","record","vector-search","lake-scan","plugins"]' "$work/out" >/dev/null
call plugins
jq -r '.result.components[]|[.name,.revision]|@tsv' "$work/out" > "$work/catalog"
cmp "$work/catalog" store/plugins/catalog.tsv
receipt=$("$hive" receipt store/records 901 55)
seq=0
for quote in 100.005700 100.005700031 100.0057 +000.0004000 -0.0000; do
    seq=$((seq+1))
    call record "$seq" 1
    hex=$(printf '%s' "$quote" | od -An -tx1 | tr -d ' \n')
    jq -e --arg hex "$hex" --arg root "${receipt##*root=}" '.result | .state=="value" and .valueHex==$hex and .requestId=="55" and .receiptGeneration=="1" and .receiptRootBlake3==$root and .generation=="2" and .firstSeq=="1" and .lastSeq=="5"' "$work/out" >/dev/null
    test "$("$hive" record-read store/records "$seq" 1)" = "$quote"
done
call record 6 1
jq -e '.result|.valueHex=="" and .state=="empty" and .requestId=="56" and .receiptRootBlake3==.rootBlake3' "$work/out" >/dev/null
call record 6 2
jq -e '.result|has("valueHex") and .valueHex==null and .state=="null"' "$work/out" >/dev/null
call vector-search euclidean 14 5 2 1=101,2=102
jq -e '.result.hits==[{"first":"1","last":"2","distance":"0"},{"first":"4","last":"5","distance":"0"}]' "$work/out" >/dev/null
call lake-scan 1 5
jq -e '.result.kind=="ticks" and (.result.rows|length)==5 and .result.rows[0].dataHex=="3109313009313009313031"' "$work/out" >/dev/null
refuse record 0 1
refuse record 01 1
refuse record 1 0
refuse record 1 2
refuse record 7 1
refuse lake-scan 1 129
refuse lake-scan 1 6
refuse vector-search cosine 14 5 33 1=1,2=2
refuse vector-search euclidean 14 5 2 1=1,1=2
refuse vector-search euclidean 14 5 2 1=1.2,2=1
refuse plugins scope
refuse write
gold=$pin
pin=$(printf '%064d' 0)
refuse capabilities
pin=$gold
# Tamper only with a private copy. Damage in an unrelated batch must block a response.
dir=$work/copy
cp -R store "$dir"
chmod -R u+w "$dir"
printf x >> "$dir/plugins/catalog.tsv"
refuse plugins
for file in "$dir"/records/*.hvr; do
    mv "$file" "$file.bak"
    refuse record 1 1
    mv "$file.bak" "$file"
done
printf x >> "$dir/records/manifest.hive"
refuse record 1 1
mv "$dir/plugins" "$dir/moved"
ln -s moved "$dir/plugins"
refuse capabilities
echo "Both native entry points agree on 11 reads. Five price spellings and both receipt generations verified. Rejection and damage probes passed."
