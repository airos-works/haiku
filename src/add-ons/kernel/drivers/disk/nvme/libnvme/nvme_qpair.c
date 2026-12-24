/*-
 *   BSD LICENSE
 *
 *   Copyright (c) Intel Corporation. All rights reserved.
 *   Copyright (c) 2017, Western Digital Corporation or its affiliates.
 *
 *   Redistribution and use in source and binary forms, with or without
 *   modification, are permitted provided that the following conditions
 *   are met:
 *
 *     * Redistributions of source code must retain the above copyright
 *       notice, this list of conditions and the following disclaimer.
 *     * Redistributions in binary form must reproduce the above copyright
 *       notice, this list of conditions and the following disclaimer in
 *       the documentation and/or other materials provided with the
 *       distribution.
 *     * Neither the name of Intel Corporation nor the names of its
 *       contributors may be used to endorse or promote products derived
 *       from this software without specific prior written permission.
 *
 *   THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
 *   "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
 *   LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
 *   A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
 *   OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
 *   SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
 *   LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
 *   DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
 *   THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 *   (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
 *   OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#include "nvme_internal.h"

struct nvme_qpair_string {
	uint16_t	value;
	const char 	*str;
};

static const struct nvme_qpair_string admin_opcode[] = {
	{ NVME_OPC_DELETE_IO_SQ,	"DELETE IO SQ" },
	{ NVME_OPC_CREATE_IO_SQ,	"CREATE IO SQ" },
	{ NVME_OPC_GET_LOG_PAGE,	"GET LOG PAGE" },
	{ NVME_OPC_DELETE_IO_CQ,	"DELETE IO CQ" },
	{ NVME_OPC_CREATE_IO_CQ,	"CREATE IO CQ" },
	{ NVME_OPC_IDENTIFY, 		"IDENTIFY" },
	{ NVME_OPC_ABORT,		"ABORT" },
	{ NVME_OPC_SET_FEATURES,	"SET FEATURES" },
	{ NVME_OPC_GET_FEATURES,	"GET FEATURES" },
	{ NVME_OPC_ASYNC_EVENT_REQUEST, "ASYNC EVENT REQUEST" },
	{ NVME_OPC_NS_MANAGEMENT,	"NAMESPACE MANAGEMENT" },
	{ NVME_OPC_FIRMWARE_COMMIT,	"FIRMWARE COMMIT" },
	{ NVME_OPC_FIRMWARE_IMAGE_DOWNLOAD, "FIRMWARE IMAGE DOWNLOAD" },
	{ NVME_OPC_NS_ATTACHMENT,	"NAMESPACE ATTACHMENT" },
	{ NVME_OPC_FORMAT_NVM,		"FORMAT NVM" },
	{ NVME_OPC_SECURITY_SEND,	"SECURITY SEND" },
	{ NVME_OPC_SECURITY_RECEIVE,	"SECURITY RECEIVE" },
	{ 0xFFFF,			"ADMIN COMMAND" }
};

static const struct nvme_qpair_string io_opcode[] = {
	{ NVME_OPC_FLUSH,		"FLUSH" },
	{ NVME_OPC_WRITE,		"WRITE" },
	{ NVME_OPC_READ,		"READ" },
	{ NVME_OPC_WRITE_UNCORRECTABLE, "WRITE UNCORRECTABLE" },
	{ NVME_OPC_COMPARE,		"COMPARE" },
	{ NVME_OPC_WRITE_ZEROES,	"WRITE ZEROES" },
	{ NVME_OPC_DATASET_MANAGEMENT,	"DATASET MANAGEMENT" },
	{ NVME_OPC_RESERVATION_REGISTER, "RESERVATION REGISTER" },
	{ NVME_OPC_RESERVATION_REPORT,	"RESERVATION REPORT" },
	{ NVME_OPC_RESERVATION_ACQUIRE, "RESERVATION ACQUIRE" },
	{ NVME_OPC_RESERVATION_RELEASE, "RESERVATION RELEASE" },
	{ 0xFFFF,			"IO COMMAND" }
};

static const struct nvme_qpair_string generic_status[] = {
	{ NVME_SC_SUCCESS,			"SUCCESS" },
	{ NVME_SC_INVALID_OPCODE,		"INVALID OPCODE" },
	{ NVME_SC_INVALID_FIELD,		"INVALID FIELD" },
	{ NVME_SC_COMMAND_ID_CONFLICT,		"COMMAND ID CONFLICT" },
	{ NVME_SC_DATA_TRANSFER_ERROR,		"DATA TRANSFER ERROR" },
	{ NVME_SC_ABORTED_POWER_LOSS,		"ABORTED - POWER LOSS" },
	{ NVME_SC_INTERNAL_DEVICE_ERROR,	"INTERNAL DEVICE ERROR" },
	{ NVME_SC_ABORTED_BY_REQUEST,		"ABORTED - BY REQUEST" },
	{ NVME_SC_ABORTED_SQ_DELETION,		"ABORTED - SQ DELETION" },
	{ NVME_SC_ABORTED_FAILED_FUSED,		"ABORTED - FAILED FUSED" },
	{ NVME_SC_ABORTED_MISSING_FUSED,	"ABORTED - MISSING FUSED" },
	{ NVME_SC_INVALID_NAMESPACE_OR_FORMAT,	"INVALID NAMESPACE OR FORMAT" },
	{ NVME_SC_COMMAND_SEQUENCE_ERROR,	"COMMAND SEQUENCE ERROR" },
	{ NVME_SC_INVALID_SGL_SEG_DESCRIPTOR,	"INVALID SGL SEGMENT DESCRIPTOR" },
	{ NVME_SC_INVALID_NUM_SGL_DESCIRPTORS,	"INVALID NUMBER OF SGL DESCRIPTORS" },
	{ NVME_SC_DATA_SGL_LENGTH_INVALID,	"DATA SGL LENGTH INVALID" },
	{ NVME_SC_METADATA_SGL_LENGTH_INVALID,	"METADATA SGL LENGTH INVALID" },
	{ NVME_SC_SGL_DESCRIPTOR_TYPE_INVALID,	"SGL DESCRIPTOR TYPE INVALID" },
	{ NVME_SC_INVALID_CONTROLLER_MEM_BUF,	"INVALID CONTROLLER MEMORY BUFFER" },
	{ NVME_SC_INVALID_PRP_OFFSET,		"INVALID PRP OFFSET" },
	{ NVME_SC_ATOMIC_WRITE_UNIT_EXCEEDED,	"ATOMIC WRITE UNIT EXCEEDED" },
	{ NVME_SC_LBA_OUT_OF_RANGE,		"LBA OUT OF RANGE" },
	{ NVME_SC_CAPACITY_EXCEEDED,		"CAPACITY EXCEEDED" },
	{ NVME_SC_NAMESPACE_NOT_READY,		"NAMESPACE NOT READY" },
	{ NVME_SC_RESERVATION_CONFLICT,		"RESERVATION CONFLICT" },
	{ NVME_SC_FORMAT_IN_PROGRESS,		"FORMAT IN PROGRESS" },
	{ 0xFFFF,				"GENERIC" }
};

static const struct nvme_qpair_string command_specific_status[] = {
	{ NVME_SC_COMPLETION_QUEUE_INVALID,	"INVALID COMPLETION QUEUE" },
	{ NVME_SC_INVALID_QUEUE_IDENTIFIER,	"INVALID QUEUE IDENTIFIER" },
	{ NVME_SC_MAXIMUM_QUEUE_SIZE_EXCEEDED,	"MAX QUEUE SIZE EXCEEDED" },
	{ NVME_SC_ABORT_COMMAND_LIMIT_EXCEEDED,	"ABORT CMD LIMIT EXCEEDED" },
	{ NVME_SC_ASYNC_EVENT_REQUEST_LIMIT_EXCEEDED,"ASYNC LIMIT EXCEEDED" },
	{ NVME_SC_INVALID_FIRMWARE_SLOT,	"INVALID FIRMWARE SLOT" },
	{ NVME_SC_INVALID_FIRMWARE_IMAGE,	"INVALID FIRMWARE IMAGE" },
	{ NVME_SC_INVALID_INTERRUPT_VECTOR,	"INVALID INTERRUPT VECTOR" },
	{ NVME_SC_INVALID_LOG_PAGE,		"INVALID LOG PAGE" },
	{ NVME_SC_INVALID_FORMAT,		"INVALID FORMAT" },
	{ NVME_SC_FIRMWARE_REQ_CONVENTIONAL_RESET,"FIRMWARE REQUIRES CONVENTIONAL RESET" },
	{ NVME_SC_INVALID_QUEUE_DELETION,	"INVALID QUEUE DELETION" },
	{ NVME_SC_FEATURE_ID_NOT_SAVEABLE,	"FEATURE ID NOT SAVEABLE" },
	{ NVME_SC_FEATURE_NOT_CHANGEABLE,	"FEATURE NOT CHANGEABLE" },
	{ NVME_SC_FEATURE_NOT_NAMESPACE_SPECIFIC,"FEATURE NOT NAMESPACE SPECIFIC" },
	{ NVME_SC_FIRMWARE_REQ_NVM_RESET,	"FIRMWARE REQUIRES NVM RESET" },
	{ NVME_SC_FIRMWARE_REQ_RESET,		"FIRMWARE REQUIRES RESET" },
	{ NVME_SC_FIRMWARE_REQ_MAX_TIME_VIOLATION,"FIRMWARE REQUIRES MAX TIME VIOLATION" },
	{ NVME_SC_FIRMWARE_ACTIVATION_PROHIBITED,"FIRMWARE ACTIVATION PROHIBITED" },
	{ NVME_SC_OVERLAPPING_RANGE,		"OVERLAPPING RANGE" },
	{ NVME_SC_NAMESPACE_INSUFFICIENT_CAPACITY,"NAMESPACE INSUFFICIENT CAPACITY" },
	{ NVME_SC_NAMESPACE_ID_UNAVAILABLE,	"NAMESPACE ID UNAVAILABLE" },
	{ NVME_SC_NAMESPACE_ALREADY_ATTACHED,	"NAMESPACE ALREADY ATTACHED" },
	{ NVME_SC_NAMESPACE_IS_PRIVATE,		"NAMESPACE IS PRIVATE" },
	{ NVME_SC_NAMESPACE_NOT_ATTACHED,	"NAMESPACE NOT ATTACHED" },
	{ NVME_SC_THINPROVISIONING_NOT_SUPPORTED,"THINPROVISIONING NOT SUPPORTED" },
	{ NVME_SC_CONTROLLER_LIST_INVALID,	"CONTROLLER LIST INVALID" },
	{ NVME_SC_CONFLICTING_ATTRIBUTES,	"CONFLICTING ATTRIBUTES" },
	{ NVME_SC_INVALID_PROTECTION_INFO,	"INVALID PROTECTION INFO" },
	{ NVME_SC_ATTEMPTED_WRITE_TO_RO_PAGE,	"WRITE TO RO PAGE" },
	{ 0xFFFF,				"COMMAND SPECIFIC" }
};

static const struct nvme_qpair_string media_error_status[] = {
	{ NVME_SC_WRITE_FAULTS, 		"WRITE FAULTS" },
	{ NVME_SC_UNRECOVERED_READ_ERROR, 	"UNRECOVERED READ ERROR" },
	{ NVME_SC_GUARD_CHECK_ERROR, 		"GUARD CHECK ERROR" },
	{ NVME_SC_APPLICATION_TAG_CHECK_ERROR, 	"APPLICATION TAG CHECK ERROR" },
	{ NVME_SC_REFERENCE_TAG_CHECK_ERROR, 	"REFERENCE TAG CHECK ERROR" },
	{ NVME_SC_COMPARE_FAILURE, 		"COMPARE FAILURE" },
	{ NVME_SC_ACCESS_DENIED, 		"ACCESS DENIED" },
	{ NVME_SC_DEALLOCATED_OR_UNWRITTEN_BLOCK, "DEALLOCATED OR UNWRITTEN BLOCK" },
	{ 0xFFFF, 				"MEDIA ERROR" }
};

static inline bool nvme_qpair_is_admin_queue(struct nvme_qpair *qpair)
{
	return qpair->id == 0;
}

static inline bool nvme_qpair_is_io_queue(struct nvme_qpair *qpair)
{
	return qpair->id != 0;
}

static const char*nvme_qpair_get_string(const struct nvme_qpair_string *strings,
					uint16_t value)
{
	const struct nvme_qpair_string *entry;

	entry = strings;

	while (entry->value != 0xFFFF) {
		if (entry->value == value)
			return entry->str;
		entry++;
	}
	return entry->str;
}

static void nvme_qpair_admin_qpair_print_command(struct nvme_qpair *qpair,
						 struct nvme_cmd *cmd)
{
	nvme_info("%s (%02x) sqid:%d cid:%d nsid:%x cdw10:%08x cdw11:%08x\n",
		  nvme_qpair_get_string(admin_opcode, cmd->opc), cmd->opc,
		  qpair->id, cmd->cid,
		  cmd->nsid, cmd->cdw10, cmd->cdw11);
}

static void nvme_qpair_io_qpair_print_command(struct nvme_qpair *qpair,
					      struct nvme_cmd *cmd)
{
	nvme_assert(qpair != NULL, "print_command: qpair == NULL\n");
	nvme_assert(cmd != NULL, "print_command: cmd == NULL\n");

	switch ((int)cmd->opc) {
	case NVME_OPC_WRITE:
	case NVME_OPC_READ:
	case NVME_OPC_WRITE_UNCORRECTABLE:
	case NVME_OPC_COMPARE:
		nvme_info("%s sqid:%d cid:%d nsid:%d lba:%llu len:%d\n",
			  nvme_qpair_get_string(io_opcode, cmd->opc),
			  qpair->id, cmd->cid, cmd->nsid,
			  ((unsigned long long)cmd->cdw11 << 32) + cmd->cdw10,
			  (cmd->cdw12 & 0xFFFF) + 1);
		break;
	case NVME_OPC_FLUSH:
	case NVME_OPC_DATASET_MANAGEMENT:
		nvme_info("%s sqid:%d cid:%d nsid:%d\n",
			  nvme_qpair_get_string(io_opcode, cmd->opc),
			  qpair->id, cmd->cid, cmd->nsid);
		break;
	default:
		nvme_info("%s (%02x) sqid:%d cid:%d nsid:%d\n",
			  nvme_qpair_get_string(io_opcode, cmd->opc),
			  cmd->opc, qpair->id, cmd->cid, cmd->nsid);
		break;
	}
}

static void nvme_qpair_print_command(struct nvme_qpair *qpair,
				     struct nvme_cmd *cmd)
{
	nvme_assert(qpair != NULL, "qpair can not be NULL");
	nvme_assert(cmd != NULL, "cmd can not be NULL");

	if (nvme_qpair_is_admin_queue(qpair))
		return nvme_qpair_admin_qpair_print_command(qpair, cmd);

	return nvme_qpair_io_qpair_print_command(qpair, cmd);
}

static const char *get_status_string(uint16_t sct, uint16_t sc)
{
	const struct nvme_qpair_string *entry;

	switch (sct) {
	case NVME_SCT_GENERIC:
		entry = generic_status;
		break;
	case NVME_SCT_COMMAND_SPECIFIC:
		entry = command_specific_status;
		break;
	case NVME_SCT_MEDIA_ERROR:
		entry = media_error_status;
		break;
	case NVME_SCT_VENDOR_SPECIFIC:
		return "VENDOR SPECIFIC";
	default:
		return "RESERVED";
	}

	return nvme_qpair_get_string(entry, sc);
}

static void nvme_qpair_print_completion(struct nvme_qpair *qpair,
					struct nvme_cpl *cpl)
{
	nvme_info("Cpl: %s (%02x/%02x) sqid:%d cid:%d "
		  "cdw0:%x sqhd:%04x p:%x m:%x dnr:%x\n",
		  get_status_string(cpl->status.sct, cpl->status.sc),
		  cpl->status.sct,
		  cpl->status.sc,
		  cpl->sqid,
		  cpl->cid,
		  cpl->cdw0,
		  cpl->sqhd,
		  cpl->status.p,
		  cpl->status.m,
		  cpl->status.dnr);
}

static bool nvme_qpair_completion_retry(const struct nvme_cpl *cpl)
{
	/*
	 * TODO: spec is not clear how commands that are aborted due
	 *  to TLER will be marked.  So for now, it seems
	 *  NAMESPACE_NOT_READY is the only case where we should
	 *  look at the DNR bit.
	 */
	switch ((int)cpl->status.sct) {
	case NVME_SCT_GENERIC:
		switch ((int)cpl->status.sc) {
		case NVME_SC_NAMESPACE_NOT_READY:
		case NVME_SC_FORMAT_IN_PROGRESS:
			if (cpl->status.dnr)
				return false;
			return true;
		case NVME_SC_INVALID_OPCODE:
		case NVME_SC_INVALID_FIELD:
		case NVME_SC_COMMAND_ID_CONFLICT:
		case NVME_SC_DATA_TRANSFER_ERROR:
		case NVME_SC_ABORTED_POWER_LOSS:
		case NVME_SC_INTERNAL_DEVICE_ERROR:
		case NVME_SC_ABORTED_BY_REQUEST:
		case NVME_SC_ABORTED_SQ_DELETION:
		case NVME_SC_ABORTED_FAILED_FUSED:
		case NVME_SC_ABORTED_MISSING_FUSED:
		case NVME_SC_INVALID_NAMESPACE_OR_FORMAT:
		case NVME_SC_COMMAND_SEQUENCE_ERROR:
		case NVME_SC_LBA_OUT_OF_RANGE:
		case NVME_SC_CAPACITY_EXCEEDED:
		default:
			return false;
		}
	case NVME_SCT_COMMAND_SPECIFIC:
	case NVME_SCT_MEDIA_ERROR:
	case NVME_SCT_VENDOR_SPECIFIC:
	default:
		return false;
	}
}

static inline void nvme_qpair_copy_command(struct nvme_cmd *dst,
					   const struct nvme_cmd *src)
{
	/* dst and src are known to be non-overlapping and 64-byte aligned. */
#if defined(__AVX__)
	__m256i *d256 = (__m256i *)dst;
	const __m256i *s256 = (const __m256i *)src;

	_mm256_store_si256(&d256[0], _mm256_load_si256(&s256[0]));
	_mm256_store_si256(&d256[1], _mm256_load_si256(&s256[1]));
#elif defined(__SSE2__)
	__m128i *d128 = (__m128i *)dst;
	const __m128i *s128 = (const __m128i *)src;

	_mm_store_si128(&d128[0], _mm_load_si128(&s128[0]));
	_mm_store_si128(&d128[1], _mm_load_si128(&s128[1]));
	_mm_store_si128(&d128[2], _mm_load_si128(&s128[2]));
	_mm_store_si128(&d128[3], _mm_load_si128(&s128[3]));
#else
	*dst = *src;
#endif
}

/*
 * Hand a command to the controller. The qpair is locked.
 */
static void nvme_qpair_submit_command(struct nvme_qpair *qpair,
				      struct nvme_request *req)
{
	/*
	 * Set the request active and copy its command
	 * to the submission queue.
	 */
	nvme_debug("qpair %d: Submit command, tail %d, cid %d\n",
		   qpair->id, (int)qpair->sq_tail, (int)req->cmd.cid);

	req->active = true;
	nvme_qpair_copy_command(&qpair->cmd[qpair->sq_tail], &req->cmd);
#if defined(NVME_HAIKU_NONCOHERENT_DMA)
	if (!qpair->sq_in_cmb) {
		nvme_dma_clean_alias(qpair->cmd_bus_addr
			+ qpair->sq_tail * sizeof(struct nvme_cmd),
			sizeof(struct nvme_cmd));
	}
#endif

	if (++qpair->sq_tail == qpair->entries)
		qpair->sq_tail = 0;

	nvme_wmb();
	nvme_mmio_write_4(qpair->sq_tdbl, qpair->sq_tail);
}

/*
 * Report a request's completion and free it. The qpair is locked.
 */
static void nvme_qpair_finish_request(struct nvme_request *req,
				      const struct nvme_cpl *cpl)
{
	if (req->cb_fn)
		req->cb_fn(req->cb_arg, cpl);

	nvme_request_free_locked(req);
}

/*
 * The controller is done with a request. The qpair is locked.
 */
static void nvme_qpair_complete_request(struct nvme_qpair *qpair,
					struct nvme_request *req,
					struct nvme_cpl *cpl,
					bool print_on_error)
{
	bool retry, error;

	error = nvme_cpl_is_error(cpl);
	retry = error && nvme_qpair_completion_retry(cpl) &&
		(req->retries < NVME_MAX_RETRY_COUNT);
	if (error && print_on_error) {
		nvme_qpair_print_command(qpair, &req->cmd);
		nvme_qpair_print_completion(qpair, cpl);
	}

	if (retry) {
		req->retries++;
		nvme_qpair_submit_command(qpair, req);
		return;
	}

	req->active = false;
	LIST_REMOVE(req, list);

#if defined(NVME_HAIKU_NONCOHERENT_DMA)
	/*
	 * What the controller wrote is still in a buffer, or the CPU's caches
	 * hold something else: that takes too long for an interrupt handler.
	 */
	if (!error && req->payload_size != 0
	    && (nvme_opc_get_data_transfer(req->cmd.opc)
		& NVME_DATA_CONTROLLER_TO_HOST)) {
		const struct nvme_request *owner = req;

		req->cpl = *cpl;
		LIST_INSERT_HEAD(&qpair->fetch_req, req, list);
		if (req->cb_fn == nvme_request_cb_complete_child)
			owner = req->parent;
		if (qpair->ctrlr->fetch_fn != NULL && qpair->id != 0)
			qpair->ctrlr->fetch_fn(owner->cb_arg);
		return;
	}
#endif

	nvme_qpair_finish_request(req, cpl);
}

#if defined(NVME_HAIKU_NONCOHERENT_DMA)
/*
 * Fetch the data of completed commands, and complete their requests.
 */
static void nvme_qpair_fetch_payloads(struct nvme_qpair *qpair)
{
	struct nvme_request *req;
	cpu_status state;

	state = nvme_queue_lock_lock(&qpair->lock);

	while ((req = LIST_FIRST(&qpair->fetch_req)) != NULL) {
		struct nvme_cpl cpl = req->cpl;

		LIST_REMOVE(req, list);
		nvme_queue_lock_unlock(&qpair->lock, state);

		if (nvme_dma_direct()) {
			nvme_dma_unmap_payload(req);
		} else if (nvme_dma_copy_payload(req, qpair->dma_buffers[req->cid],
				NVME_DMA_TO_HOST) != 0) {
			cpl.status.sct = NVME_SCT_GENERIC;
			cpl.status.sc = NVME_SC_DATA_TRANSFER_ERROR;
			cpl.status.dnr = 1;
		}

		state = nvme_queue_lock_lock(&qpair->lock);
		nvme_qpair_finish_request(req, &cpl);
	}

	nvme_queue_lock_unlock(&qpair->lock, state);
}
#endif

/*
 * Complete a request the controller did not. The qpair is locked.
 */
static void nvme_qpair_manual_complete_request(struct nvme_qpair *qpair,
					       struct nvme_request *req,
					       uint32_t sct,
					       uint32_t sc,
					       uint32_t dnr,
					       bool print_on_error)
{
	struct nvme_cpl	cpl;

	memset(&cpl, 0, sizeof(cpl));
	cpl.sqid = qpair->id;
	cpl.cid = req->cid;
	cpl.status.sct = sct;
	cpl.status.sc = sc;
	cpl.status.dnr = dnr;

	nvme_qpair_complete_request(qpair, req, &cpl, print_on_error);
}

static void nvme_qpair_abort_aers(struct nvme_qpair *qpair)
{
	struct nvme_request *req, *tmp;

	LIST_FOREACH_SAFE(req, &qpair->outstanding_req, list, tmp) {
		if (req->cmd.opc == NVME_OPC_ASYNC_EVENT_REQUEST) {
			nvme_qpair_manual_complete_request(qpair, req,
					      NVME_SCT_GENERIC,
					      NVME_SC_ABORTED_SQ_DELETION,
					      0, false);
		}
	}
}

/*
 * Make sure the request's list has room for "size" bytes of PRP entries or SGL
 * descriptors. Fails with ENOMEM when all pages are in use.
 */
static int nvme_qpair_reserve_list(struct nvme_qpair *qpair,
				   struct nvme_request *req, size_t size)
{
	cpu_status state;

	if (size <= NVME_REQUEST_LIST_SIZE)
		return 0;
	if (size > PAGE_SIZE || qpair->num_list_pages == 0)
		return EINVAL;

	state = nvme_queue_lock_lock(&qpair->lock);
	if (qpair->num_free_list_pages > 0) {
		req->list_page
			= qpair->free_list_pages[--qpair->num_free_list_pages];
	}
	nvme_queue_lock_unlock(&qpair->lock, state);

	if (req->list_page < 0)
		return ENOMEM;

	req->prp_list = (uint64_t *)(qpair->list_pages
		+ req->list_page * PAGE_SIZE);
	req->prp_list_bus_addr = qpair->list_pages_bus_addr
		+ req->list_page * PAGE_SIZE;
	return 0;
}

/*
 * Get the next physically contiguous piece of a payload, "offset" bytes into
 * the request's part of it (for SGL payloads: the one after the last).
 */
static int nvme_request_next_piece(struct nvme_request *req, uint32_t offset,
				   uint64_t *phys_addr, uint32_t *length)
{
	const uint32_t remaining = req->payload_size - offset;

	if (req->payload.type == NVME_PAYLOAD_TYPE_CONTIG) {
		*phys_addr = nvme_mem_vtophys(req->payload.u.contig
			+ req->payload_offset + offset);
		if (*phys_addr == NVME_VTOPHYS_ERROR)
			return EFAULT;
		*length = PAGE_SIZE - (*phys_addr & (PAGE_SIZE - 1));
	} else {
		if (req->payload.u.sgl.next_sge_fn(req->payload.u.sgl.cb_arg,
						   phys_addr, length) != 0
		    || *length == 0)
			return EFAULT;
	}

	*length = nvme_min(*length, remaining);
	return 0;
}

/*
 * Describe the payload with Physical Region Pages: all but the first piece
 * must start, and all but the last must end on a page boundary.
 */
static int nvme_qpair_build_prps(struct nvme_qpair *qpair,
				 struct nvme_request *req)
{
	uint32_t offset = 0, length, entries = 0, total = 0;
	uint64_t phys_addr;
	int ret;

	if (req->payload.md) {
		req->cmd.mptr = nvme_mem_vtophys(req->payload.md
			+ req->md_offset);
		if (req->cmd.mptr == NVME_VTOPHYS_ERROR)
			return EFAULT;
	}

	req->cmd.psdt = NVME_PSDT_PRP;
	req->cmd.dptr.prp.prp2 = 0;

	while (offset < req->payload_size) {
		uint32_t unaligned, done = 0;

		ret = nvme_request_next_piece(req, offset, &phys_addr, &length);
		if (ret != 0)
			return ret;

		unaligned = phys_addr & (PAGE_SIZE - 1);
		if ((phys_addr & 0x3) != 0 || (offset > 0 && unaligned != 0)
		    || (offset + length < req->payload_size
			&& ((phys_addr + length) & (PAGE_SIZE - 1)) != 0)) {
			nvme_crit("payload piece %#llx, %u bytes, does not fit "
				  "a PRP list\n", (unsigned long long)phys_addr,
				  length);
			return EINVAL;
		}

		if (offset == 0) {
			total = (unaligned + req->payload_size + PAGE_SIZE - 1)
				/ PAGE_SIZE;
			if (total > 2) {
				/* the first entry goes into the command */
				ret = nvme_qpair_reserve_list(qpair, req,
					(total - 1) * sizeof(uint64_t));
				if (ret != 0)
					return ret;
				req->cmd.dptr.prp.prp2 = req->prp_list_bus_addr;
			}
		}

		while (done < length) {
			if (entries == 0)
				req->cmd.dptr.prp.prp1 = phys_addr;
			else if (total == 2)
				req->cmd.dptr.prp.prp2 = phys_addr + done;
			else
				req->prp_list[entries - 1] = phys_addr + done;
			entries++;
			done += PAGE_SIZE - ((phys_addr + done)
				& (PAGE_SIZE - 1));
		}

		offset += length;
	}

	nvme_assert(entries == total, "PRP entries miscounted\n");

#if defined(NVME_HAIKU_NONCOHERENT_DMA)
	/*
	 * The PRP list is in noncached memory: clean the linear map's lines
	 * of it, as for the commands.
	 */
	if (total > 2) {
		nvme_dma_clean_alias(req->prp_list_bus_addr,
			(total - 1) * sizeof(uint64_t));
	}
#endif
	return 0;
}

#if defined(NVME_HAIKU_NONCOHERENT_DMA)
nvme_static_assert(NVME_DMA_MAX_TRANSFER / PAGE_SIZE * sizeof(uint64_t)
		<= NVME_REQUEST_LIST_SIZE,
	"a DMA buffer needs a longer PRP list than a request has");

/*
 * Copy the payload to or, on completion, from the DMA buffer the request has:
 * it is page-aligned, physically contiguous RAM.
 */
static int nvme_qpair_build_dma_request(struct nvme_qpair *qpair,
					struct nvme_request *req)
{
	enum nvme_dma_copy operation =
		(nvme_opc_get_data_transfer(req->cmd.opc) & NVME_DATA_HOST_TO_CONTROLLER)
		? NVME_DMA_FROM_HOST : NVME_DMA_VALIDATE;
	int ret = nvme_dma_copy_payload(req, qpair->dma_buffers[req->cid], operation);
	if (ret != 0)
		return EINVAL;

	uint64_t address = qpair->dma_bus_addresses[req->cid];
	uint32_t pages = (req->payload_size + PAGE_SIZE - 1) / PAGE_SIZE;
	req->cmd.psdt = NVME_PSDT_PRP;
	req->cmd.dptr.prp.prp1 = address;
	req->cmd.dptr.prp.prp2 = 0;
	if (pages == 2)
		req->cmd.dptr.prp.prp2 = address + PAGE_SIZE;
	else if (pages > 2) {
		req->cmd.dptr.prp.prp2 = req->prp_list_bus_addr;
		for (uint32_t page = 1; page < pages; page++)
			req->prp_list[page - 1] = address + page * PAGE_SIZE;
		nvme_dma_clean_alias(req->prp_list_bus_addr,
			(pages - 1) * sizeof(uint64_t));
	}
	if (operation == NVME_DMA_FROM_HOST)
		nvme_dma_clean_alias(address, req->payload_size);
	return 0;
}
#else
/*
 * Describe the payload with a Scatter Gather List.
 */
static int nvme_qpair_build_sgl(struct nvme_qpair *qpair,
				struct nvme_request *req)
{
	struct nvme_sgl_descriptor *sgl;
	uint32_t offset, length, count = 0, i;
	uint64_t phys_addr;
	int ret;

	for (offset = 0; offset < req->payload_size; offset += length) {
		ret = nvme_request_next_piece(req, offset, &phys_addr, &length);
		if (ret != 0)
			return ret;
		if (++count > NVME_MAX_SGL_DESCRIPTORS)
			return EINVAL;
	}

	req->cmd.psdt = NVME_PSDT_SGL_MPTR_SGL;
	req->cmd.dptr.sgl1.unkeyed.subtype = 0;

	if (count == 1) {
		/*
		 * The whole transfer can be described by a single Scatter
		 * Gather List descriptor. Use the special case described
		 * by the spec where SGL1's type is Data Block.
		 */
		req->cmd.dptr.sgl1.unkeyed.type = NVME_SGL_TYPE_DATA_BLOCK;
		req->cmd.dptr.sgl1.address = phys_addr;
		req->cmd.dptr.sgl1.unkeyed.length = length;
		return 0;
	}

	ret = nvme_qpair_reserve_list(qpair, req,
				      count * sizeof(struct nvme_sgl_descriptor));
	if (ret != 0)
		return ret;

	req->payload.u.sgl.reset_sgl_fn(req->payload.u.sgl.cb_arg,
					req->payload_offset);
	sgl = (struct nvme_sgl_descriptor *)req->prp_list;
	for (i = 0, offset = 0; i < count; i++, sgl++, offset += length) {
		ret = nvme_request_next_piece(req, offset, &phys_addr, &length);
		if (ret != 0)
			return ret;
		sgl->unkeyed.type = NVME_SGL_TYPE_DATA_BLOCK;
		sgl->unkeyed.length = length;
		sgl->address = phys_addr;
		sgl->unkeyed.subtype = 0;
	}

	/* For now we only support 1 SGL segment in NVMe controller */
	req->cmd.dptr.sgl1.unkeyed.type = NVME_SGL_TYPE_LAST_SEGMENT;
	req->cmd.dptr.sgl1.address = req->prp_list_bus_addr;
	req->cmd.dptr.sgl1.unkeyed.length =
		count * sizeof(struct nvme_sgl_descriptor);
	return 0;
}
#endif

/*
 * Make a request ready for submission. Nobody else has it yet, so this needs
 * no lock.
 */
static int nvme_qpair_build_request(struct nvme_qpair *qpair,
				    struct nvme_request *req)
{
	req->cmd.cid = req->cid;

	if (req->payload_size == 0) {
		/* Null payload - leave PRP fields zeroed */
		return 0;
	}

	if (req->payload.type != NVME_PAYLOAD_TYPE_CONTIG
	    && req->payload.type != NVME_PAYLOAD_TYPE_SGL)
		return EINVAL;

#if defined(NVME_HAIKU_NONCOHERENT_DMA)
	if (!nvme_dma_direct())
		return nvme_qpair_build_dma_request(qpair, req);

	/*
	 * Direct DMA (the "direct_dma" setting): the controller gets the
	 * payload's own pages, as on x86, with the CPU caches cleaned and
	 * invalidated around the transfer.
	 */
	if (nvme_dma_map_payload(req) != 0) {
		nvme_crit("qpair %u: payload of %u bytes is not cache line "
			"aligned or not addressable for direct DMA\n", qpair->id,
			req->payload_size);
		return EINVAL;
	}
#endif

	if (req->payload.type == NVME_PAYLOAD_TYPE_SGL) {
		req->payload.u.sgl.reset_sgl_fn(req->payload.u.sgl.cb_arg,
						req->payload_offset);
#if !defined(NVME_HAIKU_NONCOHERENT_DMA)
		/*
		 * (Not with direct DMA: every controller takes PRP lists, so
		 * the path that QEMU's controller exercises is the one the
		 * boards' SSDs get.)
		 */
		if (qpair->ctrlr->flags & NVME_CTRLR_SGL_SUPPORTED)
			return nvme_qpair_build_sgl(qpair, req);
#endif
	}
	return nvme_qpair_build_prps(qpair, req);
}

static void _nvme_qpair_abort_outstanding(struct nvme_qpair *qpair,
					  uint32_t dnr)
{
	struct nvme_request *req, *tmp;

	LIST_FOREACH_SAFE(req, &qpair->outstanding_req, list, tmp) {
		nvme_info("Aborting outstanding command\n");
		nvme_qpair_manual_complete_request(qpair, req, NVME_SCT_GENERIC,
						   NVME_SC_ABORTED_BY_REQUEST,
						   dnr, true);
	}
}

/*
 * Reserve room for the submission queue
 * in the controller memory buffer
 */
static int nvme_ctrlr_reserve_sq_in_cmb(struct nvme_ctrlr *ctrlr,
					uint16_t entries,
					uint64_t aligned, uint64_t *offset)
{
	uint64_t round_offset;
	const uint64_t length = entries * sizeof(struct nvme_cmd);

	round_offset = ctrlr->cmb_current_offset;
	round_offset = (round_offset + (aligned - 1)) & ~(aligned - 1);

	if (round_offset + length > ctrlr->cmb_size)
		return -1;

	*offset = round_offset;
	ctrlr->cmb_current_offset = round_offset + length;

	return 0;
}

/*
 * Initialize a queue pair on the host side.
 */
int nvme_qpair_construct(struct nvme_ctrlr *ctrlr, struct nvme_qpair *qpair,
			 enum nvme_qprio qprio,
			 uint16_t entries, uint16_t trackers)
{
	volatile uint32_t *doorbell_base;
	uint64_t offset;
	uint16_t i;
	int ret;

	nvme_assert(entries != 0, "Invalid number of entries\n");
	nvme_assert(trackers != 0, "Invalid trackers\n");

	nvme_queue_lock_init(&qpair->lock);

#if defined(NVME_HAIKU_NONCOHERENT_DMA)
	// Keep bounded DMA storage ready before submissions can hold this lock.
	// Admin trackers also carry long-lived asynchronous event requests.
	if (qpair->id != 0 && !nvme_dma_direct())
		trackers = nvme_min(trackers, NVME_DMA_IO_TRACKERS);
#endif
	qpair->entries = entries;
	qpair->trackers = trackers;
	qpair->qprio = qprio;
	qpair->sq_in_cmb = false;
	qpair->ctrlr = ctrlr;

	if (ctrlr->opts.use_cmb_sqs) {
		/*
		 * Reserve room for the submission queue in ctrlr
		 * memory buffer.
		 */
		ret = nvme_ctrlr_reserve_sq_in_cmb(ctrlr, entries,
						   PAGE_SIZE,
						   &offset);
		if (ret == 0) {

			qpair->cmd = ctrlr->cmb_bar_virt_addr + offset;
			qpair->cmd_bus_addr = ctrlr->cmb_bar_phys_addr + offset;
			qpair->sq_in_cmb = true;

			nvme_debug("Allocated qpair %d cmd in cmb at %p / 0x%llx\n",
				   qpair->id,
				   qpair->cmd, qpair->cmd_bus_addr);

		}
	}

	if (qpair->sq_in_cmb == false) {

		qpair->cmd =
			nvme_mem_alloc_node(sizeof(struct nvme_cmd) * entries,
				    PAGE_SIZE, NVME_NODE_ID_ANY,
				    &qpair->cmd_bus_addr);
		if (!qpair->cmd) {
			nvme_err("Allocate qpair commands failed\n");
			goto fail;
		}
		memset(qpair->cmd, 0, sizeof(struct nvme_cmd) * entries);

		nvme_debug("Allocated qpair %d cmd %p / 0x%llx\n",
			   qpair->id,
			   qpair->cmd, qpair->cmd_bus_addr);
	}

	qpair->cpl = nvme_mem_alloc_node(sizeof(struct nvme_cpl) * entries,
				 PAGE_SIZE, NVME_NODE_ID_ANY,
				 &qpair->cpl_bus_addr);
	if (!qpair->cpl) {
		nvme_err("Allocate qpair completions failed\n");
		goto fail;
	}
	memset(qpair->cpl, 0, sizeof(struct nvme_cpl) * entries);

	nvme_debug("Allocated qpair %d cpl at %p / 0x%llx\n",
		   qpair->id,
		   qpair->cpl,
		   qpair->cpl_bus_addr);

	doorbell_base = &ctrlr->regs->doorbell[0].sq_tdbl;
	qpair->sq_tdbl = doorbell_base +
		(2 * qpair->id + 0) * ctrlr->doorbell_stride_u32;
	qpair->cq_hdbl = doorbell_base +
		(2 * qpair->id + 1) * ctrlr->doorbell_stride_u32;

	LIST_INIT(&qpair->free_req);
	LIST_INIT(&qpair->outstanding_req);
#if defined(NVME_HAIKU_NONCOHERENT_DMA)
	LIST_INIT(&qpair->fetch_req);
#endif

	/* Request pool */
	if (nvme_request_pool_construct(qpair)) {
		nvme_err("Create request pool failed\n");
		goto fail;
	}

	/*
	 * Pages for lists that are longer than the requests' own. (The DMA
	 * buffers of ARM64 are small and contiguous: they need none.)
	 */
	qpair->num_list_pages = 0;
#if defined(NVME_HAIKU_NONCOHERENT_DMA)
	if (qpair->id != 0 && nvme_dma_direct())
#else
	if (qpair->id != 0)
#endif
		qpair->num_list_pages = nvme_min(NVME_IO_LIST_PAGES, trackers);
	qpair->num_free_list_pages = 0;
	if (qpair->num_list_pages > 0) {
		qpair->list_pages = nvme_mem_alloc_node(
			qpair->num_list_pages * PAGE_SIZE, PAGE_SIZE,
			NVME_NODE_ID_ANY, &qpair->list_pages_bus_addr);
		if (!qpair->list_pages) {
			nvme_err("Allocate list pages failed\n");
			goto fail;
		}
		for (i = 0; i < qpair->num_list_pages; i++)
			qpair->free_list_pages[qpair->num_free_list_pages++] = i;
	}

#if defined(NVME_HAIKU_NONCOHERENT_DMA)
	if (nvme_dma_direct()) {
		nvme_log(NVME_LOG_INFO,
			"libnvme: ARM64 direct DMA: qpair %u, %u trackers\n",
			qpair->id, trackers);
		goto buffers_done;
	}
	qpair->dma_buffers = calloc(trackers, sizeof(void *));
	qpair->dma_bus_addresses = calloc(trackers, sizeof(phys_addr_t));
	if (!qpair->dma_buffers || !qpair->dma_bus_addresses)
		goto fail;
	for (i = 0; i < trackers; i++) {
		qpair->dma_buffers[i] = nvme_mem_alloc_node(NVME_DMA_MAX_TRANSFER,
			PAGE_SIZE, NVME_NODE_ID_ANY, &qpair->dma_bus_addresses[i]);
		if (!qpair->dma_buffers[i])
			goto fail;
	}
	nvme_log(NVME_LOG_INFO,
		"libnvme: ARM64 noncoherent DMA: qpair %u, %u buffers of %u bytes, first %#llx\n",
		qpair->id, trackers, NVME_DMA_MAX_TRANSFER,
		(unsigned long long)qpair->dma_bus_addresses[0]);
buffers_done:
#endif

	nvme_qpair_reset(qpair);

	return 0;

fail:
	nvme_qpair_destroy(qpair);

	return -1;
}

void nvme_qpair_destroy(struct nvme_qpair *qpair)
{
	if (!qpair->ctrlr)
		return; // Not initialized.

	if (nvme_qpair_is_admin_queue(qpair)) {
		cpu_status state = nvme_queue_lock_lock(&qpair->lock);
		nvme_qpair_abort_aers(qpair);
		nvme_queue_lock_unlock(&qpair->lock, state);
	}

#if defined(NVME_HAIKU_NONCOHERENT_DMA)
	if (qpair->dma_buffers) {
		for (uint16_t i = 0; i < qpair->trackers; i++) {
			if (qpair->dma_buffers[i])
				nvme_free(qpair->dma_buffers[i]);
		}
		free(qpair->dma_buffers);
		qpair->dma_buffers = NULL;
	}
	free(qpair->dma_bus_addresses);
	qpair->dma_bus_addresses = NULL;
#endif

	if (qpair->cmd && !qpair->sq_in_cmb) {
		nvme_free(qpair->cmd);
		qpair->cmd = NULL;
	}
	if (qpair->cpl) {
		nvme_free(qpair->cpl);
		qpair->cpl = NULL;
	}
	if (qpair->list_pages) {
		nvme_free(qpair->list_pages);
		qpair->list_pages = NULL;
	}
	nvme_request_pool_destroy(qpair);

	qpair->ctrlr = NULL;
}

static bool nvme_qpair_enabled(struct nvme_qpair *qpair)
{
	if (!qpair->enabled && !qpair->ctrlr->resetting)
		nvme_qpair_enable(qpair);

	return qpair->enabled;
}

/*
 * Submit a request, or all children of one that was split. The request is
 * freed when that fails, and its callback is not called.
 */
int nvme_qpair_submit_request(struct nvme_qpair *qpair,
			      struct nvme_request *req)
{
	struct nvme_request *child, *tmp;
	cpu_status state;
	int ret = 0;

	if (qpair->ctrlr->failed) {
		nvme_request_free(req);
		return ENXIO;
	}

	nvme_qpair_enabled(qpair);

	if (req->child_reqs) {
		TAILQ_FOREACH(child, &req->children, child_tailq) {
			ret = nvme_qpair_build_request(qpair, child);
			if (ret != 0)
				break;
		}
	} else
		ret = nvme_qpair_build_request(qpair, req);

	if (ret != 0) {
		nvme_request_free(req);
		return ret;
	}

	state = nvme_queue_lock_lock(&qpair->lock);

	if (!qpair->enabled) {
		/* in the middle of a controller reset */
		nvme_queue_lock_unlock(&qpair->lock, state);
		nvme_request_free(req);
		return ENXIO;
	}

	if (req->child_reqs) {
		/*
		 * This is a splitted (parent) request. Submit all of the
		 * children but not the parent request itself, since the
		 * parent is the original unsplit request. (None of them
		 * completes before the qpair is unlocked.)
		 */
		TAILQ_FOREACH_SAFE(child, &req->children, child_tailq, tmp) {
			LIST_INSERT_HEAD(&qpair->outstanding_req, child, list);
			nvme_qpair_submit_command(qpair, child);
		}
	} else {
		LIST_INSERT_HEAD(&qpair->outstanding_req, req, list);
		nvme_qpair_submit_command(qpair, req);
	}

	nvme_queue_lock_unlock(&qpair->lock, state);
	return 0;
}

/*
 * Complete the commands the controller has finished.
 */
unsigned int nvme_qpair_harvest(struct nvme_qpair *qpair,
				unsigned int max_completions)
{
	struct nvme_request *req;
	struct nvme_cpl	*cpl;
	uint32_t num_completions = 0;
	cpu_status state;

	if (!nvme_qpair_enabled(qpair))
		/*
		 * qpair is not enabled, likely because a controller reset is
		 * is in progress.  Ignore the interrupt - any I/O that was
		 * associated with this interrupt will get retried when the
		 * reset is complete.
		 */
		return 0;

	if ((max_completions == 0) ||
	    (max_completions > (qpair->entries - 1U)))
		/*
		 * max_completions == 0 means unlimited, but complete at most
		 * one queue depth batch of I/O at a time so that the completion
		 * queue doorbells don't wrap around.
		 */
		max_completions = qpair->entries - 1;

	state = nvme_queue_lock_lock(&qpair->lock);

	while (1) {

		cpl = &qpair->cpl[qpair->cq_head];
		if (((volatile struct nvme_cpl *)cpl)->status.p != qpair->phase)
			break;

#ifdef __HAIKU__
		// The phase tag publishes both the rest of the CQE and device data.
		nvme_rmb();
#endif
		if (cpl->cid >= qpair->trackers) {
			nvme_panic("completion command ID exceeds tracker array\n");
			break;
		}
		req = &qpair->reqs[cpl->cid];
		if (req->active) {
			nvme_qpair_complete_request(qpair, req, cpl, true);
		} else {
#ifdef __HAIKU__
			// Seen now and then on the Dragon Q8B's first reads at boot.
			// As Linux does, report the entry and go on: at worst the
			// command it should have completed times out, where a panic
			// stops the boot.
			nvme_crit("qpair %u: completion at %u (phase %u) for command %u,"
				" which is not outstanding: sqid %u sqhd %u status %#x"
				" cdw0 %#x\n", qpair->id, qpair->cq_head, qpair->phase,
				cpl->cid, cpl->sqid, cpl->sqhd,
				((volatile uint16_t*)cpl)[7], cpl->cdw0);
			// the submission entry the controller just took, and the
			// host's tail: a zeroed entry means it fetched one the host
			// had not written yet
			if (!qpair->sq_in_cmb && cpl->sqhd < qpair->entries) {
				uint16_t slot = (cpl->sqhd + qpair->entries - 1)
					% qpair->entries;
				volatile uint32_t* entry
					= (volatile uint32_t*)&qpair->cmd[slot];
				nvme_crit("qpair %u: entry %u: %08x %08x %08x %08x, "
					"tail %u\n", qpair->id, slot, entry[0], entry[1],
					entry[10], entry[12], qpair->sq_tail);
			}
#else
			nvme_info("cpl does not map to outstanding cmd\n");
			nvme_qpair_print_completion(qpair, cpl);
			nvme_panic("received completion for unknown cmd\n");
#endif
		}

		if (++qpair->cq_head == qpair->entries) {
			qpair->cq_head = 0;
			qpair->phase = !qpair->phase;
		}

		if (++num_completions == max_completions)
			break;
	}

	if (num_completions > 0)
		nvme_mmio_write_4(qpair->cq_hdbl, qpair->cq_head);

	nvme_queue_lock_unlock(&qpair->lock, state);

	if (num_completions > 0 && nvme_qpair_is_admin_queue(qpair))
		nvme_ctrlr_repost_aers(qpair->ctrlr);

	return num_completions;
}

/*
 * Poll for completion of NVMe commands submitted to the
 * specified I/O queue pair.
 */
unsigned int nvme_qpair_poll(struct nvme_qpair *qpair,
			     unsigned int max_completions)
{
	unsigned int num_completions
		= nvme_qpair_harvest(qpair, max_completions);

#if defined(NVME_HAIKU_NONCOHERENT_DMA)
	nvme_qpair_fetch_payloads(qpair);
#endif

	return num_completions;
}

void nvme_qpair_reset(struct nvme_qpair *qpair)
{
	cpu_status state = nvme_queue_lock_lock(&qpair->lock);

	qpair->sq_tail = qpair->cq_head = 0;

	/*
	 * First time through the completion queue, HW will set phase
	 * bit on completions to 1.  So set this to 1 here, indicating
	 * we're looking for a 1 to know which entries have completed.
	 * we'll toggle the bit each time when the completion queue rolls over.
	 */
	qpair->phase = 1;

	memset(qpair->cmd, 0, qpair->entries * sizeof(struct nvme_cmd));
	memset(qpair->cpl, 0, qpair->entries * sizeof(struct nvme_cpl));

	nvme_queue_lock_unlock(&qpair->lock, state);
}

void nvme_qpair_enable(struct nvme_qpair *qpair)
{
	cpu_status state = nvme_queue_lock_lock(&qpair->lock);

	if (qpair->enabled) {
		/* someone else was faster */
		nvme_queue_lock_unlock(&qpair->lock, state);
		return;
	}
	qpair->enabled = true;

	if (nvme_qpair_is_io_queue(qpair))
		qpair->ctrlr->enabled_io_qpairs++;

	/*
	 * Manually abort each outstanding command. Do not retry admin
	 * commands found here, since they will be left over from a controller
	 * reset and its likely the context in which the command was issued no
	 * longer applies.
	 */
	_nvme_qpair_abort_outstanding(qpair,
		nvme_qpair_is_io_queue(qpair) ? 0 : 1);

	nvme_queue_lock_unlock(&qpair->lock, state);
}

void nvme_qpair_disable(struct nvme_qpair *qpair)
{
	cpu_status state = nvme_queue_lock_lock(&qpair->lock);

	qpair->enabled = false;

	if (nvme_qpair_is_io_queue(qpair))
		qpair->ctrlr->enabled_io_qpairs--;
	else
		nvme_qpair_abort_aers(qpair);

	nvme_queue_lock_unlock(&qpair->lock, state);
}

/*
 * Fail everything the controller has.
 */
void nvme_qpair_fail(struct nvme_qpair *qpair)
{
	cpu_status state = nvme_queue_lock_lock(&qpair->lock);

	_nvme_qpair_abort_outstanding(qpair, 1);

	nvme_queue_lock_unlock(&qpair->lock, state);
}
