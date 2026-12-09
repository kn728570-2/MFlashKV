# Portable I/O contract — research R01

This standalone CPU reference suite is anchored to [batch.hpp](../../include/mflashkv/batch.hpp) and [API_IOLINK.md](../../API_IOLINK.md), upstream revision d9abc9d4d152347b2ddcc4bfca6352596f69c326. It does not change or replace native CUDA or Ascend code. It includes a small deterministic host page store and a separate publication/lifetime state machine. This is a model of selected obligations, not a compatible hardware transport or a claim about native timing/error recovery.

The x86-64 C++17 ABI checks include request/status size, alignment, offsets, enum values, 4 KiB page size and descriptor layout. The reference provider samples a bounded count, tests depth-minus-one waves, associates results with their original request indices, reverses completion order, and leaves unsubmitted later waves NotCompleted after an error. It tests zero count, replay, invalid later waves, capacity canary, distinct write destinations, descriptor stability, injected NVMe errors, link fault, and dirty destination data before final status. The tests deliberately model the possibility of partial destination modification; only Success plus completion dependency permits consumption.

The publication model reserves a separate scratch slot, preserves the previous valid mapping on failure, rejects stale generations, retains in-flight physical buffers until an explicit quiescence witness, and retains old buffers until reader leases retire. Quiescence is a trusted simulated input, not a status inference or a real memory fence. This is not a native hot-slab implementation. Real link isolation, registration, GPU synchronization, and contiguous-slab publication require lab qualification. Caller-owned descriptor and page memory must remain valid; the host model does not make invalid pointers safe.

Run from repository root:
`python3 tests/contract/run_qualification.py --report qualification_report.json`

The hosted workflow compiles/runs on Linux x86-64 with ASan/UBSan and uploads machine-readable source hashes, bounds, assertion counts, compilation logs, and explicit native skips, even on ordinary test failure. No SDK, model weights, network service, self-hosted runner or secrets required.

LLM-M06 CPU reference gate only. No physical DMA, RDMA, NVMe, CUDA graph or attention equivalence claim. Subsequent work can add a file-backed provider and integrate the page planner after independent review.
