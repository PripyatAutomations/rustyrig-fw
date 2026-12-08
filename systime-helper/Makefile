# Standalone, dependency-free build for auditing the privileged helper.
CC ?= cc
CFLAGS ?= -O2
.PHONY: all clean
all: rr-time-set-helper
rr-time-set-helper: rr-time-set-helper.c
	@echo "[compile] $< => $@"
	$(if $(filter 1,$(V)),,@)$(CC) $(CFLAGS) -std=gnu11 -Wall -Wextra -Werror -o $@ $<
clean:
	rm -f rr-time-set-helper
