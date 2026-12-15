g4_layer0: g4_layer0.s g4_l0_equs.s
	$(CC) -nostdlib -static -no-pie -Wl,--build-id=none,-z,noexecstack -o $@ g4_layer0.s
clean:
	rm -f g4_layer0
