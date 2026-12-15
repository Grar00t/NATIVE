g4_forward: g4_forward.s g4_table.s
	$(CC) -nostdlib -static -no-pie -Wl,--build-id=none,-z,noexecstack -o $@ g4_forward.s
clean:
	rm -f g4_forward
