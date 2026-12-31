# QuanuX HiveDB 0.2.0 RC4

The active beta combines the 0.1.0 native core and 22 independently versioned components. The [distribution catalog](rolling.json) identifies each archive. The [component lock](components.lock) binds each source commit and its manifest. Follow the exact revision links to review what shipped, or open a repository for subsequent rolling changes.

## Install and inspect

    conda create -n hivedb --override-channels -c QuanuX/label/beta hivedb=0.2.0rc4
    conda activate hivedb
    hive-plugins list
    hive-plugins plan --suite research
    hive-plugins verify --suite all
    hive-plugins install --plugin vectors

The selector is installed by the Linux and macOS distributions alongside the packaged sources. The Windows package is for read-only inspection. The selector here is a reference copy. Run the packaged selector from its installed prefix. For a verified download compare the archive with [the Conda SHA-256 manifest](conda.sha256).

## Inspect the release

| Repository | Selector | Frozen revision |
| --- | --- | --- |
| [hivedb-plugin-api](https://github.com/QuanuX/hivedb-plugin-api) | `plugin_api` | [0.2.0-rc.1 · 9dad7e9b](https://github.com/QuanuX/hivedb-plugin-api/tree/9dad7e9b2bcc7cd56a4960eb8cda3c7af08939a3) |
| [hivedb-indexed](https://github.com/QuanuX/hivedb-indexed) | `indexed` | [0.2.0-rc.1 · 25cb3053](https://github.com/QuanuX/hivedb-indexed/tree/25cb30531a66a6cc154ce2b0457e09165e3845c3) |
| [hivedb-ohlc](https://github.com/QuanuX/hivedb-ohlc) | `ohlc` | [0.2.0-rc.1 · eda7de90](https://github.com/QuanuX/hivedb-ohlc/tree/eda7de90a4414cdd07dc9bbbfb641af351a199b4) |
| [hivedb-geometry](https://github.com/QuanuX/hivedb-geometry) | `geometry` | [0.2.0-rc.1 · 4aede87e](https://github.com/QuanuX/hivedb-geometry/tree/4aede87e8b9a20bdda2b2033abda66ac648f45df) |
| [hivedb-ordered-ingress](https://github.com/QuanuX/hivedb-ordered-ingress) | `ordered_ingress` | [0.2.0-rc.1 · 7993076e](https://github.com/QuanuX/hivedb-ordered-ingress/tree/7993076ed8ac16d08167b9f054fc8ea53ef27a21) |
| [hivedb-parallel](https://github.com/QuanuX/hivedb-parallel) | `parallel` | [0.2.0-rc.1 · 00292b32](https://github.com/QuanuX/hivedb-parallel/tree/00292b3257174b09d79fbed9999f598e12fe06a5) |
| [hivedb-runtime](https://github.com/QuanuX/hivedb-runtime) | `runtime` | [0.2.0-rc.1 · e6b887f1](https://github.com/QuanuX/hivedb-runtime/tree/e6b887f1a6fd833035a0dcf871a1d7d7056668fe) |
| [hivedb-writer-runtime](https://github.com/QuanuX/hivedb-writer-runtime) | `writer_runtime` | [0.2.0-rc.1 · b3936d07](https://github.com/QuanuX/hivedb-writer-runtime/tree/b3936d073aae2154e6ca447c867d4387ee4244f0) |
| [hivedb-writer-control](https://github.com/QuanuX/hivedb-writer-control) | `writer_control` | [0.2.0-rc.1 · 393627e2](https://github.com/QuanuX/hivedb-writer-control/tree/393627e2373f89838495fa68b0b61072f8947acf) |
| [hivedb-c](https://github.com/QuanuX/hivedb-c) | `c` | [0.2.0-rc.1 · c6626d17](https://github.com/QuanuX/hivedb-c/tree/c6626d178dbc5eb2c90a7b48031d6407df22cf82) |
| [hivedb-arrow](https://github.com/QuanuX/hivedb-arrow) | `arrow` | [0.2.0-rc.1 · c2f8aa34](https://github.com/QuanuX/hivedb-arrow/tree/c2f8aa34514b5de573a172dff94d21d904295a44) |
| [hivedb-parquet](https://github.com/QuanuX/hivedb-parquet) | `parquet` | [0.2.0-rc.1 · 355e2c3c](https://github.com/QuanuX/hivedb-parquet/tree/355e2c3c492902d4baee5b727c601827fca1a5a8) |
| [hivedb-lake](https://github.com/QuanuX/hivedb-lake) | `lake` | [0.2.0-rc.1 · c643a7a7](https://github.com/QuanuX/hivedb-lake/tree/c643a7a7b00fae4d577a2223b00316c067d98b53) |
| [hivedb-lake-s3](https://github.com/QuanuX/hivedb-lake-s3) | `lake_s3` | [0.2.0-rc.1 · 9940fef4](https://github.com/QuanuX/hivedb-lake-s3/tree/9940fef44fbb8441f8e3e75e4026bd8e6c4a3500) |
| [hivedb-fence](https://github.com/QuanuX/hivedb-fence) | `fence` | [0.2.0-rc.1 · 52e31088](https://github.com/QuanuX/hivedb-fence/tree/52e31088ca5346b4ec52356dcc9f70d8712ad4fa) |
| [hivedb-flatfile](https://github.com/QuanuX/hivedb-flatfile) | `flatfile` | [0.2.0-rc.2 · 2ac99384](https://github.com/QuanuX/hivedb-flatfile/tree/2ac993842eb69eb3a12b097f17d635c0ada12388) |
| [hivedb-pipeline](https://github.com/QuanuX/hivedb-pipeline) | `pipeline` | [0.2.0-rc.2 · 97d6a1b6](https://github.com/QuanuX/hivedb-pipeline/tree/97d6a1b64666cf6c3e845fbe3481a94e955ef8fe) |
| [hivedb-duckdb](https://github.com/QuanuX/hivedb-duckdb) | `duckdb` | [0.2.0-rc.2 · 40de4061](https://github.com/QuanuX/hivedb-duckdb/tree/40de4061294efa977d66737cf5c2549f2273b436) |
| [hivedb-postgres](https://github.com/QuanuX/hivedb-postgres) | `postgres` | [0.2.0-rc.2 · c155d42a](https://github.com/QuanuX/hivedb-postgres/tree/c155d42a62703a1037bdfd9b9876933ab5198d50) |
| [hivedb-vectors](https://github.com/QuanuX/hivedb-vectors) | `vectors` | [0.2.0-rc.3 · e4a107b3](https://github.com/QuanuX/hivedb-vectors/tree/e4a107b3e820668919c221f694e0b8ea43fc2255) |
| [hivedb-recovery](https://github.com/QuanuX/hivedb-recovery) | `recovery` | [0.2.0-rc.4-preview.1 · a5765786](https://github.com/QuanuX/hivedb-recovery/tree/a5765786c7bf835ed91d2278a80c6b2ea45d191f) |
| [hivedb-quorum](https://github.com/QuanuX/hivedb-quorum) | `quorum` | [0.2.0-rc.4 · 94c05fc0](https://github.com/QuanuX/hivedb-quorum/tree/94c05fc0ec082cfa1ad53c7be9f85ba8f2f48068) |

Only the release maintainer can dispatch the repository review. The serialized review checks installed interfaces and publishes compiled CodeQL security and quality analysis. Check the run's commit before applying its findings to a particular release.
