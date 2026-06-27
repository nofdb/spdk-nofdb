# NoFDB Fork Extensions {#nofdb_extensions}

This document records the NoFDB-specific extensions carried by this SPDK fork.
The base tree is SPDK 24.05 as imported by NoFDB. The changes listed here are
not part of upstream SPDK and must stay traceable because they affect the
revision experiment workflow.

## Ownership and Tracking

These extensions were added for the NoFDB paper revision task.

| Area | Commit | Author/committer recorded by Git | Purpose |
| --- | --- | --- | --- |
| RDMA HCA allowlist | `7729212` | `101851011281 <10185101281@stu.ecnu.edu.cn>` | Add allowlist helpers and route SPDK RDMA discovery through them. |
| RDMA HCA allowlist refinement | `bf41bae` | `101851011281 <10185101281@stu.ecnu.edu.cn>` | Use RDMA CM contexts for allowlist filtering so skipped HCAs are not reopened by a separate verbs path. |
| Replicated bdev shim | `6154540` | `101851011281 <10185101281@stu.ecnu.edu.cn>` | Build the NoFDB revision replicated-bdev baseline into SPDK's bdev/fio path. |
| BlobFS RocksDB Env shutdown | `360b05f` | `101851011281 <10185101281@stu.ecnu.edu.cn>` | Avoid double-closing BlobFS files during RocksDB Env teardown in revision BlobFS/YCSB baselines. |
| BlobFS sync monitor | `pending` | `101851011281 <10185101281@stu.ecnu.edu.cn>` | Expose summary-only BlobFS WAL sync internal counters for NoFDB revision latency-breakdown diagnostics. |
| BlobFS bounded write-cache flush | `pending` | `101851011281 <10185101281@stu.ecnu.edu.cn>` | Bound BlobFS write-cache residency for cache-limited RocksDB baselines. |

The external experiment-management record for these changes lives in the NoFDB
main repository under `doc/revision/`. This file is the internal SPDK-fork
record and should be updated whenever another NoFDB-specific SPDK change is
added.

## RDMA HCA Allowlist

### Problem

Some CloudLab revision nodes expose both an internal data-plane HCA and a
public/control-plane HCA to userspace RDMA. Stock SPDK enumerates all RDMA
devices. In this environment, opening the public/control-plane HCA can trigger
unrelated HCA health-recovery or IOMMU fault events during NVMe-oF/RDMA tests.

The allowlist keeps SPDK's RDMA target/client path scoped to the intended
internal HCA while preserving stock behavior by default.

### User-visible Interface

The allowlist is disabled unless at least one of the following environment
variables is set to a non-empty value:

```bash
SPDK_RDMA_ALLOWED_BDFS=0000:c3:00.0
SPDK_RDMA_ALLOWED_DEVICES=mlx5_0
```

Both variables accept comma-separated values. `SPDK_RDMA_ALLOWED_BDFS` is the
preferred form for the NoFDB revision environment because PCI BDFs are stable
across the current CloudLab nodes.

If neither variable is set, SPDK behaves like the imported 24.05 tree and
enumerates all RDMA devices.

### Required Workflow Change

Any NoFDB revision command that starts an SPDK process using RDMA should export
the allowlist before the process is created. This includes `nvmf_tgt`, SPDK fio
plugin runs, and bdevperf-like tools.

Example target-side usage:

```bash
sudo env SPDK_RDMA_ALLOWED_BDFS=0000:c3:00.0 \
  ./build/bin/nvmf_tgt -m 0x6
```

Example fio-plugin usage:

```bash
sudo env SPDK_RDMA_ALLOWED_BDFS=0000:c3:00.0 \
  LD_PRELOAD=./build/fio/spdk_bdev \
  /path/to/fio job.fio
```

This environment variable is process-local. It does not replace normal SPDK
configuration, hugepage setup, VFIO/UIO binding, NVMe-oF RPC setup, or fio job
configuration.

### Code Scope

| File | Role |
| --- | --- |
| `include/spdk_internal/rdma.h` | Declares the allowlist-aware RDMA helper functions. |
| `lib/rdma/common.c` | Parses allowlist values, resolves RDMA device names to PCI BDFs, and wraps RDMA device enumeration/freeing. |
| `lib/rdma/spdk_rdma.map` | Exports the helper symbols within this fork. |
| `lib/nvmf/rdma.c` | Uses the allowlist-aware wrapper in NVMe-oF/RDMA target device discovery and rescan. |
| `lib/nvme/nvme_rdma.c` | Uses the allowlist-aware wrapper in NVMe/RDMA initiator controller construction. |

### Expected Behavior

When the allowlist is enabled, only matching RDMA devices should be used for
SPDK RDMA transport device creation, protection-domain creation, poll-fd
generation, and RDMA memory-map paths. RDMA CM discovery may still happen via
the normal stack, but skipped HCAs should not become SPDK-managed RDMA devices.

## Replicated Bdev Shim

### Purpose

The replicated bdev shim exists only to support the NoFDB revision baseline:
a generic three-replica block device built from ordinary SPDK bdev children.
It is not the NoFDB storage engine and must not import NoFDB's LSM-aware logic.

The implementation source of the replicated-bdev baseline lives in the NoFDB
main repository:

```text
src/storage/replicated_bdev/
```

This SPDK fork only contains the build/RPC shim needed to make that code
available to SPDK applications, especially the SPDK fio plugin.

### Repository Layout Requirement

The shim assumes this SPDK fork remains under the NoFDB repository layout:

```text
NoFDB/
  deps/spdk-nofdb/
  src/storage/replicated_bdev/
```

Do not copy the replicated-bdev implementation into this SPDK tree. The single
source of truth is the NoFDB main repository path above.

### Code Scope

| File or directory | Role |
| --- | --- |
| `module/bdev/replicated/` | SPDK module shim and RPC implementation. |
| `module/bdev/Makefile` | Adds `replicated` to the bdev module build. |
| `mk/spdk.modules.mk` | Adds `bdev_replicated` to SPDK block-device module lists. |
| `mk/spdk.lib_deps.mk` | Records the module dependency set. |

### RPC Interface

The shim registers two runtime RPC methods:

```text
bdev_replicated_create
bdev_replicated_delete
```

Minimal create example:

```json
{
  "method": "bdev_replicated_create",
  "params": {
    "name": "ReplicatedBdev0",
    "base_bdevs": ["Nvme0n1", "Nvme1n1", "Nvme2n1"],
    "preferred_read_replica": "Nvme0n1",
    "enable_metrics": true,
    "collect_latency": true
  }
}
```

Delete example:

```json
{
  "method": "bdev_replicated_delete",
  "params": {
    "name": "ReplicatedBdev0"
  }
}
```

The NoFDB revision tests create each child bdev through NVMe-oF/RDMA first and
then create the replicated bdev on top of those child bdevs.

## BlobFS RocksDB Env Shutdown

### Problem

The imported SPDK 24.05 `lib/rocksdb/env_spdk.cc` destructor included a test
workaround that iterated every BlobFS file and called `spdk_file_close()` during
Env teardown. The NoFDB revision BlobFS/YCSB baseline closes RocksDB before the
Env is destroyed, so RocksDB has already released its open files. On larger
load-only runs this extra destructor pass can close already released BlobFS
file objects and abort the process with a `double free or corruption` error.

### Behavior Change

This fork removes the destructor-side file-closing workaround from the
RocksDB BlobFS Env. File lifetime is left to RocksDB's normal close path.
Before starting SPDK app shutdown, the Env destructor also releases the current
thread's BlobFS thread context explicitly. This keeps the main-thread BlobFS
channel lifetime ahead of `spdk_fs_unload()` instead of leaving it to
thread-local destruction after the filesystem teardown path has started.

There is no user-visible configuration change. The fix preserves stock usage
for applications that close RocksDB before destroying the Env, which is the
required pattern for NoFDB revision baselines.

### Code Scope

| File | Role |
| --- | --- |
| `lib/rocksdb/env_spdk.cc` | Removes unconditional BlobFS file iteration/close from `SpdkEnv::~SpdkEnv()` and releases the current thread BlobFS context before SPDK app shutdown. |

## BlobFS Sync Monitor

### Problem

The NoFDB revision motivation experiment needs to explain the latency inside a
RocksDB WAL sync when RocksDB runs on BlobFS over the replicated bdev baseline.
The existing experiment monitor can see RocksDB Env-level `Sync()` latency and
replicated-bdev aggregate I/O, but that is not enough to separate BlobFS data
flush from BlobFS metadata sync. Using full SPDK traces would create large raw
artifacts and is too expensive for repeated revision diagnostics.

### Behavior Change

This fork adds summary-only BlobFS sync counters. The counters are passive and
do not change BlobFS I/O behavior. They are reset and exported by the NoFDB
revision BlobFS/YCSB harness through the main repository's
`src/storage/blobfs_rocksdb` monitor wrapper.

The exported classes are:

| Class | Meaning |
| --- | --- |
| `sync_total` | Wall-clock time from `_file_sync()` entry to the user callback. |
| `sync_fast_path` | `_file_sync()` calls that found the file already synced. |
| `data_flush` | Time spent in BlobFS cache-buffer flushes submitted through `spdk_blob_io_write()`. |
| `metadata_sync` | Time spent syncing BlobFS/blobstore metadata after updating the file-length xattr. |
| `flush_barrier` | Reserved for explicit lower-level flush/barrier accounting; currently remains zero unless such a path is added. |

### User-visible Interface

The new C API is:

```c
void spdk_blobfs_sync_monitor_reset(void);
uint64_t spdk_blobfs_sync_monitor_get_ticks_hz(void);
size_t spdk_blobfs_sync_monitor_get_stat_count(void);
void spdk_blobfs_sync_monitor_get_stats(
    struct spdk_blobfs_sync_monitor_stat *stats, size_t count);
```

The API is intended for NoFDB revision baselines. Normal SPDK users do not need
to call it. The imported SPDK behavior is preserved unless the caller chooses
to read these counters.

### Code Scope

| File | Role |
| --- | --- |
| `include/spdk/blobfs.h` | Declares the monitor stats and reset/snapshot API. |
| `lib/blobfs/blobfs.c` | Records summary counters in `_file_sync()`, `__file_flush_done()`, and `__file_cache_finish_sync()`. |
| `lib/blobfs/spdk_blobfs.map` | Exports the monitor API from the BlobFS library. |

## BlobFS Bounded Write-Cache Flush

### Problem

NoFDB revision baselines intentionally limit RocksDB block cache and BlobFS
cache so that read-heavy workloads do not get an unbounded memory-cache
advantage over NoFDB. However, SPDK BlobFS uses the same cache pool for file
write buffering. The imported RocksDB Env implementation returned success from
`WritableFile::Flush()` without flushing BlobFS data. Under the 10M-record
YCSB load with a 512 MiB BlobFS cache, RocksDB SST/WAL writes can therefore
hold too many BlobFS cache buffers and fail with `Cannot allocate memory`.

### Behavior Change

This fork maps RocksDB `WritableFile::Flush()` to BlobFS `spdk_file_sync()` so
RocksDB flush requests actually drain BlobFS write buffers. It also adds a
bounded append-sync guard: after a writable file has accumulated 64 MiB of
dirty data since the previous sync, `Append()` performs a BlobFS sync before
returning.

In addition, BlobFS now performs a local clean-buffer reclaim when
`cache_insert_buffer()` cannot immediately allocate a new cache buffer. This is
needed because the upstream background cache-pool poller may reclaim clean
buffers too slowly for the NoFDB revision 10M-record write load under a 512 MiB
BlobFS cache. The cache-buffer allocation wait is also extended from the
upstream-style short retry window to a bounded wait that gives in-flight BlobFS
flushes time to return buffers to the pool before reporting `ENOMEM`. The wait
drops `file->lock` between retry attempts; otherwise the allocating thread can
block BlobFS flush completions from marking dirty buffers clean, turning cache
pressure into a self-inflicted `ENOMEM`.

The append-sync guard can be adjusted with:

```bash
NOFDB_SPDK_BLOBFS_APPEND_SYNC_INTERVAL_MB=64
```

Set it to `0` to disable the guard. The NoFDB revision harness uses the default
64 MiB setting.

The allocation retry window can be adjusted with:

```bash
NOFDB_SPDK_BLOBFS_CACHE_ALLOC_RETRY_MS=30000
```

The default is 30 seconds. This does not increase the BlobFS cache size; it only
prevents a transient cache-buffer shortage from being treated as a hard write
failure while dirty buffers are still being flushed or reclaimed.

### Code Scope

| File | Role |
| --- | --- |
| `lib/rocksdb/env_spdk.cc` | Implements real `Flush()` behavior and the bounded append-sync guard for BlobFS-backed RocksDB files. |
| `lib/blobfs/blobfs.c` | Reclaims already-flushed clean buffers from the current file and waits for in-flight flush/reclaim progress before returning `ENOMEM` from cache-buffer allocation. |

## Local Artifact Policy

Generated local files must not be committed to this fork unless a separate
tracking document explains why they are source artifacts.

In particular, `CONFIG.sh` is a temporary file generated by SPDK's configure
flow from the tracked `CONFIG` file. Normal configure execution creates,
sources, and removes it. A leftover `CONFIG.sh` is a local artifact, not part of
the NoFDB fork extension set.

## Review Checklist for Future Fork Changes

Before adding another NoFDB-specific SPDK patch:

1. Record the motivation and default behavior.
2. Record the user-visible workflow change, if any.
3. List every touched SPDK file or directory.
4. Keep the change disabled or stock-compatible by default when possible.
5. Add or update a NoFDB revision management document in the main repository.
6. Update this internal fork document with the new commit and ownership record.
