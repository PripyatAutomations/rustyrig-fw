# GPIO provider remains optional and separately packaged. Neither host links
# against libgpiod; local access is via an explicitly loaded module.
ifeq ($(USE_GPIO),true)
ifeq ($(shell $(PKG_CONFIG) --atleast-version=2.0 libgpiod 2>/dev/null && echo yes),yes)
RRGPIO_CFLAGS := $(shell $(PKG_CONFIG) --cflags libgpiod)
RRGPIO_LIBS := $(shell $(PKG_CONFIG) --libs libgpiod)
rrgpio_objects := $(BUILD_DIR)/rrgpio/module.o $(BUILD_DIR)/rrgpio/provider.o $(BUILD_DIR)/rrgpio/line.o
bins += bin/rustyrig-gpio.so
extra_clean += $(rrgpio_objects) bin/rustyrig-gpio.so
$(BUILD_DIR)/rrgpio/%.o: rrgpio/%.c inc/rrgpio/provider.h inc/rrgpio/line.h $(BUILD_HEADERS) $(OBJECT_ORDER_ONLY)
	@mkdir -p $(dir $@)
	@echo "[compile] $< => $@"
	@$(CC) $(MEDIA_CFLAGS) $(RRGPIO_CFLAGS) -DUSE_GPIO -fPIC -c -o $@ $<
bin/rustyrig-gpio.so: $(rrgpio_objects)
	@mkdir -p bin
	@echo "[link] $@"
	@$(CC) $(LIB_LDFLAGS) -o $@ $^ $(RRGPIO_LIBS) -lrustyaxe
endif
endif
