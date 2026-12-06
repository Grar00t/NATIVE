# Training orchestrators

`run_local.py` trains from scratch in 512-update CUDA stages; `resume_local.py`
continues from the last pair recorded in `training-receipt.json`.

    NIYAH_INPUT=/path/to/dataset NIYAH_WORK=/path/to/work python3 run_local.py

`NIYAH_INPUT` holds `tok.bin` and the corpus files. `NIYAH_WORK` holds
`niyah_native_cuda_build/` (the built `niyah` and `niyah-train`) and receives
`niyah_training_receipts/`.

Only one orchestrator may own a receipts directory. Both scripts take an
exclusive lock on `niyah_training_receipts/.orchestrator.lock` and refuse to
start while any `niyah-train` process is writing there. Two orchestrators on
one directory race for the same stage names; the loser fails with
`error_stage=pair_publication status=NIYAH_ERR_INVALID_ARGUMENT`.
