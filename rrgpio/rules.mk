# GPIO provider remains optional and separately packaged. This module has a separate
# dependency; the existing server GPIO registry has not yet been migrated.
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
	@$(CC) $(LIB_LDFLAGS) -o $@ $^ $(RRGPIO_LIBS) -lrustyaxe
.PHONY: test-gpio-provider
test-gpio-provider: bin/rustyrig-server-gpiod.so
	@mkdir -p $(BUILD_DIR)/rrgpio
	@echo "[compile] rrgpio/tests/provider.c => $(BUILD_DIR)/rrgpio/test-provider"
	@$(CC) $(MEDIA_CFLAGS) -rdynamic -Iinc -o $(BUILD_DIR)/rrgpio/test-provider rrgpio/tests/provider.c rrgpio/host.c -Lbin -Wl,-rpath,"$(abspath bin)" -l:rustyrig-server-gpiod.so
	@$(BUILD_DIR)/rrgpio/test-provider
endif
endif
