g4_layer_full: g4_layer_full.s g4_full_equs.s
	$(CC) -nostdlib -static -no-pie -Wl,--build-id=none,-z,noexecstack -o $@ g4_layer_full.s
clean:
	rm -f g4_layer_full
