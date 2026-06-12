#  SPDX-License-Identifier: BSD-3-Clause

SPDK_ROOT_DIR := $(abspath $(CURDIR)/../../..)
include $(SPDK_ROOT_DIR)/mk/spdk.common.mk

SO_VER := 1
SO_MINOR := 0

NOFDB_ROOT_DIR := $(abspath $(SPDK_ROOT_DIR)/../..)

CXXFLAGS += -I$(NOFDB_ROOT_DIR)
CXXFLAGS += -I$(NOFDB_ROOT_DIR)/src/storage/replicated_bdev/include
CXXFLAGS += -I$(NOFDB_ROOT_DIR)/src/storage/replicated_bdev/src/spdk

CXX_SRCS = \
	replicated_bdev_common_status.cpp \
	replicated_bdev_config_replication_config.cpp \
	replicated_bdev_stats_latency_histogram.cpp \
	replicated_bdev_stats_replication_metrics.cpp \
	replicated_bdev_spdk_options.cpp \
	replicated_bdev_spdk_channel.cpp \
	replicated_bdev_spdk_replica.cpp \
	replicated_bdev_spdk_device.cpp \
	replicated_bdev_spdk_io.cpp \
	replicated_bdev_spdk_metrics.cpp \
	replicated_bdev_spdk_monitor.cpp \
	replicated_bdev_spdk_trace.cpp \
	replicated_bdev_spdk_module.cpp \
	replicated_bdev_rpc.cpp

LIBNAME = bdev_replicated

SPDK_MAP_FILE = $(SPDK_ROOT_DIR)/mk/spdk_blank.map

include $(SPDK_ROOT_DIR)/mk/spdk.lib.mk
