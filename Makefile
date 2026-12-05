# Convenience cleanup for out-of-source CMake builds.
CMAKE ?= cmake
BUILD_DIR ?= build
# Pass the literal paths through the environment, including quotes and dollar signs.
override CMAKE := $(value CMAKE)
override BUILD_DIR := $(value BUILD_DIR)
export CMAKE BUILD_DIR

.DEFAULT_GOAL := help
.PHONY: help clean distclean check-build-dir

help:
	@printf '%s\n' \
		'make clean      Remove build products and Python artifacts, keeping the CMake configuration' \
		'make distclean  Remove the entire build directory and the same Python artifacts as clean' \
		'Override the build directory with BUILD_DIR=path (default: build)'

clean distclean check-build-dir:
	@python3 scripts/clean_build.py "$@" "$$BUILD_DIR" "$$CMAKE"
