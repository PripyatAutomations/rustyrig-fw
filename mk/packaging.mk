install-build-deps: rrserver-deps audit-deps
FAKEROOT=$(shell which fakeroot)

# dpkg-buildpackage starts its own make process and cannot borrow this
# invocation's jobserver. Propagate explicit -jN; otherwise use available CPUs.
# DEB_BUILD_JOBS overrides both (also respected by tools/update-and-mkdeb.sh).
DEB_CPU_JOBS := $(shell nproc 2>/dev/null || getconf _NPROCESSORS_ONLN 2>/dev/null || echo 1)
DEB_PARENT_JOBS := $(patsubst -j%,%,$(filter -j%,$(MAKEFLAGS)))
DEB_JOBS := $(or $(DEB_BUILD_JOBS),$(DEB_PARENT_JOBS),$(DEB_CPU_JOBS))
ifeq ($(DEB_JOBS),auto)
DEB_JOBS := $(DEB_CPU_JOBS)
endif
ifeq ($(shell printf '%s' '$(DEB_JOBS)' | grep -Eqx '[1-9][0-9]*' && echo valid),)
$(error Invalid build job count '$(DEB_JOBS)'; use DEB_BUILD_JOBS=N or make -jN deb)
endif

indent:
	./tools/indent.sh

deb debs:
	${FAKEROOT} dpkg-buildpackage -us -uc -b -j$(DEB_JOBS)
	sh debian/clean-generated.sh

rpm rpms:
	@echo "Sorry, rpm packaging isn't ready yet"

arch archpkg:
	@echo "Sorry, arch packaging isn't ready yet"


install-modems:
	$(MAKE) -C modems install

