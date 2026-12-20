;; Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
;;
;; Linear-memory GDI framebuffer host matching loader.wat's memory guard and
;; bounds-checked addressing convention (page 0 reserved as null guard).
(module
  (memory (export "memory") 16)

  (global $FB_BASE i32 (i32.const 4096))
  (global $fb_width (mut i32) (i32.const 0))
  (global $fb_height (mut i32) (i32.const 0))

  (func $mem_capacity (export "mem_capacity") (result i64)
    (i64.shl (i64.extend_i32_u (memory.size)) (i64.const 16)))

  ;; 1 when [offset, offset + length) lies inside linear memory.
  (func $in_bounds (param $offset i32) (param $length i32) (result i32)
    (i64.le_u
      (i64.add (i64.extend_i32_u (local.get $offset)) (i64.extend_i32_u (local.get $length)))
      (call $mem_capacity)))

  (func (export "get_fb_ptr") (result i32)
    (global.get $FB_BASE))

  (func (export "get_fb_width") (result i32)
    (global.get $fb_width))

  (func (export "get_fb_height") (result i32)
    (global.get $fb_height))

  ;; Configure framebuffer dimensions if [4096, 4096 + w*h*4) fits in memory.
  (func (export "init_fb") (param $w i32) (param $h i32) (result i32)
    (local $bytes i64)
    (if (i32.or (i32.le_s (local.get $w) (i32.const 0))
                (i32.le_s (local.get $h) (i32.const 0)))
      (then (return (i32.const 0))))
    (local.set $bytes
      (i64.mul
        (i64.mul (i64.extend_i32_s (local.get $w)) (i64.extend_i32_s (local.get $h)))
        (i64.const 4)))
    (if (i64.gt_u
          (i64.add (i64.extend_i32_u (global.get $FB_BASE)) (local.get $bytes))
          (call $mem_capacity))
      (then (return (i32.const 0))))
    (global.set $fb_width (local.get $w))
    (global.set $fb_height (local.get $h))
    (i32.const 1))

  (func $bgra_to_abgr (param $px i32) (result i32)
    (i32.or
      (i32.and (local.get $px) (i32.const 0xff00ff00))
      (i32.or
        (i32.shl (i32.and (local.get $px) (i32.const 0x000000ff)) (i32.const 16))
        (i32.and (i32.shr_u (local.get $px) (i32.const 16)) (i32.const 0x000000ff)))))

  ;; Clipped solid fill; returns number of pixels written.
  (func (export "fill_rect") (param $x i32) (param $y i32) (param $w i32) (param $h i32) (param $abgr i32) (result i32)
    (local $x0 i32) (local $y0 i32) (local $x1 i32) (local $y1 i32)
    (local $cx i32) (local $cy i32) (local $addr i32) (local $written i32)
    (if (i32.or (i32.le_s (global.get $fb_width) (i32.const 0))
                (i32.le_s (global.get $fb_height) (i32.const 0)))
      (then (return (i32.const 0))))
    (if (i32.or (i32.le_s (local.get $w) (i32.const 0))
                (i32.le_s (local.get $h) (i32.const 0)))
      (then (return (i32.const 0))))
    (local.set $x0 (if (result i32) (i32.lt_s (local.get $x) (i32.const 0)) (then (i32.const 0)) (else (local.get $x))))
    (local.set $y0 (if (result i32) (i32.lt_s (local.get $y) (i32.const 0)) (then (i32.const 0)) (else (local.get $y))))
    (local.set $x1 (i32.add (local.get $x) (local.get $w)))
    (local.set $y1 (i32.add (local.get $y) (local.get $h)))
    (if (i32.gt_s (local.get $x1) (global.get $fb_width)) (then (local.set $x1 (global.get $fb_width))))
    (if (i32.gt_s (local.get $y1) (global.get $fb_height)) (then (local.set $y1 (global.get $fb_height))))
    (if (i32.or (i32.ge_s (local.get $x0) (local.get $x1))
                (i32.ge_s (local.get $y0) (local.get $y1)))
      (then (return (i32.const 0))))
    (local.set $cy (local.get $y0))
    (block $done_y
      (loop $loop_y
        (br_if $done_y (i32.ge_s (local.get $cy) (local.get $y1)))
        (local.set $cx (local.get $x0))
        (block $done_x
          (loop $loop_x
            (br_if $done_x (i32.ge_s (local.get $cx) (local.get $x1)))
            (local.set $addr
              (i32.add
                (global.get $FB_BASE)
                (i32.mul
                  (i32.add (i32.mul (local.get $cy) (global.get $fb_width)) (local.get $cx))
                  (i32.const 4))))
            (i32.store (local.get $addr) (local.get $abgr))
            (local.set $written (i32.add (local.get $written) (i32.const 1)))
            (local.set $cx (i32.add (local.get $cx) (i32.const 1)))
            (br $loop_x)))
        (local.set $cy (i32.add (local.get $cy) (i32.const 1)))
        (br $loop_y)))
    (local.get $written))

  ;; Bounds-checked clipped pixel blit into framebuffer.
  (func (export "bitblt_rgba")
    (param $dst_x i32) (param $dst_y i32) (param $w i32) (param $h i32)
    (param $src_ptr i32) (param $src_stride_px i32) (param $src_is_bgra i32)
    (result i32)
    (local $x0 i32) (local $y0 i32) (local $x1 i32) (local $y1 i32)
    (local $sx0 i32) (local $sy0 i32) (local $cx i32) (local $cy i32)
    (local $px i32) (local $saddr i32) (local $daddr i32) (local $written i32)
    (local $need_bytes i64)
    (if (i32.or (i32.le_s (global.get $fb_width) (i32.const 0))
                (i32.le_s (global.get $fb_height) (i32.const 0)))
      (then (return (i32.const 0))))
    (if (i32.or (i32.le_s (local.get $w) (i32.const 0))
                (i32.le_s (local.get $h) (i32.const 0)))
      (then (return (i32.const 0))))
    (if (i32.or (i32.lt_u (local.get $src_ptr) (global.get $FB_BASE))
                (i32.lt_s (local.get $src_stride_px) (local.get $w)))
      (then (return (i32.const 0))))
    ;; Validate source rectangle bytes fit in linear memory before writing anything.
    (local.set $need_bytes
      (i64.mul
        (i64.add
          (i64.mul (i64.extend_i32_s (i32.sub (local.get $h) (i32.const 1)))
                   (i64.extend_i32_s (local.get $src_stride_px)))
          (i64.extend_i32_s (local.get $w)))
        (i64.const 4)))
    (if (i64.gt_u (i64.add (i64.extend_i32_u (local.get $src_ptr)) (local.get $need_bytes))
                  (call $mem_capacity))
      (then (return (i32.const 0))))

    (local.set $x0 (local.get $dst_x))
    (local.set $y0 (local.get $dst_y))
    (local.set $x1 (i32.add (local.get $dst_x) (local.get $w)))
    (local.set $y1 (i32.add (local.get $dst_y) (local.get $h)))
    (local.set $sx0 (i32.const 0))
    (local.set $sy0 (i32.const 0))
    (if (i32.lt_s (local.get $x0) (i32.const 0))
      (then
        (local.set $sx0 (i32.sub (i32.const 0) (local.get $x0)))
        (local.set $x0 (i32.const 0))))
    (if (i32.lt_s (local.get $y0) (i32.const 0))
      (then
        (local.set $sy0 (i32.sub (i32.const 0) (local.get $y0)))
        (local.set $y0 (i32.const 0))))
    (if (i32.gt_s (local.get $x1) (global.get $fb_width)) (then (local.set $x1 (global.get $fb_width))))
    (if (i32.gt_s (local.get $y1) (global.get $fb_height)) (then (local.set $y1 (global.get $fb_height))))
    (if (i32.or (i32.ge_s (local.get $x0) (local.get $x1))
                (i32.ge_s (local.get $y0) (local.get $y1)))
      (then (return (i32.const 0))))

    (local.set $cy (local.get $y0))
    (block $b_done_y
      (loop $b_loop_y
        (br_if $b_done_y (i32.ge_s (local.get $cy) (local.get $y1)))
        (local.set $cx (local.get $x0))
        (block $b_done_x
          (loop $b_loop_x
            (br_if $b_done_x (i32.ge_s (local.get $cx) (local.get $x1)))
            (local.set $saddr
              (i32.add
                (local.get $src_ptr)
                (i32.mul
                  (i32.add
                    (i32.mul (i32.add (local.get $sy0) (i32.sub (local.get $cy) (local.get $y0)))
                             (local.get $src_stride_px))
                    (i32.add (local.get $sx0) (i32.sub (local.get $cx) (local.get $x0))))
                  (i32.const 4))))
            (local.set $px (i32.load (local.get $saddr)))
            (if (local.get $src_is_bgra)
              (then (local.set $px (call $bgra_to_abgr (local.get $px)))))
            (local.set $daddr
              (i32.add
                (global.get $FB_BASE)
                (i32.mul
                  (i32.add (i32.mul (local.get $cy) (global.get $fb_width)) (local.get $cx))
                  (i32.const 4))))
            (i32.store (local.get $daddr) (local.get $px))
            (local.set $written (i32.add (local.get $written) (i32.const 1)))
            (local.set $cx (i32.add (local.get $cx) (i32.const 1)))
            (br $b_loop_x)))
        (local.set $cy (i32.add (local.get $cy) (i32.const 1)))
        (br $b_loop_y)))
    (local.get $written)))
