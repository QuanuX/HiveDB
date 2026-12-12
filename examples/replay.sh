#!/bin/sh
# Copyright (c) 2026 QuanuX
# SPDX-License-Identifier: AGPL-3.0-only
# Replay five synthetic ticks, including a late arrival and an exchange-time tie.
set -eu
umask 077
hive=${1:-hive}
work=$(mktemp -d)
db="$work/ticks.hive"
printf 'Synthetic capture: %s\n' "$db"
printf '1,1000,100,12\n2,1000,90,24\n3,999,100,24\n' > "$work/first.csv"
printf '4,1005,80,-5\n5,1007,130,12\n' > "$work/second.csv"
"$hive" create "$db" 7 1 42
first=$("$hive" append "$db" 42 empty 9 "$work/first.csv")
printf '%s\n' "$first"
"$hive" append "$db" 42 "${first##*root=}" 10 "$work/second.csv"
"$hive" verify "$db"

# Repeating the first request must recover its original receipt without writing again.
test "$first" = "$("$hive" append "$db" 42 empty 9 "$work/first.csv")"
"$hive" receipt "$db" 42 9

# Arrival 4 carries exchange time 80. It cannot affect a decision at arrival 3.
test -z "$("$hive" as-of "$db" 85 3)"
test "$("$hive" as-of "$db" 85 4)" = '4,1005,80,-5'
printf 'Exchange-time view through arrival 3\n'
"$hive" scan "$db" --exchange-order --as-of 3
