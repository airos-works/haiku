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

#include <malloc.h>

/*
 * Allocate a request descriptor from the queue pair free list. Each stands for
 * one command ID, so a request that was allocated can be submitted as well.
 */
static struct nvme_request *nvme_alloc_request(struct nvme_qpair *qpair)
{
	struct nvme_request *req;
	cpu_status state;

	state = nvme_queue_lock_lock(&qpair->lock);

	req = LIST_FIRST(&qpair->free_req);
	if (req)
		LIST_REMOVE(req, list);

	nvme_queue_lock_unlock(&qpair->lock, state);

	return req;
}

void nvme_request_cb_complete_child(void *child_arg,
				    const struct nvme_cpl *cpl)
{
	struct nvme_request *child = child_arg;
	struct nvme_request *parent = child->parent;

	nvme_request_remove_child(parent, child);

	if (nvme_cpl_is_error(cpl))
		memcpy(&parent->parent_status, cpl, sizeof(*cpl));

	if (parent->child_reqs == 0) {
		if (parent->cb_fn)
			parent->cb_fn(parent->cb_arg, &parent->parent_status);
		nvme_request_free_locked(parent);
	}
}

void nvme_request_completion_poll_cb(void *arg, const struct nvme_cpl *cpl)
{
	struct nvme_completion_poll_status *status = arg;

	memcpy(&status->cpl, cpl, sizeof(*cpl));
	atomic_set(&status->done, 1);
		/* the last access: whoever waits may be gone then */
}

int nvme_request_pool_construct(struct nvme_qpair *qpair)
{
	const size_t lists_size = qpair->trackers * NVME_REQUEST_LIST_SIZE;
	struct nvme_request *req;
	phys_addr_t phys_addr = 0;
	unsigned int i;

	/* (aligned: the commands in them are copied with SSE or AVX) */
	qpair->reqs = memalign(__alignof__(struct nvme_request),
			       qpair->trackers * sizeof(struct nvme_request));
	if (!qpair->reqs) {
		nvme_err("QPair %d: allocate %u requests failed\n",
			 (int)qpair->id, qpair->trackers);
		return ENOMEM;
	}
	memset(qpair->reqs, 0, qpair->trackers * sizeof(struct nvme_request));

	/*
	 * The lists do not cross a page boundary, as their size divides the
	 * page size.
	 */
	qpair->lists = nvme_mem_alloc_node(lists_size, PAGE_SIZE,
					   NVME_NODE_ID_ANY, &phys_addr);
	if (!qpair->lists) {
		nvme_err("QPair %d: allocate PRP lists failed\n",
			 (int)qpair->id);
		free(qpair->reqs);
		qpair->reqs = NULL;
		return ENOMEM;
	}
	memset(qpair->lists, 0, lists_size);

	for (i = qpair->trackers; i-- > 0;) {
		req = &qpair->reqs[i];
		req->qpair = qpair;
		req->cid = i;
		req->list_page = -1;
		req->prp_list = (uint64_t *)((uint8_t *)qpair->lists
			+ i * NVME_REQUEST_LIST_SIZE);
		req->own_list_bus_addr = phys_addr + i * NVME_REQUEST_LIST_SIZE;
		req->prp_list_bus_addr = req->own_list_bus_addr;
		LIST_INSERT_HEAD(&qpair->free_req, req, list);
	}

	return 0;
}

void nvme_request_pool_destroy(struct nvme_qpair *qpair)
{
	struct nvme_request *req;
	unsigned int n = 0;

	if (qpair->reqs == NULL)
		return;

	while ((req = LIST_FIRST(&qpair->free_req))) {
		LIST_REMOVE(req, list);
		n++;
	}

	if (n != qpair->trackers)
		nvme_err("QPair %d: Freed %d/%d requests\n",
			 (int)qpair->id, n, (int)qpair->trackers);

	nvme_free(qpair->lists);
	qpair->lists = NULL;
	free(qpair->reqs);
	qpair->reqs = NULL;
}

struct nvme_request *nvme_request_allocate(struct nvme_qpair *qpair,
					   const struct nvme_payload *payload,
					   uint32_t payload_size,
					   nvme_cmd_cb cb_fn,
					   void *cb_arg)
{
	struct nvme_request *req;

	req = nvme_alloc_request(qpair);
	if (req == NULL)
		return NULL;

	/*
	 * Only memset up to (but not including) the children TAILQ_ENTRY.
	 * Children, and following members, are only used as part of I/O
	 * splitting so we avoid memsetting them until it is actually needed.
	 * They will be initialized in nvme_request_add_child()
	 * if the request is split.
	 */
	memset(req, 0, offsetof(struct nvme_request, children));
	req->cb_fn = cb_fn;
	req->cb_arg = cb_arg;
	req->payload = *payload;
	req->payload_size = payload_size;

	return req;
}

struct nvme_request *nvme_request_allocate_contig(struct nvme_qpair *qpair,
						  void *buffer,
						  uint32_t payload_size,
						  nvme_cmd_cb cb_fn,
						  void *cb_arg)
{
	struct nvme_payload payload;

	payload.type = NVME_PAYLOAD_TYPE_CONTIG;
	payload.u.contig = buffer;
	payload.md = NULL;

	return nvme_request_allocate(qpair, &payload, payload_size,
				     cb_fn, cb_arg);
}

struct nvme_request *nvme_request_allocate_null(struct nvme_qpair *qpair,
						nvme_cmd_cb cb_fn, void *cb_arg)
{
	return nvme_request_allocate_contig(qpair, NULL, 0, cb_fn, cb_arg);
}

void nvme_request_free_locked(struct nvme_request *req)
{
	struct nvme_qpair *qpair = req->qpair;

	nvme_assert(req->child_reqs == 0, "Number of child request not 0\n");

	if (req->list_page >= 0) {
		const uint32_t offset = req->cid * NVME_REQUEST_LIST_SIZE;

		qpair->free_list_pages[qpair->num_free_list_pages++]
			= req->list_page;
		req->list_page = -1;
		req->prp_list = (uint64_t *)((uint8_t *)qpair->lists + offset);
		req->prp_list_bus_addr = req->own_list_bus_addr;
	}

	LIST_INSERT_HEAD(&qpair->free_req, req, list);
}

/*
 * Free a request that was not submitted, and its children.
 */
void nvme_request_free(struct nvme_request *req)
{
	struct nvme_qpair *qpair = req->qpair;
	struct nvme_request *child;
	cpu_status state;

	state = nvme_queue_lock_lock(&qpair->lock);

	while (req->child_reqs > 0) {
		child = TAILQ_FIRST(&req->children);
		nvme_request_remove_child(req, child);
		nvme_request_free_locked(child);
	}
	nvme_request_free_locked(req);

	nvme_queue_lock_unlock(&qpair->lock, state);
}

void nvme_request_add_child(struct nvme_request *parent,
			    struct nvme_request *child)
{
	if (parent->child_reqs == 0) {
		/*
		 * Defer initialization of the children TAILQ since it falls
		 * on a separate cacheline.  This ensures we do not touch this
		 * cacheline except on request splitting cases, which are
		 * relatively rare.
		 */
		TAILQ_INIT(&parent->children);
		parent->parent = NULL;
		memset(&parent->parent_status, 0, sizeof(struct nvme_cpl));
	}

	parent->child_reqs++;
	TAILQ_INSERT_TAIL(&parent->children, child, child_tailq);
	child->parent = parent;
	child->cb_fn = nvme_request_cb_complete_child;
	child->cb_arg = child;
}

void nvme_request_remove_child(struct nvme_request *parent,
			       struct nvme_request *child)
{
	nvme_assert(child->parent == parent, "child->parent != parent\n");
	nvme_assert(parent->child_reqs != 0, "child_reqs is 0\n");

	parent->child_reqs--;
	TAILQ_REMOVE(&parent->children, child, child_tailq);
}
