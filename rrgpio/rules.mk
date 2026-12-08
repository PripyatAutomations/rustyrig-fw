# Optional server GPIO provider; rrserver retains the existing hardware
# registry as the sole owner of exclusive GPIO leases.
ifeq ($(USE_GPIO),true)
ifeq ($(shell $(PKG_CONFIG) --atleast-version=2.0 libgpiod 2>/dev/null && echo yes),yes)
RRGPIO_CFLAGS := $(shell $(PKG_CONFIG) --cflags libgpiod)
RRGPIO_LIBS := $(shell $(PKG_CONFIG) --libs libgpiod)
rrgpio_objects := $(BUILD_DIR)/rrgpio/module.o $(BUILD_DIR)/rrgpio/provider.o $(BUILD_DIR)/rrgpio/line.o
bins += bin/rustyrig-server-gpiod.so
extra_clean += $(rrgpio_objects) bin/rustyrig-server-gpiod.so
$(BUILD_DIR)/rrgpio/%.o: rrgpio/%.c inc/rrgpio/provider.h inc/rrgpio/line.h $(BUILD_HEADERS) $(OBJECT_ORDER_ONLY)
	@mkdir -p $(dir $@)
	@echo "[compile] $< => $@"
	@$(CC) $(MEDIA_CFLAGS) $(RRGPIO_CFLAGS) -DUSE_GPIO -fPIC -c -o $@ $<
bin/rustyrig-server-gpiod.so: $(rrgpio_objects)
	@mkdir -p bin
	@echo "[link] $@"
	@$(CC) $(LIB_LDFLAGS) -o $@ $(rrgpio_objects) $(RRGPIO_LIBS) -lrustyaxe
.PHONY: test-gpio-provider
test-gpio-provider: bin/rustyrig-server-gpiod.so
	@mkdir -p $(BUILD_DIR)/rrgpio
	@echo "[compile] rrgpio/tests/provider.c => $(BUILD_DIR)/rrgpio/test-provider"
	@$(CC) $(MEDIA_CFLAGS) -rdynamic -Iinc -o $(BUILD_DIR)/rrgpio/test-provider rrgpio/tests/provider.c rrgpio/host.c -Lbin -Wl,-rpath,"$(abspath bin)" -l:rustyrig-server-gpiod.so
	@$(BUILD_DIR)/rrgpio/test-provider
endif
endif

# Mock ABI smoke test requires no physical GPIO controller or libgpiod SDK.
.PHONY: test-gpio-host
test-gpio-host:
	@mkdir -p $(BUILD_DIR)/rrgpio
	@echo "[compile] rrgpio/tests/host_mock.c => $(BUILD_DIR)/rrgpio/test-host"
	@$(CC) $(CFLAGS) -Iinc -o $(BUILD_DIR)/rrgpio/test-host rrgpio/host.c rrgpio/tests/host_mock.c
	@$(BUILD_DIR)/rrgpio/test-host
