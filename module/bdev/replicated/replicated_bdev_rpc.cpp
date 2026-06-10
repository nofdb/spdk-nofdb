// SPDX-License-Identifier: BSD-3-Clause

#include <cerrno>
#include <cstddef>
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
  bool collect_latency = true;
};

struct RpcBdevReplicatedDelete {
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
    {"collect_latency", offsetof(RpcBdevReplicatedCreate, collect_latency),
     spdk_json_decode_bool, true},
};

const struct spdk_json_object_decoder kDeleteDecoders[] = {
    {"name", offsetof(RpcBdevReplicatedDelete, name), spdk_json_decode_string},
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
