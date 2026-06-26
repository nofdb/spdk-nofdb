// SPDX-License-Identifier: BSD-3-Clause

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>

#include "replicated_bdev/spdk/replicated_bdev.h"

extern "C" {
#include "spdk/json.h"
#include "spdk/log.h"
#include "spdk/rpc.h"
#include "spdk/string.h"
#include "spdk/util.h"
}

namespace {

constexpr std::size_t kMaxReplicas = 16;

struct RpcReplicaNames {
  char* names[kMaxReplicas] = {};
  size_t count = 0;
};

struct RpcBdevReplicatedCreate {
  char* name = nullptr;
  RpcReplicaNames base_bdevs;
  char* preferred_read_replica = nullptr;
  bool enable_metrics = true;
  bool enable_attribution_monitor = true;
  bool collect_latency = true;
  bool enable_trace = false;
  std::uint32_t trace_sample_rate = 1;
  std::uint64_t trace_max_events = 0;
};

struct RpcBdevReplicatedDelete {
  char* name = nullptr;
};

struct RpcBdevReplicatedName {
  char* name = nullptr;
};

int DecodeReplicaNames(const struct spdk_json_val* val, void* out) {
  auto* replicas = static_cast<RpcReplicaNames*>(out);
  return spdk_json_decode_array(val, spdk_json_decode_string, replicas->names,
                                kMaxReplicas, &replicas->count,
                                sizeof(char*));
}

const struct spdk_json_object_decoder kCreateDecoders[] = {
    {"name", offsetof(RpcBdevReplicatedCreate, name), spdk_json_decode_string},
    {"base_bdevs", offsetof(RpcBdevReplicatedCreate, base_bdevs),
     DecodeReplicaNames},
    {"preferred_read_replica",
     offsetof(RpcBdevReplicatedCreate, preferred_read_replica),
     spdk_json_decode_string, true},
    {"enable_metrics", offsetof(RpcBdevReplicatedCreate, enable_metrics),
     spdk_json_decode_bool, true},
    {"enable_attribution_monitor",
     offsetof(RpcBdevReplicatedCreate, enable_attribution_monitor),
     spdk_json_decode_bool, true},
    {"collect_latency", offsetof(RpcBdevReplicatedCreate, collect_latency),
     spdk_json_decode_bool, true},
    {"enable_trace", offsetof(RpcBdevReplicatedCreate, enable_trace),
     spdk_json_decode_bool, true},
    {"trace_sample_rate", offsetof(RpcBdevReplicatedCreate, trace_sample_rate),
     spdk_json_decode_uint32, true},
    {"trace_max_events", offsetof(RpcBdevReplicatedCreate, trace_max_events),
     spdk_json_decode_uint64, true},
};

const struct spdk_json_object_decoder kDeleteDecoders[] = {
    {"name", offsetof(RpcBdevReplicatedDelete, name), spdk_json_decode_string},
};

const struct spdk_json_object_decoder kNameDecoders[] = {
    {"name", offsetof(RpcBdevReplicatedName, name), spdk_json_decode_string},
};

void FreeCreateRequest(RpcBdevReplicatedCreate* req) {
  if (req == nullptr) {
    return;
  }
  std::free(req->name);
  std::free(req->preferred_read_replica);
  for (size_t i = 0; i < req->base_bdevs.count; ++i) {
    std::free(req->base_bdevs.names[i]);
  }
}

void FreeDeleteRequest(RpcBdevReplicatedDelete* req) {
  if (req == nullptr) {
    return;
  }
  std::free(req->name);
}

void FreeNameRequest(RpcBdevReplicatedName* req) {
  if (req == nullptr) {
    return;
  }
  std::free(req->name);
}

struct RpcCompletion {
  struct spdk_jsonrpc_request* request = nullptr;
  std::string bdev_name;
};

void SendCreateComplete(void* ctx, int status) {
  auto* completion = static_cast<RpcCompletion*>(ctx);
  if (status == 0) {
    auto* w = spdk_jsonrpc_begin_result(completion->request);
    spdk_json_write_string(w, completion->bdev_name.c_str());
    spdk_jsonrpc_end_result(completion->request, w);
  } else {
    spdk_jsonrpc_send_error_response_fmt(
        completion->request, status, "Failed to create replicated bdev %s: %s",
        completion->bdev_name.c_str(), spdk_strerror(-status));
  }
  delete completion;
}

void SendDeleteComplete(void* ctx, int status) {
  auto* completion = static_cast<RpcCompletion*>(ctx);
  if (status == 0) {
    spdk_jsonrpc_send_bool_response(completion->request, true);
  } else {
    spdk_jsonrpc_send_error_response_fmt(
        completion->request, status, "Failed to delete replicated bdev %s: %s",
        completion->bdev_name.c_str(), spdk_strerror(-status));
  }
  delete completion;
}

bool ReplicaNameIsPreferred(const RpcBdevReplicatedCreate& req,
                            const char* name) {
  if (req.preferred_read_replica == nullptr) {
    return false;
  }
  return std::strcmp(req.preferred_read_replica, name) == 0;
}

int StatusToJsonRpcError(const replicated_bdev::Status& status) {
  switch (status.code()) {
    case replicated_bdev::StatusCode::kOk:
      return 0;
    case replicated_bdev::StatusCode::kInvalidArgument:
      return -EINVAL;
    case replicated_bdev::StatusCode::kNoReplica:
      return -ENODEV;
    case replicated_bdev::StatusCode::kUnsupported:
      return -ENOTSUP;
    case replicated_bdev::StatusCode::kIoError:
      return -EIO;
  }
  return -EIO;
}

void SendStatusError(struct spdk_jsonrpc_request* request,
                     const replicated_bdev::Status& status) {
  spdk_jsonrpc_send_error_response(request, StatusToJsonRpcError(status),
                                   status.message().c_str());
}

bool DecodeNameRequest(struct spdk_jsonrpc_request* request,
                       const struct spdk_json_val* params,
                       RpcBdevReplicatedName* req) {
  if (spdk_json_decode_object(params, kNameDecoders, SPDK_COUNTOF(kNameDecoders),
                              req) != 0) {
    spdk_jsonrpc_send_error_response(
        request, SPDK_JSONRPC_ERROR_INVALID_PARAMS,
        "spdk_json_decode_object failed");
    FreeNameRequest(req);
    return false;
  }
  if (req->name == nullptr || req->name[0] == '\0') {
    spdk_jsonrpc_send_error_response(request, -EINVAL,
                                     "replicated bdev name must not be empty");
    FreeNameRequest(req);
    return false;
  }
  return true;
}

void WriteTraceSnapshot(struct spdk_json_write_ctx* w,
                        const replicated_bdev::PerRequestTraceSnapshot& snapshot) {
  spdk_json_write_object_begin(w);
  spdk_json_write_named_bool(w, "enabled", snapshot.enabled);
  spdk_json_write_named_uint64(w, "sample_rate", snapshot.sample_rate);
  spdk_json_write_named_uint64(w, "max_events", snapshot.max_events);
  spdk_json_write_named_uint64(w, "dropped_events", snapshot.dropped_events);
  spdk_json_write_named_uint64(w, "next_trace_id", snapshot.next_trace_id);
  spdk_json_write_named_uint64(w, "ticks_hz", snapshot.ticks_hz);
  spdk_json_write_named_uint64(
      w, "external_context_set_count", snapshot.external_context_set_count);
  spdk_json_write_named_uint64(w, "external_context_thread_hit_count",
                               snapshot.external_context_thread_hit_count);
  spdk_json_write_named_uint64(w, "external_context_process_hit_count",
                               snapshot.external_context_process_hit_count);
  spdk_json_write_named_uint64(
      w, "external_context_empty_count", snapshot.external_context_empty_count);
  spdk_json_write_named_array_begin(w, "events");
  for (const auto& event : snapshot.events) {
    spdk_json_write_object_begin(w);
    spdk_json_write_named_uint64(w, "trace_id", event.trace_id);
    spdk_json_write_named_uint64(w, "request_op_id", event.request_op_id);
    spdk_json_write_named_string(w, "request_trace_id",
                                 event.request_trace_id.c_str());
    spdk_json_write_named_string(
        w, "event", replicated_bdev::TraceEventKindName(event.event));
    spdk_json_write_named_string(
        w, "op", replicated_bdev::OperationKindName(event.operation));
    spdk_json_write_named_uint64(w, "offset_blocks", event.offset_blocks);
    spdk_json_write_named_uint64(w, "num_blocks", event.num_blocks);
    spdk_json_write_named_uint64(w, "bytes", event.bytes);
    spdk_json_write_named_int32(w, "replica_index", event.replica_index);
    spdk_json_write_named_string(w, "bdev", event.bdev_name.c_str());
    spdk_json_write_named_bool(w, "success", event.success);
    spdk_json_write_named_int32(w, "rc", event.rc);
    spdk_json_write_named_uint64(w, "tsc", event.tsc);
    spdk_json_write_object_end(w);
  }
  spdk_json_write_array_end(w);
  spdk_json_write_object_end(w);
}

void WriteLatencyHistogram(
    struct spdk_json_write_ctx* w,
    const char* name,
    const replicated_bdev::LatencyHistogramSnapshot& histogram) {
  spdk_json_write_named_object_begin(w, name);
  spdk_json_write_named_uint64(w, "total_count", histogram.total_count);
  spdk_json_write_named_uint64(w, "min_ns", histogram.min_ns);
  spdk_json_write_named_uint64(w, "max_ns", histogram.max_ns);
  spdk_json_write_named_array_begin(w, "bucket_upper_bounds_ns");
  for (const auto bound : histogram.bucket_upper_bounds_ns) {
    spdk_json_write_uint64(w, bound);
  }
  spdk_json_write_array_end(w);
  spdk_json_write_named_array_begin(w, "counts");
  for (const auto count : histogram.counts) {
    spdk_json_write_uint64(w, count);
  }
  spdk_json_write_array_end(w);
  spdk_json_write_object_end(w);
}

void WriteMonitorOperation(
    struct spdk_json_write_ctx* w,
    const replicated_bdev::MonitorOperationSnapshot& operation) {
  spdk_json_write_object_begin(w);
  spdk_json_write_named_string(
      w, "op", replicated_bdev::OperationKindName(operation.operation));
  spdk_json_write_named_uint64(w, "parent_ops", operation.parent_ops);
  spdk_json_write_named_uint64(w, "parent_failed_ops",
                               operation.parent_failed_ops);
  spdk_json_write_named_uint64(w, "user_bytes", operation.user_bytes);
  spdk_json_write_named_uint64(w, "replicated_bytes",
                               operation.replicated_bytes);
  WriteLatencyHistogram(w, "parent_latency", operation.parent_latency);
  WriteLatencyHistogram(w, "critical_child_latency",
                        operation.critical_child_latency);
  WriteLatencyHistogram(w, "replicated_overhead_latency",
                        operation.replicated_overhead_latency);
  WriteLatencyHistogram(w, "pre_child_latency", operation.pre_child_latency);
  WriteLatencyHistogram(w, "post_child_latency", operation.post_child_latency);
  WriteLatencyHistogram(w, "fanout_spread_latency",
                        operation.fanout_spread_latency);
  spdk_json_write_object_end(w);
}

void WriteMonitorReplicaOperation(
    struct spdk_json_write_ctx* w,
    const replicated_bdev::MonitorReplicaOperationSnapshot& replica) {
  spdk_json_write_object_begin(w);
  spdk_json_write_named_string(
      w, "op", replicated_bdev::OperationKindName(replica.operation));
  spdk_json_write_named_uint64(w, "replica_index", replica.replica_index);
  spdk_json_write_named_uint64(w, "child_ops", replica.child_ops);
  spdk_json_write_named_uint64(w, "child_bytes", replica.child_bytes);
  spdk_json_write_named_uint64(w, "child_submit_failures",
                               replica.child_submit_failures);
  spdk_json_write_named_uint64(w, "child_completion_failures",
                               replica.child_completion_failures);
  spdk_json_write_named_uint64(w, "read_selected_count",
                               replica.read_selected_count);
  spdk_json_write_named_uint64(w, "read_retry_count",
                               replica.read_retry_count);
  WriteLatencyHistogram(w, "child_latency", replica.child_latency);
  spdk_json_write_object_end(w);
}

void WriteMonitorSnapshot(
    struct spdk_json_write_ctx* w,
    const replicated_bdev::ReplicatedBdevMonitorSnapshot& snapshot) {
  spdk_json_write_object_begin(w);
  spdk_json_write_named_bool(w, "attribution_enabled",
                             snapshot.attribution_enabled);
  spdk_json_write_named_bool(w, "trace_enabled", snapshot.trace_enabled);
  spdk_json_write_named_uint64(w, "trace_sample_rate",
                               snapshot.trace_sample_rate);
  spdk_json_write_named_uint64(w, "trace_max_events",
                               snapshot.trace_max_events);
  spdk_json_write_named_uint64(w, "trace_event_count",
                               snapshot.trace_event_count);
  spdk_json_write_named_uint64(w, "trace_dropped_events",
                               snapshot.trace_dropped_events);
  spdk_json_write_named_uint64(w, "ticks_hz", snapshot.ticks_hz);
  spdk_json_write_named_uint64(w, "replica_count", snapshot.replica_count);
  spdk_json_write_named_array_begin(w, "replica_bdev_names");
  for (const auto& name : snapshot.replica_bdev_names) {
    spdk_json_write_string(w, name.c_str());
  }
  spdk_json_write_array_end(w);
  spdk_json_write_named_array_begin(w, "operations");
  for (const auto& operation : snapshot.operations) {
    WriteMonitorOperation(w, operation);
  }
  spdk_json_write_array_end(w);
  spdk_json_write_named_array_begin(w, "replica_operations");
  for (const auto& replica : snapshot.replica_operations) {
    WriteMonitorReplicaOperation(w, replica);
  }
  spdk_json_write_array_end(w);
  spdk_json_write_object_end(w);
}

}  // namespace

extern "C" void rpc_bdev_replicated_create(
    struct spdk_jsonrpc_request* request, const struct spdk_json_val* params) {
  RpcBdevReplicatedCreate req;

  if (spdk_json_decode_object(params, kCreateDecoders,
                              SPDK_COUNTOF(kCreateDecoders), &req) != 0) {
    spdk_jsonrpc_send_error_response(
        request, SPDK_JSONRPC_ERROR_INVALID_PARAMS,
        "spdk_json_decode_object failed");
    FreeCreateRequest(&req);
    return;
  }

  if (req.name == nullptr || req.name[0] == '\0') {
    spdk_jsonrpc_send_error_response(request, -EINVAL,
                                     "replicated bdev name must not be empty");
    FreeCreateRequest(&req);
    return;
  }
  if (req.base_bdevs.count == 0) {
    spdk_jsonrpc_send_error_response(request, -EINVAL,
                                     "base_bdevs must not be empty");
    FreeCreateRequest(&req);
    return;
  }

  replicated_bdev::SpdkReplicatedBdevOptions options;
  options.name = req.name;
  options.enable_metrics = req.enable_metrics;
  options.enable_attribution_monitor = req.enable_attribution_monitor;
  options.enable_trace = req.enable_trace;
  options.trace_sample_rate = req.trace_sample_rate;
  options.trace_max_events = req.trace_max_events;
  options.replication.collect_latency = req.collect_latency;
  options.replication.required_replica_count = req.base_bdevs.count;
  options.replicas.reserve(req.base_bdevs.count);

  for (size_t i = 0; i < req.base_bdevs.count; ++i) {
    if (req.base_bdevs.names[i] == nullptr || req.base_bdevs.names[i][0] == '\0') {
      spdk_jsonrpc_send_error_response(request, -EINVAL,
                                       "base bdev name must not be empty");
      FreeCreateRequest(&req);
      return;
    }
    replicated_bdev::SpdkReplicaOptions replica;
    replica.bdev_name = req.base_bdevs.names[i];
    replica.preferred_read_replica =
        ReplicaNameIsPreferred(req, req.base_bdevs.names[i]);
    options.replicas.push_back(replica);
  }

  auto* completion = new RpcCompletion();
  completion->request = request;
  completion->bdev_name = options.name;

  const int rc = replicated_bdev::CreateSpdkReplicatedBdev(
      options, SendCreateComplete, completion);
  if (rc != 0) {
    // The API completes synchronously on all current paths, so the callback
    // already reported the error and freed completion.
  }

  FreeCreateRequest(&req);
}

SPDK_RPC_REGISTER("bdev_replicated_create", rpc_bdev_replicated_create,
                  SPDK_RPC_RUNTIME)

extern "C" void rpc_bdev_replicated_delete(
    struct spdk_jsonrpc_request* request, const struct spdk_json_val* params) {
  RpcBdevReplicatedDelete req;

  if (spdk_json_decode_object(params, kDeleteDecoders,
                              SPDK_COUNTOF(kDeleteDecoders), &req) != 0) {
    spdk_jsonrpc_send_error_response(
        request, SPDK_JSONRPC_ERROR_INVALID_PARAMS,
        "spdk_json_decode_object failed");
    FreeDeleteRequest(&req);
    return;
  }
  if (req.name == nullptr || req.name[0] == '\0') {
    spdk_jsonrpc_send_error_response(request, -EINVAL,
                                     "replicated bdev name must not be empty");
    FreeDeleteRequest(&req);
    return;
  }

  auto* completion = new RpcCompletion();
  completion->request = request;
  completion->bdev_name = req.name;

  const int rc = replicated_bdev::DeleteSpdkReplicatedBdev(
      req.name, SendDeleteComplete, completion);
  if (rc != 0) {
    SendDeleteComplete(completion, rc);
  }

  FreeDeleteRequest(&req);
}

SPDK_RPC_REGISTER("bdev_replicated_delete", rpc_bdev_replicated_delete,
                  SPDK_RPC_RUNTIME)

extern "C" void rpc_bdev_replicated_get_monitor(
    struct spdk_jsonrpc_request* request, const struct spdk_json_val* params) {
  RpcBdevReplicatedName req;
  if (!DecodeNameRequest(request, params, &req)) {
    return;
  }

  replicated_bdev::ReplicatedBdevMonitorSnapshot snapshot;
  const auto status =
      replicated_bdev::GetSpdkReplicatedBdevMonitor(req.name, &snapshot);
  if (!status.ok()) {
    SendStatusError(request, status);
    FreeNameRequest(&req);
    return;
  }

  auto* w = spdk_jsonrpc_begin_result(request);
  WriteMonitorSnapshot(w, snapshot);
  spdk_jsonrpc_end_result(request, w);
  FreeNameRequest(&req);
}

SPDK_RPC_REGISTER("bdev_replicated_get_monitor",
                  rpc_bdev_replicated_get_monitor, SPDK_RPC_RUNTIME)

extern "C" void rpc_bdev_replicated_reset_monitor(
    struct spdk_jsonrpc_request* request, const struct spdk_json_val* params) {
  RpcBdevReplicatedName req;
  if (!DecodeNameRequest(request, params, &req)) {
    return;
  }

  const auto status = replicated_bdev::ResetSpdkReplicatedBdevMonitor(req.name);
  if (!status.ok()) {
    SendStatusError(request, status);
    FreeNameRequest(&req);
    return;
  }

  spdk_jsonrpc_send_bool_response(request, true);
  FreeNameRequest(&req);
}

SPDK_RPC_REGISTER("bdev_replicated_reset_monitor",
                  rpc_bdev_replicated_reset_monitor, SPDK_RPC_RUNTIME)

extern "C" void rpc_bdev_replicated_get_trace(
    struct spdk_jsonrpc_request* request, const struct spdk_json_val* params) {
  RpcBdevReplicatedName req;
  if (!DecodeNameRequest(request, params, &req)) {
    return;
  }

  replicated_bdev::PerRequestTraceSnapshot snapshot;
  const auto status =
      replicated_bdev::GetSpdkReplicatedBdevTrace(req.name, &snapshot);
  if (!status.ok()) {
    SendStatusError(request, status);
    FreeNameRequest(&req);
    return;
  }

  auto* w = spdk_jsonrpc_begin_result(request);
  WriteTraceSnapshot(w, snapshot);
  spdk_jsonrpc_end_result(request, w);
  FreeNameRequest(&req);
}

SPDK_RPC_REGISTER("bdev_replicated_get_trace",
                  rpc_bdev_replicated_get_trace, SPDK_RPC_RUNTIME)

extern "C" void rpc_bdev_replicated_reset_trace(
    struct spdk_jsonrpc_request* request, const struct spdk_json_val* params) {
  RpcBdevReplicatedName req;
  if (!DecodeNameRequest(request, params, &req)) {
    return;
  }

  const auto status = replicated_bdev::ResetSpdkReplicatedBdevTrace(req.name);
  if (!status.ok()) {
    SendStatusError(request, status);
    FreeNameRequest(&req);
    return;
  }

  spdk_jsonrpc_send_bool_response(request, true);
  FreeNameRequest(&req);
}

SPDK_RPC_REGISTER("bdev_replicated_reset_trace",
                  rpc_bdev_replicated_reset_trace, SPDK_RPC_RUNTIME)
