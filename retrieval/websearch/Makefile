CC ?= cc
CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Werror
OUT ?= ../../build/websearch
SEARCH := ../search

all: $(OUT)/niyah-searchd $(OUT)/niyah-crawl

$(OUT):
	mkdir -p $@

$(OUT)/niyah-searchd: niyah_searchd.c | $(OUT)
	$(CC) $(CFLAGS) -o $@ $< -lsqlite3

$(OUT)/niyah-crawl: niyah_crawl.c $(SEARCH)/niyah_crawler.c $(SEARCH)/niyah_url.c | $(OUT)
	$(CC) -std=c11 -O2 -Wall -Wextra -I$(SEARCH) -o $@ $^ -lcurl

test: all
	$(CC) -std=c11 -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all -I$(SEARCH) -o $(OUT)/niyah-crawl-asan niyah_crawl.c $(SEARCH)/niyah_crawler.c $(SEARCH)/niyah_url.c -lcurl
	ASAN_OPTIONS=detect_leaks=0 $(OUT)/niyah-crawl-asan --selftest
	sh test.sh $(OUT)/niyah-searchd ui.html

clean:
	rm -rf $(OUT)

.PHONY: all test clean
