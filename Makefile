# obs-network-device: local builds and release packages for Linux x86_64 and Windows x64.
# Windows is cross-compiled on Linux (clang-cl + lld-link + xwin); see `make help`.
#
# Local overrides (paths, jobs...) go in local.mk, which is not tracked by git.
-include local.mk

SHELL := /bin/bash
.DEFAULT_GOAL := help

NAME        := obs-network-device
DEPS        ?= $(CURDIR)/.deps
JOBS        ?= 4
BUILD_TYPE  ?= RelWithDebInfo
BUILD_DIR   ?= $(CURDIR)/build_x86_64
WIN_BUILD_DIR ?= $(CURDIR)/build_win_x64
RELEASE_ROOT ?= $(CURDIR)/release

SIMDE_VERSION := 0.8.2
SIMDE_SHA256  := ed2a3268658f2f2a9b5367628a85ccd4cf9516460ed8604eed369653d49b25fb
SIMDE_DIR     ?= $(DEPS)/simde-$(SIMDE_VERSION)
FACE_CACHE    ?= $(DEPS)/face
WIN_DEPS      ?= $(DEPS)/windows

# Version: VERSION=..., else the v* tag on HEAD (git describe), else buildspec.json.
SPEC_VERSION := $(shell sed -n 's/^  "version": "\(.*\)",/\1/p' buildspec.json)
GIT_VERSION  := $(shell git describe --tags --match 'v[0-9]*' 2>/dev/null | sed 's/^v//')
VERSION      ?= $(if $(GIT_VERSION),$(GIT_VERSION),$(SPEC_VERSION))

LINUX_PKG   := $(NAME)-$(VERSION)-linux-x86_64.tar.gz
WIN_PKG     := $(NAME)-$(VERSION)-windows-x64.zip
DIST        := $(CURDIR)/dist
RELEASE_DIR := $(RELEASE_ROOT)/$(VERSION)
PRERELEASE  := $(if $(findstring -,$(VERSION)),--prerelease,)

CMAKE_COMMON := -G Ninja -DCMAKE_BUILD_TYPE=$(BUILD_TYPE) -DNETDEV_FACE_DEPS_CACHE=$(FACE_CACHE)

.PHONY: help deps check-host deps-linux deps-windows build build-windows package-linux \
        package-windows release publish clean distclean

help:
	@echo "obs-network-device - make targets / objetivos de make"
	@echo ""
	@echo "  make deps            Check host packages and fetch every pinned dependency (SHA-256)"
	@echo "                       Verifica los paquetes del sistema y baja todas las dependencias fijadas (SHA-256)"
	@echo "  make build           Linux build + ctest"
	@echo "                       Compilacion para Linux + ctest"
	@echo "  make build-windows   Windows x64 cross build (clang-cl + lld-link + xwin)"
	@echo "                       Compilacion cruzada para Windows x64 (clang-cl + lld-link + xwin)"
	@echo "  make package-linux   dist/$(LINUX_PKG)"
	@echo "                       Paquete para ~/.config/obs-studio/plugins"
	@echo "  make package-windows dist/$(WIN_PKG)"
	@echo "                       Paquete con la estructura de plugins de OBS (bin/64bit + data)"
	@echo "  make release         Both packages + SHA256SUMS in release/<VERSION>/"
	@echo "                       Los dos paquetes + SHA256SUMS en release/<VERSION>/"
	@echo "  make publish         Print the 'gh release create' command (runs it only with PUBLISH=yes)"
	@echo "                       Muestra el comando 'gh release create' (lo ejecuta solo con PUBLISH=yes)"
	@echo "  make clean           Remove build folders, dist/ and release/ (keeps the dependency cache)"
	@echo "                       Borra las carpetas de compilacion, dist/ y release/ (conserva el cache de dependencias)"
	@echo "  make distclean       clean + dependency cache ($(DEPS))"
	@echo "                       clean + cache de dependencias ($(DEPS))"
	@echo ""
	@echo "Variables: VERSION=$(VERSION)  DEPS=$(DEPS)  JOBS=$(JOBS)  BUILD_TYPE=$(BUILD_TYPE)"
	@echo "  VERSION defaults to the v* git tag on HEAD, else buildspec.json"
	@echo "  VERSION toma el tag v* de git en HEAD o, si no hay, buildspec.json"
	@echo "  Overrides / ajustes locales: local.mk (DEPS, SIMDE_DIR, JOBS, ...)"

# --- dependencies ---------------------------------------------------------------------------

# Host packages (Ubuntu 24.04 names). Everything else is downloaded and verified.
check-host:
	@missing=""; \
	need() { command -v "$$1" >/dev/null 2>&1 || missing="$$missing $$2"; }; \
	need cmake cmake; need ninja ninja-build; need curl curl; need unzip unzip; need 7z 7zip; \
	need python3 python3; need g++ g++; need sha256sum coreutils; \
	for t in clang llvm-rc llvm-mt llvm-lib llvm-dlltool llvm-readobj; do \
	  [ -x /usr/lib/llvm-18/bin/$$t ] || { case $$t in clang) missing="$$missing clang-18";; *) missing="$$missing llvm-18";; esac; }; \
	done; \
	ls /usr/lib/*/cmake/Qt6Widgets/Qt6WidgetsConfig.cmake >/dev/null 2>&1 || missing="$$missing qt6-base-dev"; \
	ls /usr/lib/*/cmake/libobs/libobsConfig.cmake >/dev/null 2>&1 || missing="$$missing libobs-dev"; \
	ls /usr/lib/*/cmake/obs-frontend-api/obs-frontend-apiConfig.cmake >/dev/null 2>&1 || missing="$$missing obs-studio"; \
	if ! command -v lld-link >/dev/null 2>&1 && ! [ -x /usr/lib/llvm-18/bin/lld-link ] && ! command -v apt-get >/dev/null 2>&1; then \
	  missing="$$missing lld-18"; fi; \
	if [ -n "$$missing" ]; then \
	  missing=$$(echo $$missing | tr ' ' '\n' | sort -u | tr '\n' ' '); \
	  echo "Missing host packages / faltan paquetes del sistema:"; \
	  echo "  sudo apt install $$missing"; \
	  case "$$missing" in *obs-studio*|*libobs-dev*) \
	    echo "  (libobs / obs-frontend-api: OBS PPA -> sudo add-apt-repository ppa:obsproject/obs-studio)";; esac; \
	  exit 1; \
	fi; \
	echo "Host packages OK / paquetes del sistema OK"

$(SIMDE_DIR)/simde/simde-common.h:
	@mkdir -p "$(DEPS)/dl"
	@f="$(DEPS)/dl/simde-$(SIMDE_VERSION).tar.gz"; \
	if ! echo "$(SIMDE_SHA256)  $$f" | sha256sum -c --status 2>/dev/null; then \
	  echo "==> download SIMDe $(SIMDE_VERSION)"; \
	  curl -fL --retry 3 -o "$$f.part" "https://github.com/simd-everywhere/simde/archive/refs/tags/v$(SIMDE_VERSION).tar.gz" && \
	  { echo "$(SIMDE_SHA256)  $$f.part" | sha256sum -c --status || { rm -f "$$f.part"; echo "SIMDe: SHA-256 mismatch"; exit 1; }; } && \
	  mv "$$f.part" "$$f"; \
	fi; \
	rm -rf "$(SIMDE_DIR)" && mkdir -p "$(SIMDE_DIR)" && tar -xzf "$$f" -C "$(SIMDE_DIR)" --strip-components=1

deps-linux: check-host $(SIMDE_DIR)/simde/simde-common.h

deps-windows: check-host
	@scripts/deps-windows.sh "$(WIN_DEPS)"

# The face models / ONNX Runtime are fetched (and verified) by cmake/face-deps.cmake at
# configure time into $(FACE_CACHE).
deps: deps-linux deps-windows

# --- builds ---------------------------------------------------------------------------------

build: deps-linux
	cmake $(CMAKE_COMMON) -S . -B "$(BUILD_DIR)" -DSIMDe_INCLUDE_DIR="$(SIMDE_DIR)" \
	  -DNETDEV_PORTABLE_LAYOUT=ON -DBUILD_TESTS=ON
	cmake --build "$(BUILD_DIR)" -j$(JOBS)
	ctest --test-dir "$(BUILD_DIR)" --output-on-failure -j$(JOBS)

build-windows: deps-windows
	cmake $(CMAKE_COMMON) -S . -B "$(WIN_BUILD_DIR)" \
	  -DCMAKE_TOOLCHAIN_FILE="$(CURDIR)/cmake/windows/clang-cl-xwin.cmake" -DNETDEV_WIN_DEPS="$(WIN_DEPS)" \
	  -DBUILD_TESTS=OFF
	cmake --build "$(WIN_BUILD_DIR)" -j$(JOBS)

# --- packages -------------------------------------------------------------------------------

package-linux: build
	@rm -rf "$(DIST)/stage-linux" && mkdir -p "$(DIST)"
	cmake --install "$(BUILD_DIR)" --strip --prefix "$(DIST)/stage-linux"
	@test -f "$(DIST)/stage-linux/$(NAME)/bin/64bit/$(NAME).so" || { echo "missing $(NAME).so in the package"; exit 1; }
	@test -f "$(DIST)/stage-linux/$(NAME)/bin/64bit/libonnxruntime.so.1" || { echo "missing libonnxruntime.so.1 in the package"; exit 1; }
	tar -C "$(DIST)/stage-linux" --owner=0 --group=0 -czf "$(DIST)/$(LINUX_PKG)" "$(NAME)"
	@rm -rf "$(DIST)/stage-linux"
	@echo "==> $(DIST)/$(LINUX_PKG)"

package-windows: build-windows
	@rm -rf "$(DIST)/stage-windows" && mkdir -p "$(DIST)"
	cmake --install "$(WIN_BUILD_DIR)" --prefix "$(DIST)/stage-windows"
	@for f in $(NAME).dll onnxruntime.dll; do \
	  test -f "$(DIST)/stage-windows/$(NAME)/bin/64bit/$$f" || { echo "missing $$f in the package"; exit 1; }; done
	@rm -f "$(DIST)/$(WIN_PKG)"
	cd "$(DIST)/stage-windows" && cmake -E tar cf "$(DIST)/$(WIN_PKG)" --format=zip "$(NAME)"
	@rm -rf "$(DIST)/stage-windows"
	@echo "==> $(DIST)/$(WIN_PKG)"

release:
	@[ -n "$(VERSION)" ] || { echo "VERSION is empty / VERSION vacia"; exit 1; }
	@echo "$(VERSION)" | grep -Eq '^[0-9]+\.[0-9]+\.[0-9]+([-+][0-9A-Za-z.-]+)?$$' || \
	  { echo "VERSION must look like 1.2.3 or 1.2.3-rc1 / VERSION debe ser como 1.2.3 o 1.2.3-rc1: '$(VERSION)'"; exit 1; }
	$(MAKE) --no-print-directory deps
	$(MAKE) --no-print-directory package-linux VERSION=$(VERSION)
	$(MAKE) --no-print-directory package-windows VERSION=$(VERSION)
	@rm -rf "$(RELEASE_DIR)" && mkdir -p "$(RELEASE_DIR)"
	mv "$(DIST)/$(LINUX_PKG)" "$(DIST)/$(WIN_PKG)" "$(RELEASE_DIR)/"
	cd "$(RELEASE_DIR)" && sha256sum $(LINUX_PKG) $(WIN_PKG) > SHA256SUMS
	@echo "==> $(RELEASE_DIR)"; ls -l "$(RELEASE_DIR)"; cat "$(RELEASE_DIR)/SHA256SUMS"

PUBLISH_CMD = gh release create v$(VERSION) $(PRERELEASE) --title "$(NAME) $(VERSION)" \
  --target "$$(git rev-parse HEAD)" --generate-notes \
  "$(RELEASE_DIR)/$(LINUX_PKG)" "$(RELEASE_DIR)/$(WIN_PKG)" "$(RELEASE_DIR)/SHA256SUMS"

publish:
	@test -f "$(RELEASE_DIR)/SHA256SUMS" || { echo "run 'make release VERSION=$(VERSION)' first / primero 'make release VERSION=$(VERSION)'"; exit 1; }
	@cd "$(RELEASE_DIR)" && sha256sum -c --quiet SHA256SUMS
	@if [ "$(PUBLISH)" = "yes" ]; then \
	  git fetch -q origin && git branch -r --contains HEAD | grep -q . || \
	    { echo "HEAD is not pushed / HEAD no esta en origin"; exit 1; }; \
	  echo '$(PUBLISH_CMD)'; $(PUBLISH_CMD); \
	else \
	  echo "Command / comando (run with PUBLISH=yes / ejecutar con PUBLISH=yes):"; \
	  echo '  $(PUBLISH_CMD)'; \
	fi

clean:
	rm -rf "$(BUILD_DIR)" "$(WIN_BUILD_DIR)" "$(DIST)" "$(RELEASE_ROOT)"

distclean: clean
	rm -rf "$(DEPS)"
