# QuanuX HiveDB query companion

A replay should be able to answer two questions independently. What did the feed say, and which receipt covers that observation? For a wide record, request its sequence and field position. The reply contains the exact field bytes in hex, its state, the receipt range and the BLAKE3 roots. Positions start at one. Position zero retrieves a raw FIX payload. An empty field, a null field and an absent record produce distinct results.

## Linux rolling package

    conda create -n hivedb-tools --override-channels -c QuanuX/label/latest -c conda-forge hivedb-query=0.2.0rc4
    conda activate hivedb-tools

This add-on installs alongside the frozen SDK. Use `hive-query` or `hive-sdv query` for reads and `hive-flatfile` for exact decimal imports. The RC4 executable remains at `bin/hive`. The [flat file example](https://github.com/QuanuX/hivedb-flatfile#worked-example) shows how to preserve the quoted precision.

## Bind a read

Give the process a directory descriptor and a manifest whose digest you obtained independently. A caller controls the data directory and selects a subset of records, vectors, lake partitions and plugin metadata. A request cannot supply a filesystem path. Verify the returned reference, manifest digest, arguments, bounds and selected root before using a result.

    hive-query capabilities --store-fd 3 --manifest-sha256 "$PIN" <manifest 3<store
    hive-query record --store-fd 3 --manifest-sha256 "$PIN" 1 2 <manifest 3<store

See the [request and response contract](PROTOCOL.md) for the exact manifest order, vector metrics, row limits and error handling. The [fixture](tests/fixture.sh) creates a synthetic session for the [comparison test](tests/probe.sh) with both optional readers enabled.

## Build from this repository

Install the POSIX core SDK, OpenSSL 3 and nlohmann_json 3.10 or later first. Use CMake 3.31 or newer and a C++26 compiler.

    cmake -S query -B build-query -DCMAKE_PREFIX_PATH="$SDK" -DHIVEDB_QUERY_CLI=ON
    cmake --build build-query

The local CLI build uses `hive query`. To enable nearest-neighbour search or pinned lake reads, add `-DHIVEDB_QUERY_VECTORS=ON` or `-DHIVEDB_QUERY_LAKE=ON` with the matching plugin prefixes in CMAKE_PREFIX_PATH. Neither feature changes the storage writer.
