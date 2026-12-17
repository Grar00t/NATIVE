;; Assertions on wasm_gdi_host.wat.
(assert_return (invoke "mem_capacity") (i64.const 1048576))
(assert_return (invoke "get_fb_ptr") (i32.const 4096))
(assert_return (invoke "init_fb" (i32.const 0) (i32.const 10)) (i32.const 0))
(assert_return (invoke "init_fb" (i32.const 1000) (i32.const 1000)) (i32.const 0))
(assert_return (invoke "init_fb" (i32.const 320) (i32.const 240)) (i32.const 1))
(assert_return (invoke "get_fb_width") (i32.const 320))
(assert_return (invoke "get_fb_height") (i32.const 240))
;; Clipped fill_rect: (-2, -2, 6, 5) -> 4x3 = 12 pixels
(assert_return (invoke "fill_rect" (i32.const -2) (i32.const -2) (i32.const 6) (i32.const 5) (i32.const 0xff112233)) (i32.const 12))
;; Out-of-bounds source pointer (< 4096 or past memory) rejected cleanly
(assert_return (invoke "bitblt_rgba" (i32.const 0) (i32.const 0) (i32.const 2) (i32.const 2) (i32.const 100) (i32.const 2) (i32.const 0)) (i32.const 0))
(assert_return (invoke "bitblt_rgba" (i32.const 0) (i32.const 0) (i32.const 2) (i32.const 2) (i32.const 1048572) (i32.const 2) (i32.const 0)) (i32.const 0))
;; Valid bitblt_rgba from offset 409600 (inside 1 MiB) with BGRA swap
(assert_return (invoke "bitblt_rgba" (i32.const 10) (i32.const 10) (i32.const 4) (i32.const 3) (i32.const 409600) (i32.const 4) (i32.const 1)) (i32.const 12))
