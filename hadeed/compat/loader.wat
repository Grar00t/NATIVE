;; Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
;;
;; The loader's bounded reads, bump allocator and scrub for WebAssembly linear
;; memory. Results come in pairs (value, ok), so 0xFFFFFFFF read from memory is
;; not confused with a failed read. Addresses are unsigned; sums are made in i64.
(module
  (memory (export "memory") 1)

  ;; scrub treats address 0 as null, so the pool never hands out the first page.
  (global $POOL_START i32 (i32.const 4096))
  (global $pool_offset (mut i32) (i32.const 4096))

  (func $mem_capacity (export "mem_capacity") (result i64)
    (i64.shl (i64.extend_i32_u (memory.size)) (i64.const 16)))

  ;; 1 when [offset, offset + length) lies in memory.
  (func $in_bounds (param $offset i32) (param $length i32) (result i32)
    (i64.le_u
      (i64.add (i64.extend_i32_u (local.get $offset)) (i64.extend_i32_u (local.get $length)))
      (call $mem_capacity)))

  (func (export "pe_read_u16") (param $offset i32) (result i32 i32)
    (if (result i32 i32) (call $in_bounds (local.get $offset) (i32.const 2))
      (then (i32.load16_u align=1 (local.get $offset)) (i32.const 1))
      (else (i32.const 0) (i32.const 0))))

  (func (export "pe_read_u32") (param $offset i32) (result i32 i32)
    (if (result i32 i32) (call $in_bounds (local.get $offset) (i32.const 4))
      (then (i32.load align=1 (local.get $offset)) (i32.const 1))
      (else (i32.const 0) (i32.const 0))))

  (func (export "pool_reset")
    (global.set $pool_offset (global.get $POOL_START)))

  (func (export "pool_offset") (result i32)
    (global.get $pool_offset))

  ;; align is a power of two in 1..4096. On failure: (0, 0), pool unchanged.
  (func (export "pool_alloc") (param $size i32) (param $align i32) (result i32 i32)
    (local $mask i64) (local $start i64) (local $end i64)
    (if (i32.or
          (i32.ne (i32.popcnt (local.get $align)) (i32.const 1))
          (i32.gt_u (local.get $align) (i32.const 4096)))
      (then (return (i32.const 0) (i32.const 0))))
    (local.set $mask (i64.sub (i64.extend_i32_u (local.get $align)) (i64.const 1)))
    (local.set $start
      (i64.and
        (i64.add (i64.extend_i32_u (global.get $pool_offset)) (local.get $mask))
        (i64.xor (local.get $mask) (i64.const -1))))
    (local.set $end (i64.add (local.get $start) (i64.extend_i32_u (local.get $size))))
    ;; The second test keeps the new offset inside i32 when memory is a full 4 GiB.
    (if (i32.or
          (i64.gt_u (local.get $end) (call $mem_capacity))
          (i64.gt_u (local.get $end) (i64.const 0xffffffff)))
      (then (return (i32.const 0) (i32.const 0))))
    (global.set $pool_offset (i32.wrap_i64 (local.get $end)))
    (i32.wrap_i64 (local.get $start))
    (i32.const 1))

  ;; Fills [dst, dst + len) with the low byte of value. Traps before writing
  ;; anything when the range leaves memory or dst is 0 with len > 0.
  (func (export "scrub") (param $dst i32) (param $len i32) (param $value i32)
    (local $word i64)
    (if (i32.eqz (local.get $len)) (then (return)))
    (if (i32.eqz (local.get $dst)) (then (unreachable)))
    (if (i32.eqz (call $in_bounds (local.get $dst) (local.get $len))) (then (unreachable)))
    (local.set $word
      (i64.mul
        (i64.extend_i32_u (i32.and (local.get $value) (i32.const 0xff)))
        (i64.const 0x0101010101010101)))
    ;; Head: bytes up to an 8-byte boundary.
    (block $head_done
      (loop $head
        (br_if $head_done (i32.eqz (i32.and (local.get $dst) (i32.const 7))))
        (br_if $head_done (i32.eqz (local.get $len)))
        (i32.store8 (local.get $dst) (local.get $value))
        (local.set $dst (i32.add (local.get $dst) (i32.const 1)))
        (local.set $len (i32.sub (local.get $len) (i32.const 1)))
        (br $head)))
    ;; Body: aligned 8-byte stores.
    (block $body_done
      (loop $body
        (br_if $body_done (i32.lt_u (local.get $len) (i32.const 8)))
        (i64.store (local.get $dst) (local.get $word))
        (local.set $dst (i32.add (local.get $dst) (i32.const 8)))
        (local.set $len (i32.sub (local.get $len) (i32.const 8)))
        (br $body)))
    ;; Tail: the last bytes.
    (block $tail_done
      (loop $tail
        (br_if $tail_done (i32.eqz (local.get $len)))
        (i32.store8 (local.get $dst) (local.get $value))
        (local.set $dst (i32.add (local.get $dst) (i32.const 1)))
        (local.set $len (i32.sub (local.get $len) (i32.const 1)))
        (br $tail)))))
